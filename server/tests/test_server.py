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

from app import UDP_HDR_STRUCT, UdpFrameAssembler, create_app
from config import load_settings
from db import Database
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



if __name__ == "__main__":
    unittest.main()
