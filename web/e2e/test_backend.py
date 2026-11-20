from __future__ import annotations

from dataclasses import replace
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import cv2
import numpy as np
import uvicorn

REPO_ROOT = Path(__file__).resolve().parents[2]
SERVER_DIR = REPO_ROOT / "server"
if str(SERVER_DIR) not in sys.path:
    sys.path.insert(0, str(SERVER_DIR))

from app import create_app
from config import load_settings
from vision import DetectionResult


def _make_jpeg(width: int = 320, height: int = 240, color: tuple[int, int, int] = (90, 140, 210)) -> bytes:
    img = np.zeros((height, width, 3), dtype=np.uint8)
    img[:] = (32, 36, 44)
    cv2.rectangle(img, (width // 4, height // 5), (width * 3 // 4, height * 4 // 5), color, -1)
    ok, buf = cv2.imencode(".jpg", img)
    assert ok
    return buf.tobytes()


class E2EStubFaceEngine:
    def load(self) -> None:
        return None

    def process_frame(self, jpeg_bytes: bytes, enrolled: list) -> tuple[bytes, list[DetectionResult], float]:
        return jpeg_bytes, [], 8.4

    def extract_embedding(self, image_bytes: bytes) -> tuple[np.ndarray, bytes]:
        arr = np.frombuffer(image_bytes, dtype=np.uint8)
        decoded = cv2.imdecode(arr, cv2.IMREAD_COLOR)
        if decoded is None:
            raise ValueError("Gambar tidak valid")
        return np.ones((1, 128), dtype=np.float32), _make_jpeg(112, 112, (110, 190, 140))


def main() -> None:
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 3399
    with TemporaryDirectory(prefix="iot-cctv-e2e-") as tmp:
        base = replace(
            load_settings(Path(tmp)),
            public_dir=SERVER_DIR / "public",
            dashboard_pin="123456",
            udp_port=0,
            mqtt_host="",
            enable_tunnel=False,
            telegram_bot_token="",
            telegram_chat_ids=(),
        )
        app = create_app(settings=base, engine=E2EStubFaceEngine())
        # Seed realistic events so log filtering and snapshot modal run against real DB + JPEG files.
        app.state.db.record_event("Tamu menekan bel", "Bell", 0.0, None, max_snapshots=100)
        app.state.db.record_event("Orang Asing", "Intruder", 0.184, _make_jpeg(), max_snapshots=100)
        uvicorn.run(app, host="127.0.0.1", port=port, log_level="warning")


if __name__ == "__main__":
    main()
