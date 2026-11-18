from __future__ import annotations

import asyncio
import hashlib
import hmac
import time
from collections import defaultdict
from contextlib import asynccontextmanager
from pathlib import Path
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
from vision import DetectionResult, FaceEngine

SESSION_COOKIE = "iot_cctv_session"
SESSION_TTL_SEC = 86400


class LoginBody(BaseModel):
    pin: str


class ControlBody(BaseModel):
    mode: str | None = None
    pan: int | None = None
    tilt: int | None = None
    flash: bool | None = None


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


def create_app(settings: Settings | None = None, engine: FaceEngine | None = None) -> FastAPI:
    cfg = settings or load_settings()
    db = Database(cfg.db_path, cfg.faces_dir, cfg.snapshots_dir)
    face_engine = engine or FaceEngine(
        cfg.models_dir,
        score_threshold=cfg.face_score_threshold,
        match_threshold=cfg.face_match_threshold,
    )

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
            "mode": "AUTO",
            "pan": 90,
            "tilt": 90,
            "flash": False,
            "lastSeen": 0.0,
        },
        "tunnel_url": "",
        "cooldowns": {},
        "login_failures": defaultdict(list),
        "enrolled": db.load_embeddings(),
        "last_ui_push_ts": 0.0,
    }

    frame_cond = asyncio.Condition()
    ui_clients: set[WebSocket] = set()
    main_loop: asyncio.AbstractEventLoop | None = None

    async def broadcast_status() -> None:
        if not ui_clients:
            return
        payload = build_status_snapshot()
        dead: list[WebSocket] = []
        for ws in list(ui_clients):
            try:
                await ws.send_json(payload)
            except Exception:
                dead.append(ws)
        for ws in dead:
            ui_clients.discard(ws)

    def on_mqtt_status(msg: dict) -> None:
        d = state["esp32d"]
        d["online"] = True
        d["lastSeen"] = time.time()
        if msg.get("mode") in ("AUTO", "MANUAL"):
            d["mode"] = msg["mode"]
        if isinstance(msg.get("pan"), (int, float)):
            d["pan"] = int(msg["pan"])
        if isinstance(msg.get("tilt"), (int, float)):
            d["tilt"] = int(msg["tilt"])
        if isinstance(msg.get("flash"), bool):
            d["flash"] = msg["flash"]
        if main_loop is not None and main_loop.is_running():
            asyncio.run_coroutine_threadsafe(broadcast_status(), main_loop)

    mqtt_bridge = MqttBridge(
        host=cfg.mqtt_host,
        port=cfg.mqtt_port,
        username=cfg.mqtt_user,
        password=cfg.mqtt_pass,
        use_tls=cfg.mqtt_tls,
        prefix=cfg.mqtt_prefix,
        on_status=on_mqtt_status,
    )

    def build_status_snapshot() -> dict:
        now = time.time()
        cam_online = (now - float(state["last_frame_ts"])) < 4.0
        d = state["esp32d"]
        d_online = bool(d["online"]) and (now - float(d["lastSeen"])) < 10.0
        return {
            "camOnline": cam_online,
            "esp32dOnline": d_online,
            "mqttConnected": mqtt_bridge.connected,
            "fps": round(float(state["fps"]), 1),
            "inferMs": round(float(state["infer_ms"]), 1),
            "mode": d["mode"],
            "pan": d["pan"],
            "tilt": d["tilt"],
            "flash": d["flash"],
            "tunnelUrl": state["tunnel_url"],
            "detections": state["latest_detections"],
        }

    def require_auth(request: Request) -> None:
        if not _verify_session(cfg.session_secret, request.cookies.get(SESSION_COOKIE)):
            raise HTTPException(status_code=401, detail="PIN diperlukan")

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        nonlocal main_loop
        main_loop = asyncio.get_running_loop()
        mqtt_bridge.start()
        try:
            await asyncio.to_thread(face_engine.load)
        except Exception as exc:
            print(f"[WARN] Gagal memuat model ONNX saat startup: {exc}")
        yield
        mqtt_bridge.stop()

    app = FastAPI(title="IoT Smart CCTV", lifespan=lifespan)
    app.state.settings = cfg
    app.state.db = db
    app.state.engine = face_engine
    app.state.state = state
    app.state.mqtt = mqtt_bridge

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
        # Hanya izinkan panggilan langsung dari localhost (bukan melalui reverse proxy/tunnel)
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

    @app.post("/api/control", dependencies=[Depends(require_auth)])
    async def post_control(body: ControlBody) -> dict:
        cmd: dict[str, Any] = {}
        d = state["esp32d"]
        if body.mode in ("AUTO", "MANUAL"):
            cmd["mode"] = body.mode
            d["mode"] = body.mode
        if body.pan is not None:
            pan = max(20, min(160, body.pan))
            cmd["pan"] = pan
            d["pan"] = pan
            if "mode" not in cmd:
                cmd["mode"] = "MANUAL"
                d["mode"] = "MANUAL"
        if body.tilt is not None:
            tilt = max(35, min(135, body.tilt))
            cmd["tilt"] = tilt
            d["tilt"] = tilt
            if "mode" not in cmd:
                cmd["mode"] = "MANUAL"
                d["mode"] = "MANUAL"
        if body.flash is not None:
            cmd["flash"] = body.flash
            d["flash"] = body.flash
        if not cmd:
            raise HTTPException(status_code=400, detail="Perintah kontrol kosong")

        sent = mqtt_bridge.publish_cmd(cmd)
        await broadcast_status()
        return {"ok": True, "sent": sent, "cmd": cmd}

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
    def list_events(limit: int = Query(50, ge=1, le=200), status: str | None = None) -> dict:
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
            last_seq = -1
            while True:
                if await request.is_disconnected():
                    break
                async with frame_cond:
                    if state["frame_seq"] == last_seq:
                        try:
                            await asyncio.wait_for(frame_cond.wait(), timeout=2.5)
                        except asyncio.TimeoutError:
                            continue
                    last_seq = state["frame_seq"]
                    frame = state["latest_annotated_jpeg"]
                if frame:
                    yield (
                        b"--frame\r\n"
                        b"Content-Type: image/jpeg\r\n"
                        + f"Content-Length: {len(frame)}\r\n\r\n".encode("ascii")
                        + frame
                        + b"\r\n"
                    )

        return StreamingResponse(
            frame_generator(),
            media_type="multipart/x-mixed-replace; boundary=frame",
            headers={"Cache-Control": "no-store"},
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
        if not hmac.compare_digest(token, cfg.cam_token):
            await websocket.close(code=4403)
            return
        await websocket.accept()

        pending_frame: bytes | None = None
        rx_done = False
        wake = asyncio.Event()
        rx_count = 0
        proc_count = 0
        dropped = 0
        last_rx_mono = 0.0
        rx_gap_max = 0.0
        last_perf_mono = time.monotonic()

        async def _rx_loop() -> None:
            nonlocal pending_frame, rx_done, rx_count, dropped, last_rx_mono, rx_gap_max
            try:
                while True:
                    raw_jpeg = await websocket.receive_bytes()
                    if not raw_jpeg:
                        continue
                    now_rx = time.monotonic()
                    if last_rx_mono > 0:
                        rx_gap_max = max(rx_gap_max, (now_rx - last_rx_mono) * 1000.0)
                    last_rx_mono = now_rx
                    rx_count += 1
                    if pending_frame is not None:
                        dropped += 1
                    pending_frame = raw_jpeg
                    wake.set()
            except WebSocketDisconnect:
                pass
            finally:
                rx_done = True
                wake.set()

        rx_task = asyncio.create_task(_rx_loop())
        prev_det_sig: tuple[tuple[str, str], ...] = ()
        try:
            while True:
                if pending_frame is None:
                    if rx_done:
                        break
                    await wake.wait()
                    wake.clear()

                raw_jpeg = pending_frame
                pending_frame = None
                if raw_jpeg is None:
                    if rx_done:
                        break
                    continue

                try:
                    annotated, detections, infer_ms = await asyncio.to_thread(
                        face_engine.process_frame, raw_jpeg, state["enrolled"]
                    )
                except ValueError:
                    continue

                proc_count += 1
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

                _maybe_log_detections(detections, annotated, now, cfg, db, state["cooldowns"])

                async with frame_cond:
                    frame_cond.notify_all()

                det_sig = tuple((d.status, d.label) for d in detections)
                if (now - float(state["last_ui_push_ts"])) >= 0.25 or det_sig != prev_det_sig or state["frame_seq"] == 1:
                    prev_det_sig = det_sig
                    state["last_ui_push_ts"] = now
                    await broadcast_status()

                mono_now = time.monotonic()
                dt_perf = mono_now - last_perf_mono
                if dt_perf >= 10.0:
                    print(
                        f"[PERF] rx_fps={rx_count / dt_perf:.1f} proc_fps={proc_count / dt_perf:.1f} "
                        f"drop={dropped} infer_ms={infer_ms:.1f} rx_gap_max_ms={rx_gap_max:.0f}",
                        flush=True,
                    )
                    rx_count = 0
                    proc_count = 0
                    dropped = 0
                    rx_gap_max = 0.0
                    last_perf_mono = mono_now
        finally:
            if not rx_task.done():
                rx_task.cancel()
            await asyncio.gather(rx_task, return_exceptions=True)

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
    cooldowns: dict[str, float],
) -> None:
    for det in detections:
        key = f"{det.status}:{det.label}"
        last_ts = cooldowns.get(key, 0.0)
        if now - last_ts >= cfg.cooldown_sec:
            cooldowns[key] = now
            db.record_event(det.label, det.status, det.score, annotated_jpeg, cfg.max_snapshots)


app = create_app()
