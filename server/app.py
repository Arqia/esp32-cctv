from __future__ import annotations

import asyncio
from collections import defaultdict, deque
from concurrent.futures import Future, ThreadPoolExecutor
from contextlib import asynccontextmanager
import hashlib
import hmac
import ipaddress
import json
import os
from pathlib import Path
import secrets
import socket
import struct
import threading
import time
from typing import Any

from fastapi import (
    Depends,
    FastAPI,
    File,
    Form,
    HTTPException,
    Query,
    Request,
    Response,
    UploadFile,
    WebSocket,
    WebSocketDisconnect,
)
from fastapi.responses import FileResponse, JSONResponse, StreamingResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel

from config import Settings, load_settings
from db import Database
from mqtt_bridge import MqttBridge
from telegram_bot import TelegramBot
from vision import DetectionResult, FaceEngine

SESSION_COOKIE = "iot_cctv_session"
SESSION_TTL_SEC = 86400
UDP_HDR_STRUCT = struct.Struct("<2sBBIHH8s")
UDP_MAGIC = b"EV"
UDP_VERSION = 1
UDP_MAX_CHUNKS = 128
UDP_MAX_IN_FLIGHT = 4
UDP_FRAME_TIMEOUT_SEC = 0.4
CTRL_HDR_STRUCT = struct.Struct("<2sBBI8s")
CTRL_MAGIC = b"EC"
CTRL_VERSION = 1
CTRL_KIND_STATUS = 1
CTRL_KIND_EVENT = 2
CTRL_KIND_CMD = 3
CTRL_KIND_PIN = 4


def pack_udp_ctrl(kind: int, seq: int, payload: dict[str, Any], token: str) -> bytes:
    raw = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    prefix = struct.pack("<2sBBI", CTRL_MAGIC, CTRL_VERSION, kind, seq & 0xFFFFFFFF)
    tag = hmac.new(token.encode("utf-8"), prefix + raw, hashlib.sha256).digest()[:8]
    return prefix + tag + raw


def unpack_udp_ctrl(datagram: bytes, token: str) -> tuple[int, int, dict[str, Any]] | None:
    if len(datagram) <= CTRL_HDR_STRUCT.size:
        return None
    magic, ver, kind, seq, tag = CTRL_HDR_STRUCT.unpack_from(datagram, 0)
    if magic != CTRL_MAGIC or ver != CTRL_VERSION:
        return None
    raw = datagram[CTRL_HDR_STRUCT.size :]
    expected = hmac.new(token.encode("utf-8"), datagram[:8] + raw, hashlib.sha256).digest()[:8]
    if not hmac.compare_digest(tag, expected):
        return None
    try:
        obj = json.loads(raw.decode("utf-8"))
    except Exception:
        return None
    if not isinstance(obj, dict):
        return None
    return kind, seq, obj


def hash_door_pin(pin: str, salt: str) -> str:
    return hashlib.sha256(f"{salt}:{pin}".encode("utf-8")).hexdigest()


def _parse_wake_ip(raw: str) -> str:
    s = raw.strip()
    if not s:
        return ""
    try:
        ip = ipaddress.ip_address(s)
        return str(ip) if ip.version == 4 else ""
    except ValueError:
        return ""


class UdpFrameAssembler:
    """Reassemble HMAC-authenticated chunked JPEG frames received over UDP."""

    def __init__(self, cam_token: str) -> None:
        self._key = cam_token.encode("utf-8")
        self._frames: dict[int, dict[str, Any]] = {}
        self._completed: deque[int] = deque(maxlen=16)
        self.incomplete_dropped = 0

    def feed(self, datagram: bytes, now: float | None = None) -> bytes | None:
        if len(datagram) <= UDP_HDR_STRUCT.size:
            return None
        magic, ver, _flags, fid, idx, total, tag = UDP_HDR_STRUCT.unpack_from(datagram, 0)
        if magic != UDP_MAGIC or ver != UDP_VERSION or total == 0 or total > UDP_MAX_CHUNKS or idx >= total:
            return None

        payload = datagram[UDP_HDR_STRUCT.size :]
        expected = hmac.new(self._key, datagram[:12] + payload, hashlib.sha256).digest()[:8]
        if not hmac.compare_digest(tag, expected):
            return None
        if fid in self._completed:
            return None

        t = time.monotonic() if now is None else now
        stale = [k for k, v in self._frames.items() if t - v["ts"] > UDP_FRAME_TIMEOUT_SEC]
        for k in stale:
            del self._frames[k]
            self.incomplete_dropped += 1

        entry = self._frames.get(fid)
        if entry is None:
            while len(self._frames) >= UDP_MAX_IN_FLIGHT:
                oldest = min(self._frames.items(), key=lambda item: item[1]["ts"])[0]
                del self._frames[oldest]
                self.incomplete_dropped += 1
            entry = {"total": total, "ts": t, "chunks": {}}
            self._frames[fid] = entry
        elif entry["total"] != total:
            return None

        entry["chunks"][idx] = payload
        if len(entry["chunks"]) < total:
            return None

        del self._frames[fid]
        self._completed.append(fid)
        jpeg = b"".join(entry["chunks"][i] for i in range(total))
        if not jpeg.startswith(b"\xff\xd8"):
            return None
        return jpeg


