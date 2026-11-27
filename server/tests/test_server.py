from __future__ import annotations

from dataclasses import replace
import hashlib
import hmac
import os
import socket
import struct
import sys
import time
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import cv2
import numpy as np
from fastapi.testclient import TestClient

SERVER_DIR = Path(__file__).resolve().parents[1]
if str(SERVER_DIR) not in sys.path:
    sys.path.insert(0, str(SERVER_DIR))

from app import (
    CTRL_KIND_CMD,
    CTRL_KIND_EVENT,
    CTRL_KIND_PIN,
    CTRL_KIND_STATUS,
    DeviceStatusTracker,
    FaceHoldTracker,
    IntruderHoldTracker,
    UDP_HDR_STRUCT,
    UdpFrameAssembler,
    _parse_wake_ip,
    create_app,
    hash_door_pin,
    pack_udp_ctrl,
    unpack_udp_ctrl,
)
from config import load_settings
from db import Database
from telegram_bot import TelegramBot
from vision import DetectionResult


def _build_udp_chunks(frame_id: int, jpeg_bytes: bytes, token: str, chunk_size: int = 1280) -> list[bytes]:
    key = token.encode("utf-8")
    parts = [jpeg_bytes[i : i + chunk_size] for i in range(0, len(jpeg_bytes), chunk_size)]
    total = len(parts)
    pkts: list[bytes] = []
    for idx, chunk in enumerate(parts):
        prefix = struct.pack("<2sBBIHH", b"EV", 1, 0, frame_id, idx, total)
        tag = hmac.new(key, prefix + chunk, hashlib.sha256).digest()[:8]
        pkts.append(prefix + tag + chunk)
    return pkts


def _make_jpeg_bytes(width: int = 320, height: int = 240) -> bytes:
    img = np.zeros((height, width, 3), dtype=np.uint8)
    cv2.rectangle(img, (80, 60), (240, 180), (180, 200, 220), -1)
    ok, buf = cv2.imencode(".jpg", img)
    assert ok
    return buf.tobytes()


class StubFaceEngine:
    def __init__(self, status: str = "Intruder", label: str = "Orang Asing", score: float = 0.21) -> None:
        self.status = status
        self.label = label
        self.score = score

    def load(self) -> None:
        return None

    def process_frame(self, jpeg_bytes: bytes, enrolled: list) -> tuple[bytes, list[DetectionResult], float]:
        det = DetectionResult(label=self.label, status=self.status, score=self.score, box=(60, 40, 120, 120))
        return jpeg_bytes, [det], 12.5

    def extract_embedding(self, image_bytes: bytes) -> tuple[np.ndarray, bytes]:
        return np.ones((1, 128), dtype=np.float32), _make_jpeg_bytes(112, 112)


