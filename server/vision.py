from __future__ import annotations

import threading
import time
import urllib.request
from dataclasses import dataclass
from pathlib import Path

import cv2
import numpy as np

YUNET_FILENAME = "face_detection_yunet_2023mar.onnx"
YUNET_URL = (
    "https://github.com/opencv/opencv_zoo/raw/main/models/"
    "face_detection_yunet/face_detection_yunet_2023mar.onnx"
)
SFACE_FILENAME = "face_recognition_sface_2021dec.onnx"
SFACE_URL = (
    "https://github.com/opencv/opencv_zoo/raw/main/models/"
    "face_recognition_sface/face_recognition_sface_2021dec.onnx"
)


def _download_if_missing(dest: Path, url: str) -> Path:
    if dest.is_file() and dest.stat().st_size > 1024:
        return dest
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(".tmp")
    urllib.request.urlretrieve(url, tmp)
    tmp.replace(dest)
    return dest


def ensure_models(models_dir: Path) -> tuple[Path, Path]:
    fd = _download_if_missing(models_dir / YUNET_FILENAME, YUNET_URL)
    fr = _download_if_missing(models_dir / SFACE_FILENAME, SFACE_URL)
    return fd, fr


@dataclass
class DetectionResult:
    label: str
    status: str  # "Known" | "Intruder"
    score: float
    box: tuple[int, int, int, int]