class FaceHoldTracker:
    """Track continuous Known face presence for auto-unlock with brief dropout grace."""

    def __init__(self, hold_sec: float = 3.0, grace_sec: float = 0.5, cooldown_sec: float = 10.0) -> None:
        self.hold_sec = max(0.1, hold_sec)
        self.grace_sec = max(0.0, grace_sec)
        self.cooldown_sec = max(0.0, cooldown_sec)
        self._label: str | None = None
        self._start_ts: float = 0.0
        self._last_seen_ts: float = 0.0
        self._cooldowns: dict[str, float] = {}

    def update(self, detections: list[DetectionResult], now: float) -> tuple[str, str, int, bool]:
        known = [d for d in detections if d.status == "Known"]
        if known:
            best = max(known, key=lambda d: d.score)
            label = best.label
            last_unlock = self._cooldowns.get(label, -1e9)
            if now - last_unlock < self.cooldown_sec:
                self._label = None
                return "known", label, 100, False

            if self._label == label and (now - self._last_seen_ts) <= self.grace_sec:
                self._last_seen_ts = now
            else:
                self._label = label
                self._start_ts = now
                self._last_seen_ts = now

            elapsed = now - self._start_ts
            pct = min(100, round((elapsed / self.hold_sec) * 100))
            if elapsed >= self.hold_sec:
                self._cooldowns[label] = now
                self._label = None
                return "known", label, 100, True
            return "verifying", label, pct, False

        # Toleransi kedip singkat agar 1-2 frame blur tidak mereset hitungan 3 detik
        if self._label is not None and (now - self._last_seen_ts) <= self.grace_sec:
            elapsed = self._last_seen_ts - self._start_ts
            pct = min(100, round((elapsed / self.hold_sec) * 100))
            return "verifying", self._label, pct, False

        self._label = None
        intruder = [d for d in detections if d.status == "Intruder"]
        if intruder:
            return "intruder", intruder[0].label, 0, False
        return "idle", "", 0, False


class IntruderHoldTracker:
    """Trigger Telegram intruder alert only after sustained presence while door is locked."""

    def __init__(self, hold_sec: float = 1.8, grace_sec: float = 0.5, cooldown_sec: float = 30.0) -> None:
        self.hold_sec = max(0.0, hold_sec)
        self.grace_sec = max(0.0, grace_sec)
        self.cooldown_sec = max(0.0, cooldown_sec)
        self._start_ts: float | None = None
        self._last_seen_ts: float = 0.0
        self._last_notify_ts: float = -1e9

    def update(self, is_intruder: bool, door_locked: bool, now: float) -> bool:
        if not door_locked:
            self._start_ts = None
            return False
        if is_intruder:
            if (now - self._last_notify_ts) < self.cooldown_sec:
                self._start_ts = None
                return False
            if self._start_ts is None or (now - self._last_seen_ts) > self.grace_sec:
                self._start_ts = now
            self._last_seen_ts = now
            if (now - self._start_ts) >= self.hold_sec:
                self._last_notify_ts = now
                self._start_ts = None
                return True
            return False
        if self._start_ts is not None and (now - self._last_seen_ts) > self.grace_sec:
            self._start_ts = None
        return False


class DeviceStatusTracker:
    """Debounce device offline alerts and combine Single-Radio CAM+ESP32-D outages."""

    def __init__(self, offline_hold_sec: float = 20.0) -> None:
        self.offline_hold_sec = max(0.0, offline_hold_sec)
        self._seen_cam = False
        self._seen_d = False
        self._cam_down_since: float | None = None
        self._d_down_since: float | None = None
        self._cam_recovered_at: float | None = None
        self._reported_cam_off = False
        self._reported_d_off = False
        self._reported_combined_off = False

    def update(self, cam_now: bool, d_now: bool, now: float) -> list[tuple[str, float, str]]:
        events: list[tuple[str, float, str]] = []
        if cam_now:
            self._seen_cam = True
            self._cam_down_since = None
        elif self._seen_cam and self._cam_down_since is None:
            self._cam_down_since = now

        if d_now:
            self._seen_d = True
            self._d_down_since = None
        elif self._seen_d and self._d_down_since is None:
            self._d_down_since = now

        cam_down_dur = (now - self._cam_down_since) if (not cam_now and self._cam_down_since is not None) else 0.0
        d_down_dur = (now - self._d_down_since) if (not d_now and self._d_down_since is not None) else 0.0

        # Offline transitions (debounced)
        if not cam_now and self._seen_cam and not self._reported_cam_off and cam_down_dur >= self.offline_hold_sec:
            if self._seen_d and not d_now and not self._reported_d_off:
                self._reported_cam_off = True
                self._reported_d_off = True
                self._reported_combined_off = True
                self._cam_recovered_at = None
                events.append((
                    "ESP32-CAM & ESP32-D Offline",
                    0.0,
                    "PERINGATAN: Perangkat Smart Door (ESP32-CAM & ESP32-D) terputus (OFFLINE).",
                ))
            else:
                self._reported_cam_off = True
                events.append((
                    "ESP32-CAM Offline",
                    0.0,
                    "PERINGATAN: ESP32-CAM terputus (OFFLINE).",
                ))

        if cam_now and not d_now and self._seen_d and not self._reported_d_off and d_down_dur >= self.offline_hold_sec:
            self._reported_d_off = True
            events.append((
                "ESP32-D Offline",
                0.0,
                "PERINGATAN: ESP32-D (Smart Door) terputus (OFFLINE).",
            ))

        # Online recovery transitions
        if self._reported_combined_off:
            if cam_now and d_now:
                self._reported_combined_off = False
                self._reported_cam_off = False
                self._reported_d_off = False
                self._cam_recovered_at = None
                events.append((
                    "ESP32-CAM & ESP32-D Online",
                    1.0,
                    "Perangkat Smart Door (ESP32-CAM & ESP32-D) kembali ONLINE.",
                ))
            elif cam_now and not d_now:
                if self._cam_recovered_at is None:
                    self._cam_recovered_at = now
                if (now - self._cam_recovered_at) >= self.offline_hold_sec:
                    self._reported_combined_off = False
                    self._reported_cam_off = False
                    self._cam_recovered_at = None
                    self._reported_d_off = True
                    events.append((
                        "ESP32-CAM Online",
                        1.0,
                        "Perangkat ESP32-CAM kembali ONLINE (ESP32-D masih OFFLINE).",
                    ))
            else:
                self._cam_recovered_at = None
        else:
            if cam_now and self._reported_cam_off:
                self._reported_cam_off = False
                events.append((
                    "ESP32-CAM Online",
                    1.0,
                    "Perangkat ESP32-CAM kembali ONLINE.",
                ))
            if d_now and self._reported_d_off:
                self._reported_d_off = False
                events.append((
                    "ESP32-D Online",
                    1.0,
                    "Perangkat ESP32-D (Smart Door) kembali ONLINE.",
                ))

        return events


