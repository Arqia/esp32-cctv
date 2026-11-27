from __future__ import annotations

import json
import os
import secrets
from dataclasses import dataclass
from pathlib import Path


def _read_json_config(path: Path) -> dict:
    if not path.is_file():
        return {}
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception:
        return {}


def _load_or_create_secret(path: Path) -> str:
    if path.is_file():
        val = path.read_text(encoding="utf-8").strip()
        if val:
            return val
    path.parent.mkdir(parents=True, exist_ok=True)
    val = secrets.token_hex(32)
    path.write_text(val, encoding="utf-8")
    try:
        os.chmod(path, 0o600)
    except OSError:
        pass
    return val


def _parse_chat_ids(raw_val: object) -> tuple[str, ...]:
    if isinstance(raw_val, list):
        return tuple(str(x).strip() for x in raw_val if str(x).strip())
    if isinstance(raw_val, str):
        return tuple(part.strip() for part in raw_val.split(",") if part.strip())
    return ()


@dataclass(frozen=True)
class Settings:
    base_dir: Path
    data_dir: Path
    models_dir: Path
    faces_dir: Path
    snapshots_dir: Path
    secrets_dir: Path
    public_dir: Path
    db_path: Path
    host: str
    port: int
    udp_host: str
    udp_port: int
    wg_port: int
    wg_endpoint: str
    cam_lan_ip: str
    enable_tunnel: bool
    dashboard_pin: str
    door_pin: str
    cam_token: str
    session_secret: str
    mqtt_host: str
    mqtt_port: int
    mqtt_user: str
    mqtt_pass: str
    mqtt_tls: bool
    mqtt_prefix: str
    cooldown_sec: float
    max_snapshots: int
    face_score_threshold: float
    face_match_threshold: float
    face_unlock_hold_sec: float
    face_unlock_grace_sec: float
    door_unlock_duration_sec: int
    face_retrigger_cooldown_sec: float
    telegram_enabled: bool
    telegram_bot_token: str
    telegram_chat_ids: tuple[str, ...]
    intruder_notify_cooldown_sec: float
    intruder_hold_sec: float
    device_offline_hold_sec: float


def load_settings(base_dir: Path | None = None) -> Settings:
    root = Path(base_dir or os.getenv("IOT_CCTV_DIR") or Path(__file__).resolve().parent)
    secrets_dir = root / "secrets"
    config_file = Path(os.getenv("IOT_CCTV_CONFIG") or (secrets_dir / "config.json"))
    raw = _read_json_config(config_file)

    def get(key: str, default: str = "") -> str:
        env_key = f"IOT_CCTV_{key.upper()}"
        if env_key in os.environ:
            return os.environ[env_key]
        val = raw.get(key)
        return str(val) if val is not None else default

    data_dir = root / "data"
    models_dir = root / "models"
    faces_dir = data_dir / "faces"
    snapshots_dir = data_dir / "snapshots"
    public_dir = root / "public"
    for d in (data_dir, models_dir, faces_dir, snapshots_dir, secrets_dir):
        d.mkdir(parents=True, exist_ok=True)

    session_secret = get("session_secret") or _load_or_create_secret(secrets_dir / "session.key")
    chat_ids_env = os.environ.get("IOT_CCTV_TELEGRAM_CHAT_IDS")
    chat_ids = _parse_chat_ids(chat_ids_env if chat_ids_env is not None else raw.get("telegram_chat_ids", []))

    return Settings(
        base_dir=root,
        data_dir=data_dir,
        models_dir=models_dir,
        faces_dir=faces_dir,
        snapshots_dir=snapshots_dir,
        secrets_dir=secrets_dir,
        public_dir=public_dir,
        db_path=data_dir / "cctv.db",
        host=get("host", "127.0.0.1"),
        port=int(get("port", "3300")),
        udp_host=get("udp_host", "127.0.0.1"),
        udp_port=int(get("udp_port", "3301")),
        wg_port=int(get("wg_port", "51820")),
        wg_endpoint=get("wg_endpoint", ""),
        cam_lan_ip=get("cam_lan_ip", ""),
        enable_tunnel=get("enable_tunnel", "false").lower() in ("1", "true", "yes"),
        dashboard_pin=get("dashboard_pin", "123456"),
        door_pin=get("door_pin", "654321"),
        cam_token=get("cam_token", "dev-cam-token"),
        session_secret=session_secret,
        mqtt_host=get("mqtt_host", ""),
        mqtt_port=int(get("mqtt_port", "8883")),
        mqtt_user=get("mqtt_user", ""),
        mqtt_pass=get("mqtt_pass", ""),
        mqtt_tls=get("mqtt_tls", "true").lower() in ("1", "true", "yes"),
        mqtt_prefix=get("mqtt_prefix", "cctv"),
        cooldown_sec=float(get("cooldown_sec", "10.0")),
        max_snapshots=int(get("max_snapshots", "500")),
        face_score_threshold=float(get("face_score_threshold", "0.68")),
        face_match_threshold=float(get("face_match_threshold", "0.363")),
        face_unlock_hold_sec=float(get("face_unlock_hold_sec", "3.0")),
        face_unlock_grace_sec=float(get("face_unlock_grace_sec", "0.5")),
        door_unlock_duration_sec=int(get("door_unlock_duration_sec", "5")),
        face_retrigger_cooldown_sec=float(get("face_retrigger_cooldown_sec", "10.0")),
        telegram_enabled=get("telegram_enabled", "false").lower() in ("1", "true", "yes"),
        telegram_bot_token=get("telegram_bot_token", ""),
        telegram_chat_ids=chat_ids,
        intruder_notify_cooldown_sec=float(get("intruder_notify_cooldown_sec", "30.0")),
        intruder_hold_sec=float(get("intruder_hold_sec", "1.8")),
        device_offline_hold_sec=float(get("device_offline_hold_sec", "20.0")),
    )