class ServerTests(unittest.TestCase):
    def test_db_faces_and_snapshot_pruning(self) -> None:
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            db = Database(root / "cctv.db", root / "faces", root / "snapshots")
            face = db.add_face("Farrel", np.ones(128, dtype=np.float32), _make_jpeg_bytes(64, 64))
            self.assertEqual(face["name"], "Farrel")
            self.assertEqual(len(db.list_faces()), 1)
            self.assertEqual(len(db.load_embeddings()), 1)

            jpg = _make_jpeg_bytes()
            for i in range(5):
                db.record_event(f"Orang {i}", "Intruder", 0.1, jpg, max_snapshots=3)
            events = db.list_events(limit=10)
            self.assertEqual(len(events), 3)
            self.assertEqual(len(list((root / "snapshots").glob("*.jpg"))), 3)

            self.assertTrue(db.delete_face(face["id"]))
            self.assertEqual(len(db.list_faces()), 0)

    def test_auth_ws_cam_and_enrollment(self) -> None:
        with TemporaryDirectory() as tmp:
            cfg = replace(load_settings(Path(tmp)), udp_port=0)
            app = create_app(settings=cfg, engine=StubFaceEngine(status="Known", label="Farrel", score=0.72))

            with TestClient(app) as client:
                self.assertEqual(client.get("/api/health").status_code, 200)
                self.assertEqual(client.get("/api/status").status_code, 401)
                self.assertEqual(client.post("/api/auth/login", json={"pin": "000000"}).status_code, 401)

                login = client.post("/api/auth/login", json={"pin": cfg.dashboard_pin})
                self.assertEqual(login.status_code, 200)
                self.assertTrue(client.get("/api/auth/me").json()["authenticated"])

                # Camera WebSocket auth & binary frame ingest
                with client.websocket_connect(f"/ws/cam?token={cfg.cam_token}") as ws:
                    ws.send_bytes(_make_jpeg_bytes())

                status = client.get("/api/status").json()
                self.assertTrue(status["camOnline"])
                self.assertEqual(status["detections"][0]["label"], "Farrel")

                events = client.get("/api/events").json()["events"]
                self.assertEqual(len(events), 1)
                self.assertEqual(events[0]["status"], "Known")

                # Live snapshot face enrollment
                enroll = client.post("/api/faces", data={"name": "Farrel", "source": "snapshot"})
                self.assertEqual(enroll.status_code, 200)
                self.assertEqual(len(client.get("/api/faces").json()["faces"]), 1)

    def test_static_frontend_served_from_server_public(self) -> None:
        real_cfg = replace(load_settings(Path(os.getenv("IOT_CCTV_DIR") or SERVER_DIR)), udp_port=0)
        app = create_app(settings=real_cfg, engine=StubFaceEngine())
        with TestClient(app) as client:
            res = client.get("/")
            self.assertEqual(res.status_code, 200)
            self.assertIn("IoT Smart CCTV", res.text)
            self.assertIn('name="color-scheme"', res.text)

    def test_vision_track_cache_lookup(self) -> None:
        from vision import FaceEngine

        eng = FaceEngine(SERVER_DIR / "models")
        eng._cached_tracks = [(120.0, 90.0, "Farrel", "Known", 0.71)]
        self.assertEqual(eng._pick_cached_track(135.0, 95.0), ("Farrel", "Known", 0.71))
        self.assertIsNone(eng._pick_cached_track(220.0, 95.0))

    def test_udp_assembler_out_of_order_auth_and_expiry(self) -> None:
        token = "secret-udp-token"
        asm = UdpFrameAssembler(token)
        jpg = _make_jpeg_bytes(640, 480)
        chunks = _build_udp_chunks(42, jpg, token, chunk_size=500)
        self.assertGreater(len(chunks), 2)

        # Paket HMAC salah / korup harus ditolak
        bad = bytearray(chunks[0])
        bad[-1] ^= 0xFF
        self.assertIsNone(asm.feed(bytes(bad), now=1.0))

        # Reassembly out-of-order tetap menghasilkan JPEG utuh
        for pkt in reversed(chunks[1:]):
            self.assertIsNone(asm.feed(pkt, now=1.0))
        out = asm.feed(chunks[0], now=1.05)
        self.assertEqual(out, jpg)
        # Duplikat frame_id diabaikan
        self.assertIsNone(asm.feed(chunks[0], now=1.06))

        # Frame tidak lengkap harus kadaluarsa dan tidak menghalangi frame baru
        stale = _build_udp_chunks(43, jpg, token, chunk_size=500)
        self.assertIsNone(asm.feed(stale[0], now=2.0))
        fresh = _build_udp_chunks(44, jpg, token, chunk_size=len(jpg))
        self.assertEqual(asm.feed(fresh[0], now=2.6), jpg)
        self.assertNotIn(43, asm._frames)

    def test_udp_video_ingest_endpoint(self) -> None:
        with TemporaryDirectory() as tmp:
            cfg = replace(load_settings(Path(tmp)), udp_host="127.0.0.1", udp_port=0)
            app = create_app(settings=cfg, engine=StubFaceEngine(status="Known", label="Farrel", score=0.77))
            with TestClient(app) as client:
                self.assertGreater(app.state.udp_port, 0)
                login = client.post("/api/auth/login", json={"pin": cfg.dashboard_pin})
                self.assertEqual(login.status_code, 200)

                jpg = _make_jpeg_bytes(640, 480)
                pkts = _build_udp_chunks(99, jpg, cfg.cam_token, chunk_size=800)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                    for pkt in pkts:
                        s.sendto(pkt, ("127.0.0.1", app.state.udp_port))

                deadline = time.monotonic() + 2.0
                status = {}
                while time.monotonic() < deadline:
                    status = client.get("/api/status").json()
                    if status.get("camOnline"):
                        break
                    time.sleep(0.05)
                self.assertTrue(status.get("camOnline"))
                self.assertEqual(status["detections"][0]["label"], "Farrel")

    def test_face_hold_tracker_3s_grace_and_cooldown(self) -> None:
        tracker = FaceHoldTracker(hold_sec=3.0, grace_sec=0.5, cooldown_sec=10.0)
        known = [DetectionResult(label="Farrel", status="Known", score=0.75, box=(0, 0, 50, 50))]
        intruder = [DetectionResult(label="Orang Asing", status="Intruder", score=0.2, box=(0, 0, 50, 50))]

        self.assertEqual(tracker.update(known, 10.0), ("verifying", "Farrel", 0, False))
        self.assertEqual(tracker.update(known, 10.4), ("verifying", "Farrel", 13, False))
        self.assertEqual(tracker.update(known, 10.8), ("verifying", "Farrel", 27, False))
        self.assertEqual(tracker.update(known, 11.2), ("verifying", "Farrel", 40, False))
        self.assertEqual(tracker.update(known, 11.5), ("verifying", "Farrel", 50, False))
        # Kedip 0.4s (<= 0.5s grace) tidak me-reset timer
        self.assertEqual(tracker.update([], 11.9), ("verifying", "Farrel", 50, False))
        self.assertEqual(tracker.update(known, 12.0), ("verifying", "Farrel", 67, False))
        self.assertEqual(tracker.update(known, 12.4), ("verifying", "Farrel", 80, False))
        self.assertEqual(tracker.update(known, 12.8), ("verifying", "Farrel", 93, False))
        # Tepat >= 3.0s memicu unlock sekali
        self.assertEqual(tracker.update(known, 13.0), ("known", "Farrel", 100, True))
        # Dalam cooldown 10 detik tidak membuka ulang
        self.assertEqual(tracker.update(known, 15.0), ("known", "Farrel", 100, False))
        # Setelah cooldown 10 detik selesai, mulai siklus baru & dropout > 0.5s mereset
        self.assertEqual(tracker.update(known, 24.0), ("verifying", "Farrel", 0, False))
        self.assertEqual(tracker.update([], 25.0), ("idle", "", 0, False))
        self.assertEqual(tracker.update(intruder, 25.5), ("intruder", "Orang Asing", 0, False))

    def test_door_controls_pin_and_events(self) -> None:
        with TemporaryDirectory() as tmp:
            cfg = replace(load_settings(Path(tmp)), udp_port=0)
            app = create_app(settings=cfg, engine=StubFaceEngine(status="Known", label="Farrel", score=0.72))
            with TestClient(app) as client:
                self.assertEqual(client.post("/api/auth/login", json={"pin": cfg.dashboard_pin}).status_code, 200)

                self.assertEqual(client.post("/api/door/unlock").status_code, 200)
                st = client.get("/api/status").json()
                self.assertFalse(st["locked"])

                self.assertEqual(client.post("/api/door/lock").status_code, 200)
                self.assertTrue(client.get("/api/status").json()["locked"])

                self.assertEqual(client.post("/api/door/alarm", json={"enabled": True}).status_code, 200)
                self.assertTrue(client.get("/api/status").json()["alarm"])

                self.assertEqual(client.post("/api/door/flash", json={"enabled": True}).status_code, 200)
                self.assertTrue(client.get("/api/status").json()["flash"])

                # Validasi PIN harus tepat 6 digit angka
                self.assertEqual(client.post("/api/door/pin", json={"pin": "12ab"}).status_code, 400)
                self.assertEqual(client.post("/api/door/pin", json={"pin": "246810"}).status_code, 200)
                salt = app.state.db.get_kv("door_pin_salt")
                stored_hash = app.state.db.get_kv("door_pin_hash")
                self.assertIsNotNone(salt)
                self.assertEqual(stored_hash, hash_door_pin("246810", salt or ""))

                # Simulasi event bel & lockout dari ESP32-D via callback MQTT
                app.state.mqtt.on_door_event({"event": "bell"})
                app.state.mqtt.on_door_event({"event": "pin_lockout"})
                events = client.get("/api/events").json()["events"]
                statuses = {e["status"] for e in events}
                self.assertIn("RemoteUnlock", statuses)
                self.assertIn("Bell", statuses)
                self.assertIn("PinLockout", statuses)

    def test_telegram_bot_whitelist_commands_and_callbacks(self) -> None:
        calls: list[tuple[str, str]] = []
        actions: list[tuple[str, str, str]] = []

        def fake_req(method: str, body: bytes, ctype: str, timeout: float) -> dict:
            calls.append((method, ctype))
            return {"ok": True, "result": {}}

        def fake_action(action: str, arg: str, chat_id: str) -> tuple[str, bytes | None]:
            actions.append((action, arg, chat_id))
            return (f"done:{action}:{arg}", None)

        bot = TelegramBot(
            token="12345:TEST_TOKEN",
            chat_ids=("111222",),
            enabled=True,
            on_action=fake_action,
            request_fn=fake_req,
        )
        # Chat tidak ada di whitelist harus ditolak
        self.assertFalse(bot.handle_update({"message": {"chat": {"id": 999}, "text": "/unlock"}}))
        self.assertEqual(actions, [])

        # Perintah teks & inline button dari chat whitelist harus diproses
        self.assertTrue(bot.handle_update({"message": {"chat": {"id": 111222}, "text": "/setpin 135790"}}))
        self.assertTrue(
            bot.handle_update(
                {
                    "callback_query": {
                        "id": "cb1",
                        "data": "door:alarm_on",
                        "message": {"chat": {"id": 111222}},
                    }
                }
            )
        )
        self.assertEqual(actions, [("setpin", "135790", "111222"), ("alarm", "on", "111222")])
        self.assertTrue(any(m == "answerCallbackQuery" for m, _ in calls))
        bot.stop()

    def test_udp_control_bridge_status_event_cmd_and_pin(self) -> None:
        with TemporaryDirectory() as tmp:
            cfg = replace(load_settings(Path(tmp)), udp_host="127.0.0.1", udp_port=0)
            app = create_app(settings=cfg, engine=StubFaceEngine())
            with TestClient(app) as client:
                self.assertGreater(app.state.udp_port, 0)
                self.assertEqual(client.post("/api/auth/login", json={"pin": cfg.dashboard_pin}).status_code, 200)

                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as cam_sock:
                    cam_sock.bind(("127.0.0.1", 0))
                    cam_sock.settimeout(1.5)
                    srv_addr = ("127.0.0.1", app.state.udp_port)

                    # Paket HMAC salah harus diabaikan
                    bad = bytearray(pack_udp_ctrl(CTRL_KIND_STATUS, 1, {"locked": False}, cfg.cam_token))
                    bad[-1] ^= 0xFF
                    cam_sock.sendto(bytes(bad), srv_addr)
                    time.sleep(0.05)
                    self.assertFalse(client.get("/api/status").json()["esp32dOnline"])

                    # Status dengan pinHash8 berbeda harus menandai online & memicu sync PIN balik
                    st_pkt = pack_udp_ctrl(
                        CTRL_KIND_STATUS,
                        2,
                        {
                            "locked": True,
                            "unlockRemainingSec": 0,
                            "alarm": False,
                            "lockoutSec": 0,
                            "expression": "IDLE",
                            "flash": False,
                            "offlinePinReady": True,
                            "pinHash8": "00000000",
                        },
                        cfg.cam_token,
                    )
                    cam_sock.sendto(st_pkt, srv_addr)

                    pin_msg = None
                    deadline = time.monotonic() + 1.5
                    while time.monotonic() < deadline:
                        try:
                            pkt, _ = cam_sock.recvfrom(2048)
                        except socket.timeout:
                            break
                        parsed = unpack_udp_ctrl(pkt, cfg.cam_token)
                        if parsed and parsed[0] == CTRL_KIND_PIN:
                            pin_msg = parsed[2]
                            break

                    self.assertIsNotNone(pin_msg)
                    self.assertEqual(pin_msg["salt"], app.state.db.get_kv("door_pin_salt"))
                    self.assertEqual(pin_msg["hash"], app.state.db.get_kv("door_pin_hash"))

                    st = client.get("/api/status").json()
                    self.assertTrue(st["esp32dOnline"])
                    self.assertTrue(st["mqttConnected"])

                    # Event duplikat dengan seq sama hanya boleh dicatat 1 kali
                    ev_pkt = pack_udp_ctrl(CTRL_KIND_EVENT, 77, {"event": "bell"}, cfg.cam_token)
                    cam_sock.sendto(ev_pkt, srv_addr)
                    cam_sock.sendto(ev_pkt, srv_addr)
                    time.sleep(0.1)
                    bells = [e for e in client.get("/api/events").json()["events"] if e["status"] == "Bell"]
                    self.assertEqual(len(bells), 1)

                    # Perintah unlock & flash dari API harus dikirim lewat UDP ke CAM
                    self.assertEqual(client.post("/api/door/unlock").status_code, 200)
                    self.assertEqual(client.post("/api/door/flash", json={"enabled": True}).status_code, 200)
                    got_actions: set[str] = set()
                    deadline = time.monotonic() + 1.5
                    while time.monotonic() < deadline and len(got_actions) < 2:
                        try:
                            pkt, _ = cam_sock.recvfrom(2048)
                        except socket.timeout:
                            break
                        parsed = unpack_udp_ctrl(pkt, cfg.cam_token)
                        if parsed and parsed[0] == CTRL_KIND_CMD:
                            got_actions.add(str(parsed[2].get("action", "")))
                    self.assertIn("unlock", got_actions)
                    self.assertIn("flash", got_actions)

    def test_parse_wake_ip(self) -> None:
        self.assertEqual(_parse_wake_ip("192.168.100.20"), "192.168.100.20")
        self.assertEqual(_parse_wake_ip(" 10.8.0.2 "), "10.8.0.2")
        self.assertEqual(_parse_wake_ip("bad;rm -rf /"), "")
        self.assertEqual(_parse_wake_ip(""), "")

    def test_intruder_hold_tracker_grace_unlocked_and_cooldown(self) -> None:
        tracker = IntruderHoldTracker(hold_sec=1.8, grace_sec=0.5, cooldown_sec=30.0)
        self.assertFalse(tracker.update(True, True, 10.0))
        self.assertFalse(tracker.update(True, True, 10.5))
        self.assertFalse(tracker.update(True, True, 11.0))
        # Jeda <= 0.5 detik tidak mereset timer
        self.assertFalse(tracker.update(False, True, 11.4))
        self.assertFalse(tracker.update(True, True, 11.5))
        # Tepat >= 1.8 detik memicu notif sekali
        self.assertTrue(tracker.update(True, True, 11.85))
        # Dalam cooldown 30 detik tidak memicu ulang
        self.assertFalse(tracker.update(True, True, 20.0))
        # Setelah cooldown selesai, pintu terbuka (door_locked=False) harus mengabaikan & mereset timer
        self.assertFalse(tracker.update(True, True, 45.0))
        self.assertFalse(tracker.update(True, True, 45.5))
        self.assertFalse(tracker.update(True, True, 46.0))
        self.assertFalse(tracker.update(True, True, 46.5))
        self.assertFalse(tracker.update(True, False, 46.9))
        # Setelah pintu terkunci lagi, timer mulai dari 0 lagi
        self.assertFalse(tracker.update(True, True, 47.0))
        self.assertFalse(tracker.update(True, True, 47.5))
        self.assertFalse(tracker.update(True, True, 48.0))
        self.assertFalse(tracker.update(True, True, 48.5))
        self.assertTrue(tracker.update(True, True, 48.85))

    def test_device_status_tracker_debounce_and_single_radio_combined(self) -> None:
        tracker = DeviceStatusTracker(offline_hold_sec=20.0)
        # Belum pernah online -> jangan lapor offline
        self.assertEqual(tracker.update(False, False, 0.0), [])
        # Pertama kali online -> tidak spam notif
        self.assertEqual(tracker.update(True, True, 5.0), [])
        # Putus singkat < 20 detik -> tidak lapor offline
        self.assertEqual(tracker.update(False, False, 10.0), [])
        self.assertEqual(tracker.update(False, False, 25.0), [])
        self.assertEqual(tracker.update(True, True, 28.0), [])

        # Putus >= 20 detik dalam mode Single-Radio -> gabung 1 pesan offline & 1 pesan online
        self.assertEqual(tracker.update(False, False, 30.0), [])
        self.assertEqual(tracker.update(False, False, 45.0), [])
        off = tracker.update(False, False, 50.0)
        self.assertEqual(len(off), 1)
        self.assertEqual(off[0][0], "ESP32-CAM & ESP32-D Offline")
        on = tracker.update(True, True, 55.0)
        self.assertEqual(len(on), 1)
        self.assertEqual(on[0][0], "ESP32-CAM & ESP32-D Online")

        # Hanya ESP32-D yang putus saat CAM tetap online -> lapor terpisah setelah 20 detik
        self.assertEqual(tracker.update(True, False, 60.0), [])
        d_off = tracker.update(True, False, 80.0)
        self.assertEqual(len(d_off), 1)
        self.assertEqual(d_off[0][0], "ESP32-D Offline")
        d_on = tracker.update(True, True, 85.0)
        self.assertEqual(len(d_on), 1)
        self.assertEqual(d_on[0][0], "ESP32-D Online")

    def test_telegram_unlock_no_duplicate_notify(self) -> None:
        notifies: list[str] = []
        replies: list[str] = []

        def fake_req(method: str, body: bytes, ctype: str, timeout: float) -> dict:
            if method == "sendMessage":
                replies.append(body.decode("utf-8", errors="replace"))
            return {"ok": True, "result": {}}

        with TemporaryDirectory() as tmp:
            cfg = replace(
                load_settings(Path(tmp)),
                udp_port=0,
                telegram_enabled=False,
                telegram_bot_token="12345:TEST_TOKEN",
                telegram_chat_ids=("111222",),
            )
            app = create_app(settings=cfg, engine=StubFaceEngine())
            app.state.telegram.notify = lambda text, photo_jpeg=None, buttons=None: notifies.append(text)
            app.state.telegram._request_fn = fake_req
            with TestClient(app) as client:
                self.assertEqual(client.post("/api/auth/login", json={"pin": cfg.dashboard_pin}).status_code, 200)

                # Unlock dari Web Dashboard harus kirim notif ke Telegram
                self.assertEqual(client.post("/api/door/unlock").status_code, 200)
                self.assertEqual(len(notifies), 1)

                # Unlock dari Telegram sendiri hanya mengembalikan balasan langsung, tidak kirim notif ganda
                self.assertTrue(
                    app.state.telegram.handle_update({"message": {"chat": {"id": 111222}, "text": "/unlock"}})
                )
                self.assertEqual(len(replies), 1)
                self.assertIn("BUKA PINTU", replies[0])
                self.assertEqual(len(notifies), 1)

                events = client.get("/api/events").json()["events"]
                remote_unlocks = [e for e in events if e["status"] == "RemoteUnlock"]
                self.assertEqual(len(remote_unlocks), 2)



if __name__ == "__main__":
    unittest.main()
