from __future__ import annotations

import sqlite3
import threading
import uuid
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path
from typing import Iterator

import numpy as np


def _utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


class Database:
    """Thread-safe SQLite storage for enrolled faces and detection events."""

    def __init__(self, db_path: Path, faces_dir: Path, snapshots_dir: Path) -> None:
        self.db_path = db_path
        self.faces_dir = faces_dir
        self.snapshots_dir = snapshots_dir
        self._lock = threading.Lock()
        self.faces_dir.mkdir(parents=True, exist_ok=True)
        self.snapshots_dir.mkdir(parents=True, exist_ok=True)
        self._init_schema()

    @contextmanager
    def _connect(self) -> Iterator[sqlite3.Connection]:
        conn = sqlite3.connect(self.db_path, check_same_thread=False)
        conn.row_factory = sqlite3.Row
        try:
            conn.execute("PRAGMA journal_mode=WAL;")
            conn.execute("PRAGMA synchronous=NORMAL;")
            yield conn
            conn.commit()
        except Exception:
            conn.rollback()
            raise
        finally:
            conn.close()

    def _init_schema(self) -> None:
        with self._lock, self._connect() as conn:
            conn.executescript(
                """
                CREATE TABLE IF NOT EXISTS faces (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    name TEXT NOT NULL,
                    embedding BLOB NOT NULL,
                    photo_path TEXT NOT NULL,
                    created_at TEXT NOT NULL
                );
                CREATE TABLE IF NOT EXISTS events (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    label TEXT NOT NULL,
                    status TEXT NOT NULL,
                    score REAL NOT NULL,
                    snapshot_path TEXT NOT NULL,
                    created_at TEXT NOT NULL
                );
                CREATE INDEX IF NOT EXISTS idx_events_created_at ON events(created_at DESC);
                CREATE TABLE IF NOT EXISTS kv_store (
                    key TEXT PRIMARY KEY,
                    value TEXT NOT NULL
                );
                """
            )

    def get_kv(self, key: str) -> str | None:
        with self._lock, self._connect() as conn:
            row = conn.execute("SELECT value FROM kv_store WHERE key = ?", (key,)).fetchone()
        return str(row["value"]) if row else None

    def set_kv(self, key: str, value: str) -> None:
        with self._lock, self._connect() as conn:
            conn.execute(
                "INSERT INTO kv_store (key, value) VALUES (?, ?) "
                "ON CONFLICT(key) DO UPDATE SET value = excluded.value",
                (key, value),
            )

    def add_face(self, name: str, embedding: np.ndarray, photo_jpeg: bytes) -> dict:
        clean_name = name.strip()
        if not clean_name:
            raise ValueError("Nama wajah tidak boleh kosong")

        vec = np.asarray(embedding, dtype=np.float32).reshape(-1)
        filename = f"{uuid.uuid4().hex[:12]}.jpg"
        (self.faces_dir / filename).write_bytes(photo_jpeg)
        created_at = _utc_now()

        with self._lock, self._connect() as conn:
            cur = conn.execute(
                "INSERT INTO faces (name, embedding, photo_path, created_at) VALUES (?, ?, ?, ?)",
                (clean_name, vec.tobytes(), filename, created_at),
            )
            face_id = int(cur.lastrowid)

        return {
            "id": face_id,
            "name": clean_name,
            "photoUrl": f"/api/faces/{filename}",
            "createdAt": created_at,
        }

    def list_faces(self) -> list[dict]:
        with self._lock, self._connect() as conn:
            rows = conn.execute(
                "SELECT id, name, photo_path, created_at FROM faces ORDER BY id DESC"
            ).fetchall()
        return [
            {
                "id": row["id"],
                "name": row["name"],
                "photoUrl": f"/api/faces/{row['photo_path']}",
                "createdAt": row["created_at"],
            }
            for row in rows
        ]

    def load_embeddings(self) -> list[tuple[int, str, np.ndarray]]:
        with self._lock, self._connect() as conn:
            rows = conn.execute("SELECT id, name, embedding FROM faces").fetchall()
        result: list[tuple[int, str, np.ndarray]] = []
        for row in rows:
            vec = np.frombuffer(row["embedding"], dtype=np.float32).reshape(1, -1).copy()
            result.append((int(row["id"]), str(row["name"]), vec))
        return result

    def delete_face(self, face_id: int) -> bool:
        with self._lock, self._connect() as conn:
            row = conn.execute("SELECT photo_path FROM faces WHERE id = ?", (face_id,)).fetchone()
            if not row:
                return False
            conn.execute("DELETE FROM faces WHERE id = ?", (face_id,))
        photo = self.faces_dir / str(row["photo_path"])
        if photo.is_file():
            photo.unlink(missing_ok=True)
        return True

    def record_event(
        self,
        label: str,
        status: str,
        score: float,
        frame_jpeg: bytes | None,
        max_snapshots: int = 500,
    ) -> dict:
        filename = ""
        if frame_jpeg:
            ts_slug = datetime.now(timezone.utc).strftime("%Y%m%d_%H%M%S")
            filename = f"{ts_slug}_{uuid.uuid4().hex[:6]}.jpg"
            (self.snapshots_dir / filename).write_bytes(frame_jpeg)
        created_at = _utc_now()

        with self._lock, self._connect() as conn:
            cur = conn.execute(
                "INSERT INTO events (label, status, score, snapshot_path, created_at) VALUES (?, ?, ?, ?, ?)",
                (label, status, float(score), filename, created_at),
            )
            event_id = int(cur.lastrowid)
            if max_snapshots > 0:
                old_rows = conn.execute(
                    "SELECT id, snapshot_path FROM events ORDER BY id DESC LIMIT -1 OFFSET ?",
                    (max_snapshots,),
                ).fetchall()
                if old_rows:
                    conn.executemany("DELETE FROM events WHERE id = ?", [(r["id"],) for r in old_rows])
                    for r in old_rows:
                        snap_name = str(r["snapshot_path"])
                        if snap_name:
                            snap = self.snapshots_dir / snap_name
                            snap.unlink(missing_ok=True)

        return {
            "id": event_id,
            "label": label,
            "status": status,
            "score": round(float(score), 3),
            "snapshotUrl": f"/api/snapshots/{filename}" if filename else "",
            "createdAt": created_at,
        }

    def list_events(self, limit: int = 50, status: str | None = None) -> list[dict]:
        safe_limit = max(1, min(limit, 200))
        valid_statuses = {
            "Known",
            "Intruder",
            "Bell",
            "PinOk",
            "PinLockout",
            "RemoteUnlock",
            "DeviceStatus",
        }
        with self._lock, self._connect() as conn:
            if status in valid_statuses:
                rows = conn.execute(
                    "SELECT id, label, status, score, snapshot_path, created_at "
                    "FROM events WHERE status = ? ORDER BY id DESC LIMIT ?",
                    (status, safe_limit),
                ).fetchall()
            else:
                rows = conn.execute(
                    "SELECT id, label, status, score, snapshot_path, created_at "
                    "FROM events ORDER BY id DESC LIMIT ?",
                    (safe_limit,),
                ).fetchall()
        return [
            {
                "id": row["id"],
                "label": row["label"],
                "status": row["status"],
                "score": round(float(row["score"]), 3),
                "snapshotUrl": f"/api/snapshots/{row['snapshot_path']}" if row["snapshot_path"] else "",
                "createdAt": row["created_at"],
            }
            for row in rows
        ]
