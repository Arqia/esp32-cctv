from __future__ import annotations

import os
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

import cv2
import numpy as np
from fastapi.testclient import TestClient

SERVER_DIR = Path(__file__).resolve().parents[1]
if str(SERVER_DIR) not in sys.path:
    sys.path.insert(0, str(SERVER_DIR))

from app import create_app
from config import load_settings
from db import Database
from vision import DetectionResult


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
            cfg = load_settings(Path(tmp))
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
        real_cfg = load_settings(Path(os.getenv("IOT_CCTV_DIR") or SERVER_DIR))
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


if __name__ == "__main__":
    unittest.main()