def _discover_stun_ip(timeout: float = 2.5) -> str:
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.settimeout(timeout)
            tid = os.urandom(12)
            s.sendto(struct.pack("!HHI12s", 1, 0, 0x2112A442, tid), ("stun.l.google.com", 19302))
            data, _ = s.recvfrom(1024)
        i = 20
        while i + 4 <= len(data):
            t, l = struct.unpack("!HH", data[i : i + 4])
            val = data[i + 4 : i + 4 + l]
            if t == 0x20 and len(val) >= 8:
                ip_bytes = bytes(b ^ ((0x2112A442 >> ((3 - k) * 8)) & 0xFF) for k, b in enumerate(val[4:8]))
                return socket.inet_ntoa(ip_bytes)
            i += 4 + ((l + 3) & ~3)
    except Exception:
        return ""
    return ""


class LoginBody(BaseModel):
    pin: str


class ToggleBody(BaseModel):
    enabled: bool


class DoorPinBody(BaseModel):
    pin: str


class TunnelBody(BaseModel):
    url: str


def _sign_session(secret: str, ts: int) -> str:
    msg = str(ts).encode("utf-8")
    sig = hmac.new(secret.encode("utf-8"), msg, hashlib.sha256).hexdigest()
    return f"{ts}.{sig}"


def _verify_session(secret: str, token: str | None) -> bool:
    if not token or "." not in token:
        return False
    ts_str, sig = token.split(".", 1)
    if not ts_str.isdigit():
        return False
    ts = int(ts_str)
    if abs(time.time() - ts) > SESSION_TTL_SEC:
        return False
    expected = _sign_session(secret, ts)
    return hmac.compare_digest(token, expected)