class FaceEngine:
    """CPU-only YuNet + SFace pipeline optimized for QVGA/CIF frames."""

    def __init__(
        self,
        models_dir: Path,
        score_threshold: float = 0.85,
        match_threshold: float = 0.363,
    ) -> None:
        self.models_dir = models_dir
        self.score_threshold = score_threshold
        self.match_threshold = match_threshold
        self._lock = threading.Lock()
        self._detector: cv2.FaceDetectorYN | None = None
        self._recognizer: cv2.FaceRecognizerSF | None = None
        self._last_sface_ts = 0.0
        self._last_enrolled_sig: tuple[tuple[int, str], ...] = ()
        self._cached_tracks: list[tuple[float, float, str, str, float]] = []

    def load(self) -> None:
        with self._lock:
            if self._detector is not None and self._recognizer is not None:
                return
            # Batasi thread OpenCV ke core fisik agar tidak rebutan barrier & menghemat CPU host.
            cv2.setNumThreads(4)
            fd_path, fr_path = ensure_models(self.models_dir)
            self._detector = cv2.FaceDetectorYN.create(
                str(fd_path),
                "",
                (320, 240),
                self.score_threshold,
                0.3,
                5000,
                cv2.dnn.DNN_BACKEND_OPENCV,
                cv2.dnn.DNN_TARGET_CPU,
            )
            self._recognizer = cv2.FaceRecognizerSF.create(
                str(fr_path),
                "",
                cv2.dnn.DNN_BACKEND_OPENCV,
                cv2.dnn.DNN_TARGET_CPU,
            )

    def _match_face(
        self,
        feat: np.ndarray,
        enrolled: list[tuple[int, str, np.ndarray]],
    ) -> tuple[str, str, float]:
        assert self._recognizer is not None
        best_name = "Orang Asing"
        best_score = 0.0
        for _, name, ref_feat in enrolled:
            score = float(
                self._recognizer.match(
                    feat,
                    ref_feat,
                    cv2.FaceRecognizerSF_FR_COSINE,
                )
            )
            if score > best_score:
                best_score = score
                best_name = name
        if best_score >= self.match_threshold and enrolled:
            return best_name, "Known", best_score
        return "Orang Asing", "Intruder", best_score

    def _pick_cached_track(self, cx: float, cy: float) -> tuple[str, str, float] | None:
        best: tuple[str, str, float] | None = None
        best_dist2 = 45.0 * 45.0
        for tx, ty, label, status, score in self._cached_tracks:
            dist2 = (cx - tx) ** 2 + (cy - ty) ** 2
            if dist2 <= best_dist2:
                best_dist2 = dist2
                best = (label, status, score)
        return best

    def process_frame(
        self,
        jpeg_bytes: bytes,
        enrolled: list[tuple[int, str, np.ndarray]],
    ) -> tuple[bytes, list[DetectionResult], float]:
        self.load()
        t0 = time.perf_counter()

        arr = np.frombuffer(jpeg_bytes, dtype=np.uint8)
        frame = cv2.imdecode(arr, cv2.IMREAD_COLOR)
        if frame is None:
            raise ValueError("Frame JPEG tidak valid")

        h, w = frame.shape[:2]
        detections: list[DetectionResult] = []
        enrolled_sig = tuple((fid, name) for fid, name, _ in enrolled)

        with self._lock:
            assert self._detector is not None and self._recognizer is not None
            self._detector.setInputSize((w, h))
            _, faces = self._detector.detect(frame)

            if faces is None or len(faces) == 0:
                self._cached_tracks = []
                return jpeg_bytes, detections, (time.perf_counter() - t0) * 1000.0

            need_sface = (
                enrolled_sig != self._last_enrolled_sig
                or (t0 - self._last_sface_ts) >= 0.30
                or len(faces) != len(self._cached_tracks)
            )
            new_tracks: list[tuple[float, float, str, str, float]] = []
            ran_sface = False

            for face in faces:
                x, y, bw, bh = [int(v) for v in face[:4]]
                cx = x + bw * 0.5
                cy = y + bh * 0.5
                cached = None if need_sface else self._pick_cached_track(cx, cy)
                if cached is None:
                    aligned = self._recognizer.alignCrop(frame, face)
                    feat = self._recognizer.feature(aligned).copy()
                    label, status, score = self._match_face(feat, enrolled)
                    ran_sface = True
                else:
                    label, status, score = cached
                new_tracks.append((cx, cy, label, status, score))

                x1 = max(0, x)
                y1 = max(0, y)
                x2 = min(w - 1, x + bw)
                y2 = min(h - 1, y + bh)
                detections.append(
                    DetectionResult(
                        label=label,
                        status=status,
                        score=score,
                        box=(x1, y1, x2 - x1, y2 - y1),
                    )
                )

                color = (94, 197, 34) if status == "Known" else (68, 68, 239)
                cv2.rectangle(frame, (x1, y1), (x2, y2), color, 2)
                tag = f"{label} ({score:.2f})" if status == "Known" else f"Intruder ({score:.2f})"
                (tw, th), _ = cv2.getTextSize(tag, cv2.FONT_HERSHEY_SIMPLEX, 0.45, 1)
                label_y = max(th + 6, y1)
                cv2.rectangle(frame, (x1, label_y - th - 6), (x1 + tw + 8, label_y), color, -1)
                cv2.putText(
                    frame,
                    tag,
                    (x1 + 4, label_y - 4),
                    cv2.FONT_HERSHEY_SIMPLEX,
                    0.45,
                    (255, 255, 255),
                    1,
                    cv2.LINE_AA,
                )

            self._cached_tracks = new_tracks
            if ran_sface:
                self._last_sface_ts = t0
                self._last_enrolled_sig = enrolled_sig

        ok, out = cv2.imencode(".jpg", frame, [cv2.IMWRITE_JPEG_QUALITY, 72])
        if not ok:
            raise RuntimeError("Gagal encode frame hasil anotasi")
        infer_ms = (time.perf_counter() - t0) * 1000.0
        return out.tobytes(), detections, infer_ms

    def extract_embedding(self, image_bytes: bytes) -> tuple[np.ndarray, bytes]:
        self.load()
        arr = np.frombuffer(image_bytes, dtype=np.uint8)
        img = cv2.imdecode(arr, cv2.IMREAD_COLOR)
        if img is None:
            raise ValueError("Gambar tidak dapat dibaca")

        # Resize foto upload beresolusi besar agar deteksi cepat & hemat RAM di host 4 GB
        h, w = img.shape[:2]
        max_dim = max(w, h)
        if max_dim > 640:
            scale = 640.0 / max_dim
            img = cv2.resize(img, (int(w * scale), int(h * scale)))
            h, w = img.shape[:2]

        with self._lock:
            assert self._detector is not None and self._recognizer is not None
            self._detector.setInputSize((w, h))
            _, faces = self._detector.detect(img)
            if faces is None or len(faces) == 0:
                raise ValueError("Tidak ada wajah terdeteksi pada gambar")

            # Pilih wajah terbesar agar fokus pada subjek utama
            best_face = max(faces, key=lambda f: float(f[2] * f[3]))
            aligned = self._recognizer.alignCrop(img, best_face)
            feat = self._recognizer.feature(aligned).copy()

        ok, thumb = cv2.imencode(".jpg", aligned, [cv2.IMWRITE_JPEG_QUALITY, 90])
        if not ok:
            raise RuntimeError("Gagal encode thumbnail wajah")
        return feat, thumb.tobytes()