def create_app(
    settings: Settings | None = None,
    engine: FaceEngine | None = None,
    telegram_bot: TelegramBot | None = None,
) -> FastAPI:
    cfg = settings or load_settings()
    db = Database(cfg.db_path, cfg.faces_dir, cfg.snapshots_dir)
    face_engine = engine or FaceEngine(
        cfg.models_dir,
        score_threshold=cfg.face_score_threshold,
        match_threshold=cfg.face_match_threshold,
    )

    pin_salt = db.get_kv("door_pin_salt")
    pin_hash = db.get_kv("door_pin_hash")
    if not pin_salt or not pin_hash:
        pin_salt = secrets.token_hex(8)
        pin_hash = hash_door_pin(cfg.door_pin, pin_salt)
        db.set_kv("door_pin_salt", pin_salt)
        db.set_kv("door_pin_hash", pin_hash)

    state: dict[str, Any] = {
        "latest_raw_jpeg": None,
        "latest_annotated_jpeg": None,
        "frame_seq": 0,
        "last_frame_ts": 0.0,
        "fps": 0.0,
        "infer_ms": 0.0,
        "latest_detections": [],
        "esp32d": {
            "online": False,
            "locked": True,
            "unlockRemainingSec": 0,
            "alarm": False,
            "lockoutSec": 0,
            "expression": "IDLE",
            "flash": False,
            "offlinePinReady": False,
            "lastSeen": 0.0,
        },
        "face_state": "idle",
        "face_label": "",
        "face_progress_pct": 0,
        "last_face_cmd_ts": 0.0,
        "last_face_cmd_sig": ("idle", "", 0),
        "tunnel_url": "",
        "cooldowns": {},
        "login_failures": defaultdict(list),
        "enrolled": db.load_embeddings(),
        "last_ui_push_ts": 0.0,
        "last_db_future": None,
        "door_pin_salt": pin_salt,
        "door_pin_hash": pin_hash,
    }

    stream_queues: set[asyncio.Queue[bytes]] = set()
    ui_clients: set[WebSocket] = set()
    db_pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix="db")
    active_cam_ws: WebSocket | None = None
    main_loop: asyncio.AbstractEventLoop | None = None
    assembler = UdpFrameAssembler(cfg.cam_token)
    udp_queue: asyncio.Queue[bytes] = asyncio.Queue(maxsize=2)
    udp_transport_ref: asyncio.DatagramTransport | None = None
    cam_udp_addr: tuple[str, int] | None = None
    cam_udp_last_ts = 0.0
    ctrl_tx_seq = 0
    seen_evt_seqs: deque[int] = deque(maxlen=32)
    last_pin_sync_mono = 0.0
    face_tracker = FaceHoldTracker(
        hold_sec=cfg.face_unlock_hold_sec,
        grace_sec=cfg.face_unlock_grace_sec,
        cooldown_sec=cfg.face_retrigger_cooldown_sec,
    )
    intruder_tracker = IntruderHoldTracker(
        hold_sec=cfg.intruder_hold_sec,
        grace_sec=cfg.face_unlock_grace_sec,
        cooldown_sec=cfg.intruder_notify_cooldown_sec,
    )
    device_tracker = DeviceStatusTracker(offline_hold_sec=cfg.device_offline_hold_sec)
    ingest_stats: dict[str, Any] = {
        "proc_count": 0,
        "dropped": 0,
        "mjpeg_dropped": 0,
        "last_rx_mono": 0.0,
        "rx_gap_max": 0.0,
        "last_perf_mono": time.monotonic(),
        "prev_det_sig": (),
    }

    def _schedule_broadcast() -> None:
        if main_loop is not None and main_loop.is_running():
            asyncio.run_coroutine_threadsafe(broadcast_status(), main_loop)

    def _submit_event(label: str, status: str, score: float, jpeg: bytes | None) -> None:
        state["last_db_future"] = db_pool.submit(
            db.record_event, label, status, score, jpeg, cfg.max_snapshots
        )

    def _safe_udp_sendto(pkt: bytes, addr: tuple[str, int]) -> None:
        if udp_transport_ref is None:
            return
        try:
            udp_transport_ref.sendto(pkt, addr)
        except Exception:
            pass

    def _send_udp_ctrl(kind: int, payload: dict[str, Any], burst: int = 1) -> bool:
        nonlocal ctrl_tx_seq
        if (
            udp_transport_ref is None
            or cam_udp_addr is None
            or (time.monotonic() - cam_udp_last_ts) >= 15.0
            or main_loop is None
            or not main_loop.is_running()
        ):
            return False
        ctrl_tx_seq += 1
        pkt = pack_udp_ctrl(kind, ctrl_tx_seq, payload, cfg.cam_token)
        addr = cam_udp_addr
        main_loop.call_soon_threadsafe(_safe_udp_sendto, pkt, addr)
        if burst > 1:
            for delay in (0.04, 0.10):
                main_loop.call_soon_threadsafe(main_loop.call_later, delay, _safe_udp_sendto, pkt, addr)
        return True

    def _send_door_cmd(payload: dict[str, Any]) -> bool:
        burst = 1 if payload.get("action") == "face_state" else 3
        u = _send_udp_ctrl(CTRL_KIND_CMD, payload, burst=burst)
        m = mqtt_bridge.publish_door_cmd(payload)
        return u or m

    def _send_door_pin(salt: str, h: str) -> bool:
        u = _send_udp_ctrl(CTRL_KIND_PIN, {"salt": salt, "hash": h}, burst=3)
        m = mqtt_bridge.publish_door_pin(salt, h)
        return u or m

    def build_status_snapshot() -> dict:
        now = time.time()
        cam_online = (now - float(state["last_frame_ts"])) < 4.0
        d = state["esp32d"]
        d_online = bool(d["online"]) and (now - float(d["lastSeen"])) < 10.0
        wg_ctrl_ok = cam_udp_addr is not None and (time.monotonic() - cam_udp_last_ts) < 10.0
        return {
            "camOnline": cam_online,
            "esp32dOnline": d_online,
            "mqttConnected": mqtt_bridge.connected or wg_ctrl_ok,
            "telegramConfigured": tg_bot.configured,
            "fps": round(float(state["fps"]), 1),
            "inferMs": round(float(state["infer_ms"]), 1),
            "locked": bool(d["locked"]),
            "unlockRemainingSec": int(d["unlockRemainingSec"]),
            "alarm": bool(d["alarm"]),
            "lockoutSec": int(d["lockoutSec"]),
            "expression": str(d["expression"]),
            "flash": bool(d["flash"]),
            "offlinePinReady": bool(d["offlinePinReady"]),
            "faceState": str(state["face_state"]),
            "faceVerifyLabel": str(state["face_label"]),
            "faceProgressPct": int(state["face_progress_pct"]),
            "tunnelUrl": state["tunnel_url"],
            "detections": state["latest_detections"],
        }

    async def broadcast_status() -> None:
        if not ui_clients:
            return
        payload = build_status_snapshot()
        dead: list[WebSocket] = []
        for ws in list(ui_clients):
            try:
                await asyncio.wait_for(ws.send_json(payload), timeout=0.5)
            except Exception:
                dead.append(ws)
        for ws in dead:
            ui_clients.discard(ws)

    def _trigger_unlock(source: str, label: str, log_event: bool = True, notify_telegram: bool = True) -> bool:
        d = state["esp32d"]
        d["locked"] = False
        d["unlockRemainingSec"] = cfg.door_unlock_duration_sec
        d["expression"] = "UNLOCKED"
        sent = _send_door_cmd(
            {
                "action": "unlock",
                "source": source,
                "label": label,
                "durationSec": cfg.door_unlock_duration_sec,
            }
        )
        if log_event:
            ev_status = "Known" if source == "face" else "RemoteUnlock"
            _submit_event(label, ev_status, 1.0, state["latest_annotated_jpeg"])
            if notify_telegram:
                tg_bot.notify(f"Pintu TERBUKA ({cfg.door_unlock_duration_sec} dtk) — {label} [{source}].")
        _schedule_broadcast()
        return sent

    def _trigger_lock() -> bool:
        d = state["esp32d"]
        d["locked"] = True
        d["unlockRemainingSec"] = 0
        d["expression"] = "IDLE"
        sent = _send_door_cmd({"action": "lock"})
        _schedule_broadcast()
        return sent

    def _trigger_alarm(enabled: bool) -> bool:
        d = state["esp32d"]
        d["alarm"] = enabled
        sent = _send_door_cmd({"action": "alarm", "enabled": enabled})
        _schedule_broadcast()
        return sent

    def _trigger_deny() -> bool:
        d = state["esp32d"]
        d["expression"] = "ACCESS_DENIED"
        sent = _send_door_cmd({"action": "deny", "reason": "Ditolak pemilik"})
        _schedule_broadcast()
        return sent

    def _update_door_pin(new_pin: str) -> bool:
        clean = new_pin.strip()
        if len(clean) != 6 or not clean.isdigit():
            raise ValueError("PIN pintu harus tepat 6 digit angka")
        new_salt = secrets.token_hex(8)
        new_hash = hash_door_pin(clean, new_salt)
        db.set_kv("door_pin_salt", new_salt)
        db.set_kv("door_pin_hash", new_hash)
        state["door_pin_salt"] = new_salt
        state["door_pin_hash"] = new_hash
        return _send_door_pin(new_salt, new_hash)

    def on_mqtt_status(msg: dict) -> None:
        d = state["esp32d"]
        d["online"] = True
        d["lastSeen"] = time.time()
        if isinstance(msg.get("locked"), bool):
            d["locked"] = msg["locked"]
        if isinstance(msg.get("unlockRemainingSec"), (int, float)):
            d["unlockRemainingSec"] = max(0, int(msg["unlockRemainingSec"]))
        if isinstance(msg.get("alarm"), bool):
            d["alarm"] = msg["alarm"]
        if isinstance(msg.get("lockoutSec"), (int, float)):
            d["lockoutSec"] = max(0, int(msg["lockoutSec"]))
        if isinstance(msg.get("expression"), str) and msg["expression"]:
            d["expression"] = msg["expression"]
        if isinstance(msg.get("flash"), bool):
            d["flash"] = msg["flash"]
        if isinstance(msg.get("offlinePinReady"), bool):
            d["offlinePinReady"] = msg["offlinePinReady"]
        _schedule_broadcast()

    def on_door_event(msg: dict) -> None:
        ev = str(msg.get("event", "")).strip()
        snap = state["latest_annotated_jpeg"] or state["latest_raw_jpeg"]
        if ev == "bell":
            state["esp32d"]["expression"] = "BELL_RINGING"
            _submit_event("Bel Pintu Ditekan", "Bell", 0.0, snap)
            tg_bot.notify(
                "Bel pintu ditekan! Cek tamu di depan pintu.",
                photo_jpeg=snap,
                buttons=[[("Buka Pintu", "door:unlock"), ("Tolak", "door:deny")]],
            )
        elif ev == "pin_ok":
            state["esp32d"]["locked"] = False
            state["esp32d"]["expression"] = "UNLOCKED"
            _submit_event("PIN Pintu Benar", "PinOk", 1.0, snap)
            tg_bot.notify("Pintu TERBUKA melalui Keypad PIN.")
        elif ev == "pin_lockout":
            state["esp32d"]["alarm"] = True
            state["esp32d"]["lockoutSec"] = 30
            state["esp32d"]["expression"] = "LOCKOUT"
            _submit_event("Salah PIN 3x (Lockout 30 dtk)", "PinLockout", 0.0, snap)
            tg_bot.notify(
                "PERINGATAN: Salah PIN 3x berturut-turut! Keypad dikunci 30 detik & alarm aktif.",
                photo_jpeg=snap,
                buttons=[[("Matikan Alarm", "door:alarm_off")]],
            )
        elif ev == "unlocked":
            state["esp32d"]["locked"] = False
        elif ev == "locked":
            state["esp32d"]["locked"] = True
            state["esp32d"]["unlockRemainingSec"] = 0
        _schedule_broadcast()

    def on_telegram_action(action: str, arg: str, _chat_id: str) -> tuple[str, bytes | None]:
        if action == "status":
            st = build_status_snapshot()
            lock_txt = "TERKUNCI" if st["locked"] else f"TERBUKA ({st['unlockRemainingSec']}s)"
            return (
                f"Status Smart Door:\n"
                f"- Pintu: {lock_txt}\n"
                f"- Ekspresi: {st['expression']}\n"
                f"- Alarm: {'NYALA' if st['alarm'] else 'Mati'}\n"
                f"- CAM: {'Online' if st['camOnline'] else 'Offline'} ({st['fps']} FPS)\n"
                f"- ESP32-D: {'Online' if st['esp32dOnline'] else 'Offline'}",
                None,
            )
        if action == "snapshot":
            snap = state["latest_annotated_jpeg"] or state["latest_raw_jpeg"]
            if not snap:
                return "Belum ada frame aktif dari ESP32-CAM.", None
            return "Snapshot terbaru dari kamera depan:", snap
        if action == "unlock":
            _trigger_unlock("telegram", "Remote Telegram", log_event=True, notify_telegram=False)
            return f"Perintah BUKA PINTU ({cfg.door_unlock_duration_sec} detik) dikirim.", None
        if action == "lock":
            _trigger_lock()
            return "Perintah KUNCI PINTU dikirim.", None
        if action == "deny":
            _trigger_deny()
            return "Akses ditolak; layar robot menampilkan penolakan.", None
        if action == "alarm":
            low = arg.lower().strip()
            if low in ("off", "0", "stop", "mati"):
                _trigger_alarm(False)
                return "Alarm dimatikan.", None
            if low in ("on", "1", "nyala"):
                _trigger_alarm(True)
                return "Alarm dinyalakan (auto-stop 30 detik).", None
            next_state = not bool(state["esp32d"]["alarm"])
            _trigger_alarm(next_state)
            return ("Alarm dinyalakan." if next_state else "Alarm dimatikan."), None
        if action == "setpin":
            try:
                _update_door_pin(arg)
            except ValueError as exc:
                return str(exc), None
            return "PIN pintu 6 digit berhasil diperbarui dan disinkronkan ke ESP32-D.", None
        if action == "ignore":
            return "Diabaikan.", None
        return "Perintah tidak dikenali.", None

    mqtt_bridge = MqttBridge(
        host=cfg.mqtt_host,
        port=cfg.mqtt_port,
        username=cfg.mqtt_user,
        password=cfg.mqtt_pass,
        use_tls=cfg.mqtt_tls,
        prefix=cfg.mqtt_prefix,
        on_status=on_mqtt_status,
        on_door_event=on_door_event,
    )
    tg_bot = telegram_bot or TelegramBot(
        token=cfg.telegram_bot_token,
        chat_ids=cfg.telegram_chat_ids,
        enabled=cfg.telegram_enabled,
        on_action=on_telegram_action,
    )

    def require_auth(request: Request) -> None:
        if not _verify_session(cfg.session_secret, request.cookies.get(SESSION_COOKIE)):
            raise HTTPException(status_code=401, detail="PIN diperlukan")

    async def ingest_frame(raw_jpeg: bytes) -> bool:
        if not raw_jpeg:
            return False
        now_rx = time.monotonic()
        last_rx = float(ingest_stats["last_rx_mono"])
        if last_rx > 0:
            ingest_stats["rx_gap_max"] = max(float(ingest_stats["rx_gap_max"]), (now_rx - last_rx) * 1000.0)
        ingest_stats["last_rx_mono"] = now_rx

        try:
            annotated, detections, infer_ms = await asyncio.to_thread(
                face_engine.process_frame, raw_jpeg, state["enrolled"]
            )
        except ValueError:
            return False

        ingest_stats["proc_count"] += 1
        now = time.time()
        prev_ts = float(state["last_frame_ts"])
        if prev_ts > 0:
            dt = max(0.001, now - prev_ts)
            inst_fps = 1.0 / dt
            state["fps"] = inst_fps if state["fps"] == 0 else (state["fps"] * 0.8 + inst_fps * 0.2)
        state["last_frame_ts"] = now
        state["infer_ms"] = infer_ms
        state["latest_raw_jpeg"] = raw_jpeg
        state["latest_annotated_jpeg"] = annotated
        state["frame_seq"] += 1
        state["latest_detections"] = [
            {"label": d.label, "status": d.status, "score": round(d.score, 3), "box": list(d.box)}
            for d in detections
        ]

        _maybe_log_detections(detections, annotated, now, cfg, db, state, db_pool)

        # Evaluasi tahan wajah Known 3 detik + update ekspresi ESP32-D + alert Intruder Telegram
        f_state, f_label, f_pct, should_unlock = face_tracker.update(detections, now_rx)
        state["face_state"] = f_state
        state["face_label"] = f_label
        state["face_progress_pct"] = f_pct

        if should_unlock:
            _trigger_unlock("face", f_label, log_event=False)
            tg_bot.notify(
                f"Pintu TERBUKA otomatis ({cfg.door_unlock_duration_sec} dtk) — Wajah terdaftar: {f_label}.",
                photo_jpeg=annotated,
            )

        rounded_pct = (f_pct // 10) * 10
        sig = (f_state, f_label, rounded_pct)
        if sig != state["last_face_cmd_sig"] and (
            sig[0] != state["last_face_cmd_sig"][0] or (now_rx - float(state["last_face_cmd_ts"])) >= 0.35
        ):
            state["last_face_cmd_sig"] = sig
            state["last_face_cmd_ts"] = now_rx
            _send_door_cmd(
                {
                    "action": "face_state",
                    "state": f_state,
                    "label": f_label,
                    "progressPct": f_pct,
                }
            )

        if intruder_tracker.update(
            is_intruder=(f_state == "intruder"),
            door_locked=bool(state["esp32d"]["locked"]),
            now=now_rx,
        ):
            tg_bot.notify(
                "PERINGATAN: Wajah tidak dikenal (Intruder) terdeteksi di depan pintu.",
                photo_jpeg=annotated,
                buttons=[
                    [("Buka Pintu", "door:unlock"), ("Bunyikan Alarm", "door:alarm_on")],
                    [("Abaikan", "door:ignore")],
                ],
            )

        for q in list(stream_queues):
            if q.full():
                try:
                    q.get_nowait()
                    ingest_stats["mjpeg_dropped"] += 1
                except asyncio.QueueEmpty:
                    pass
            try:
                q.put_nowait(annotated)
            except asyncio.QueueFull:
                pass

        det_sig = tuple((d.status, d.label) for d in detections)
        if (
            (now - float(state["last_ui_push_ts"])) >= 0.25
            or det_sig != ingest_stats["prev_det_sig"]
            or state["frame_seq"] == 1
        ):
            ingest_stats["prev_det_sig"] = det_sig
            state["last_ui_push_ts"] = now
            await broadcast_status()

        mono_now = time.monotonic()
        dt_perf = mono_now - float(ingest_stats["last_perf_mono"])
        if dt_perf >= 10.0:
            inc_drop = assembler.incomplete_dropped
            assembler.incomplete_dropped = 0
            print(
                f"[PERF] fps={ingest_stats['proc_count'] / dt_perf:.1f} q_drop={ingest_stats['dropped']} "
                f"mjpeg_drop={ingest_stats['mjpeg_dropped']} inc={inc_drop} infer_ms={infer_ms:.1f} "
                f"rx_gap_max_ms={ingest_stats['rx_gap_max']:.0f}",
                flush=True,
            )
            ingest_stats["proc_count"] = 0
            ingest_stats["dropped"] = 0
            ingest_stats["mjpeg_dropped"] = 0
            ingest_stats["rx_gap_max"] = 0.0
            ingest_stats["last_perf_mono"] = mono_now
        return True

    class _UdpVideoProtocol(asyncio.DatagramProtocol):
        def datagram_received(self, data: bytes, addr: tuple[str, int]) -> None:
            nonlocal cam_udp_addr, cam_udp_last_ts, last_pin_sync_mono
            if data.startswith(CTRL_MAGIC):
                parsed = unpack_udp_ctrl(data, cfg.cam_token)
                if parsed is None:
                    return
                cam_udp_addr = addr
                cam_udp_last_ts = time.monotonic()
                kind, seq, msg = parsed
                if kind == CTRL_KIND_STATUS:
                    on_mqtt_status(msg)
                    if (
                        msg.get("pinHash8") != state["door_pin_hash"][:8]
                        and (cam_udp_last_ts - last_pin_sync_mono) >= 3.0
                    ):
                        last_pin_sync_mono = cam_udp_last_ts
                        _send_udp_ctrl(
                            CTRL_KIND_PIN,
                            {"salt": state["door_pin_salt"], "hash": state["door_pin_hash"]},
                            burst=2,
                        )
                elif kind == CTRL_KIND_EVENT:
                    if seq not in seen_evt_seqs:
                        seen_evt_seqs.append(seq)
                        on_door_event(msg)
                return

            jpeg = assembler.feed(data)
            if jpeg is None:
                return
            cam_udp_addr = addr
            cam_udp_last_ts = time.monotonic()
            if udp_queue.full():
                try:
                    udp_queue.get_nowait()
                    ingest_stats["dropped"] += 1
                except asyncio.QueueEmpty:
                    pass
            try:
                udp_queue.put_nowait(jpeg)
            except asyncio.QueueFull:
                pass

    async def _udp_worker() -> None:
        while True:
            jpeg = await udp_queue.get()
            await ingest_frame(jpeg)

    async def _device_monitor() -> None:
        wake_ip = _parse_wake_ip(cfg.cam_lan_ip)
        last_wake_mono = 0.0
        while True:
            await asyncio.sleep(5.0)
            snap = build_status_snapshot()
            cam_now = bool(snap["camOnline"])
            if not cam_now and wake_ip:
                now_m = time.monotonic()
                if (now_m - last_wake_mono) >= 10.0:
                    last_wake_mono = now_m
                    try:
                        proc = await asyncio.create_subprocess_exec(
                            "ping", "-c", "1", "-W", "1", wake_ip,
                            stdout=asyncio.subprocess.DEVNULL,
                            stderr=asyncio.subprocess.DEVNULL,
                        )
                        await asyncio.wait_for(proc.wait(), timeout=2.5)
                    except (OSError, asyncio.TimeoutError):
                        pass
            d_now = bool(snap["esp32dOnline"])
            for label, score, msg in device_tracker.update(cam_now, d_now, time.monotonic()):
                _submit_event(label, "DeviceStatus", score, None)
                tg_bot.notify(msg)

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        nonlocal main_loop, udp_transport_ref
        main_loop = asyncio.get_running_loop()
        mqtt_bridge.publish_door_pin(pin_salt, pin_hash)
        mqtt_bridge.start()
        tg_bot.start()

        udp_transport = None
        udp_worker_task = None
        if cfg.udp_port >= 0:
            udp_transport, _ = await main_loop.create_datagram_endpoint(
                _UdpVideoProtocol,
                local_addr=(cfg.udp_host, cfg.udp_port),
            )
            udp_transport_ref = udp_transport
            sock = udp_transport.get_extra_info("socket")
            if sock is not None:
                try:
                    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1048576)
                except OSError:
                    pass
            app.state.udp_port = sock.getsockname()[1] if sock else cfg.udp_port
            udp_worker_task = asyncio.create_task(_udp_worker())

        monitor_task = asyncio.create_task(_device_monitor())

        if cfg.mqtt_host and not cfg.enable_tunnel:
            def _publish_wg() -> None:
                ep = cfg.wg_endpoint or _discover_stun_ip()
                if ep:
                    url = f"wg://{ep}:{cfg.wg_port}"
                    state["tunnel_url"] = url
                    mqtt_bridge.publish_tunnel_url(url)
                    _schedule_broadcast()

            threading.Thread(target=_publish_wg, daemon=True).start()

        try:
            await asyncio.to_thread(face_engine.load)
        except Exception as exc:
            print(f"[WARN] Gagal memuat model ONNX saat startup: {exc}")
        yield
        monitor_task.cancel()
        try:
            await monitor_task
        except asyncio.CancelledError:
            pass
        if udp_transport is not None:
            udp_transport_ref = None
            udp_transport.close()
        if udp_worker_task is not None:
            udp_worker_task.cancel()
            try:
                await udp_worker_task
            except asyncio.CancelledError:
                pass
        tg_bot.stop()
        mqtt_bridge.stop()
        db_pool.shutdown(wait=True)

    app = FastAPI(title="IoT Smart CCTV & Smart Door", lifespan=lifespan)
    app.state.settings = cfg
    app.state.db = db
    app.state.engine = face_engine
    app.state.state = state
    app.state.mqtt = mqtt_bridge
    app.state.telegram = tg_bot
    app.state.udp_port = cfg.udp_port

    @app.get("/api/health")
    def health() -> dict:
        return {"ok": True}

    @app.get("/api/auth/me")
    def auth_me(request: Request) -> dict:
        return {"authenticated": _verify_session(cfg.session_secret, request.cookies.get(SESSION_COOKIE))}

    @app.post("/api/auth/login")
    def auth_login(body: LoginBody, request: Request, response: Response) -> dict:
        client_ip = request.client.host if request.client else "unknown"
        now = time.time()
        failures = [t for t in state["login_failures"][client_ip] if now - t < 60]
        state["login_failures"][client_ip] = failures
        if len(failures) >= 8:
            raise HTTPException(status_code=429, detail="Terlalu banyak percobaan PIN, tunggu 1 menit")

        if not hmac.compare_digest(body.pin.strip(), cfg.dashboard_pin):
            state["login_failures"][client_ip].append(now)
            raise HTTPException(status_code=401, detail="PIN salah")

        state["login_failures"][client_ip].clear()
        token = _sign_session(cfg.session_secret, int(now))
        is_https = request.headers.get("x-forwarded-proto") == "https" or request.url.scheme == "https"
        response.set_cookie(
            key=SESSION_COOKIE,
            value=token,
            httponly=True,
            samesite="lax",
            secure=is_https,
            max_age=SESSION_TTL_SEC,
            path="/",
        )
        return {"ok": True}

    @app.post("/api/auth/logout")
    def auth_logout(response: Response) -> dict:
        response.delete_cookie(SESSION_COOKIE, path="/")
        return {"ok": True}

    @app.post("/internal/tunnel-url")
    async def set_tunnel_url(body: TunnelBody, request: Request) -> dict:
        client_host = request.client.host if request.client else ""
        if client_host not in ("127.0.0.1", "::1") or "cf-connecting-ip" in request.headers:
            raise HTTPException(status_code=403, detail="Forbidden")
        url = body.url.strip()
        if not url:
            raise HTTPException(status_code=400, detail="URL kosong")
        state["tunnel_url"] = url
        published = mqtt_bridge.publish_tunnel_url(url)
        await broadcast_status()
        return {"ok": True, "published": published, "url": url}

    @app.get("/api/status", dependencies=[Depends(require_auth)])
    def get_status() -> dict:
        return build_status_snapshot()

    @app.post("/api/door/unlock", dependencies=[Depends(require_auth)])
    async def door_unlock() -> dict:
        sent = _trigger_unlock("web", "Remote Web Dashboard", log_event=True)
        return {"ok": True, "sent": sent}

    @app.post("/api/door/lock", dependencies=[Depends(require_auth)])
    async def door_lock() -> dict:
        sent = _trigger_lock()
        return {"ok": True, "sent": sent}

    @app.post("/api/door/alarm", dependencies=[Depends(require_auth)])
    async def door_alarm(body: ToggleBody) -> dict:
        sent = _trigger_alarm(body.enabled)
        return {"ok": True, "sent": sent, "alarm": body.enabled}

    @app.post("/api/door/flash", dependencies=[Depends(require_auth)])
    async def door_flash(body: ToggleBody) -> dict:
        state["esp32d"]["flash"] = body.enabled
        sent = _send_door_cmd({"action": "flash", "enabled": body.enabled})
        await broadcast_status()
        return {"ok": True, "sent": sent, "flash": body.enabled}

    @app.post("/api/door/pin", dependencies=[Depends(require_auth)])
    async def update_door_pin(body: DoorPinBody) -> dict:
        try:
            published = _update_door_pin(body.pin)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        return {"ok": True, "published": published}

    @app.post("/api/telegram/test", dependencies=[Depends(require_auth)])
    async def telegram_test() -> dict:
        ok, message = await asyncio.to_thread(tg_bot.send_test)
        if not ok:
            raise HTTPException(status_code=400, detail=message)
        return {"ok": True, "message": message}

    @app.get("/api/faces", dependencies=[Depends(require_auth)])
    def list_faces() -> dict:
        return {"faces": db.list_faces()}

    @app.post("/api/faces", dependencies=[Depends(require_auth)])
    async def create_face(
        name: str = Form(...),
        source: str = Form("upload"),
        file: UploadFile | None = File(None),
    ) -> dict:
        if source == "snapshot":
            raw_jpeg = state["latest_raw_jpeg"]
            if not raw_jpeg:
                raise HTTPException(status_code=400, detail="Belum ada frame kamera aktif")
            image_bytes = raw_jpeg
        else:
            if file is None:
                raise HTTPException(status_code=400, detail="File foto wajah diperlukan")
            image_bytes = await file.read()

        try:
            embedding, thumb_jpeg = await asyncio.to_thread(face_engine.extract_embedding, image_bytes)
            record = db.add_face(name, embedding, thumb_jpeg)
            state["enrolled"] = db.load_embeddings()
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc
        return {"face": record}

    @app.delete("/api/faces/{face_id}", dependencies=[Depends(require_auth)])
    def remove_face(face_id: int) -> dict:
        if not db.delete_face(face_id):
            raise HTTPException(status_code=404, detail="Wajah tidak ditemukan")
        state["enrolled"] = db.load_embeddings()
        return {"ok": True}

    @app.get("/api/faces/{filename}", dependencies=[Depends(require_auth)])
    def get_face_photo(filename: str):
        safe_path = (cfg.faces_dir / Path(filename).name).resolve()
        if safe_path.parent != cfg.faces_dir.resolve() or not safe_path.is_file():
            raise HTTPException(status_code=404, detail="Foto tidak ditemukan")
        return FileResponse(safe_path, media_type="image/jpeg")

    @app.get("/api/events", dependencies=[Depends(require_auth)])
    async def list_events(limit: int = Query(50, ge=1, le=200), status: str | None = None) -> dict:
        fut = state["last_db_future"]
        if isinstance(fut, Future) and not fut.done():
            await asyncio.to_thread(fut.result)
        return {"events": db.list_events(limit=limit, status=status)}

    @app.get("/api/snapshots/{filename}", dependencies=[Depends(require_auth)])
    def get_snapshot(filename: str):
        safe_path = (cfg.snapshots_dir / Path(filename).name).resolve()
        if safe_path.parent != cfg.snapshots_dir.resolve() or not safe_path.is_file():
            raise HTTPException(status_code=404, detail="Snapshot tidak ditemukan")
        return FileResponse(safe_path, media_type="image/jpeg")

    @app.get("/api/stream", dependencies=[Depends(require_auth)])
    async def mjpeg_stream(request: Request):
        async def frame_generator():
            q: asyncio.Queue[bytes] = asyncio.Queue(maxsize=2)
            if state["latest_annotated_jpeg"]:
                q.put_nowait(state["latest_annotated_jpeg"])
            stream_queues.add(q)
            try:
                while True:
                    if await request.is_disconnected():
                        break
                    try:
                        frame = await asyncio.wait_for(q.get(), timeout=2.5)
                    except asyncio.TimeoutError:
                        continue
                    yield (
                        b"--frame\r\n"
                        b"Content-Type: image/jpeg\r\n"
                        + f"Content-Length: {len(frame)}\r\n\r\n".encode("ascii")
                        + frame
                        + b"\r\n"
                    )
            finally:
                stream_queues.discard(q)

        return StreamingResponse(
            frame_generator(),
            media_type="multipart/x-mixed-replace; boundary=frame",
            headers={"Cache-Control": "no-store, no-cache, no-transform", "X-Accel-Buffering": "no"},
        )

    @app.websocket("/ws/ui")
    async def ws_ui(websocket: WebSocket):
        if not _verify_session(cfg.session_secret, websocket.cookies.get(SESSION_COOKIE)):
            await websocket.close(code=4401)
            return
        await websocket.accept()
        ui_clients.add(websocket)
        try:
            await websocket.send_json(build_status_snapshot())
            while True:
                await websocket.receive_text()
        except WebSocketDisconnect:
            pass
        finally:
            ui_clients.discard(websocket)

    @app.websocket("/ws/cam")
    async def ws_cam(websocket: WebSocket, token: str = Query("")):
        nonlocal active_cam_ws
        if not hmac.compare_digest(token, cfg.cam_token):
            await websocket.close(code=4403)
            return
        await websocket.accept()

        prev_ws = active_cam_ws
        active_cam_ws = websocket
        if prev_ws is not None and prev_ws is not websocket:
            try:
                await prev_ws.close()
            except Exception:
                pass

        try:
            while True:
                try:
                    raw_jpeg = await asyncio.wait_for(websocket.receive_bytes(), timeout=15.0)
                except asyncio.TimeoutError:
                    break
                await ingest_frame(raw_jpeg)
        except WebSocketDisconnect:
            pass
        finally:
            if active_cam_ws is websocket:
                active_cam_ws = None

    if (cfg.public_dir / "index.html").is_file():
        assets_dir = cfg.public_dir / "assets"
        if assets_dir.is_dir():
            app.mount("/assets", StaticFiles(directory=assets_dir), name="assets")

        @app.get("/{full_path:path}")
        def serve_spa(full_path: str):
            if full_path.startswith("api/") or full_path.startswith("ws/"):
                return JSONResponse({"detail": "Not found"}, status_code=404)
            candidate = (cfg.public_dir / full_path).resolve()
            if full_path and candidate.is_file() and cfg.public_dir.resolve() in candidate.parents:
                return FileResponse(candidate)
            return FileResponse(cfg.public_dir / "index.html")

    return app


def _maybe_log_detections(
    detections: list[DetectionResult],
    annotated_jpeg: bytes,
    now: float,
    cfg: Settings,
    db: Database,
    state: dict[str, Any],
    db_pool: ThreadPoolExecutor,
) -> None:
    cooldowns: dict[str, float] = state["cooldowns"]
    for det in detections:
        key = f"{det.status}:{det.label}"
        last_ts = cooldowns.get(key, 0.0)
        if now - last_ts >= cfg.cooldown_sec:
            cooldowns[key] = now
            state["last_db_future"] = db_pool.submit(
                db.record_event, det.label, det.status, det.score, annotated_jpeg, cfg.max_snapshots
            )


app = create_app()
