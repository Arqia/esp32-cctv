from __future__ import annotations

import os
import re
import signal
import subprocess
import sys
import threading
import time
import urllib.request
import json

from pathlib import Path
from config import load_settings

TUNNEL_RE = re.compile(r"https://[a-z0-9-]+\.trycloudflare\.com", re.IGNORECASE)


def _post_tunnel_url(port: int, url: str) -> None:
    body = json.dumps({"url": url}).encode("utf-8")
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}/internal/tunnel-url",
        data=body,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    for _ in range(15):
        try:
            with urllib.request.urlopen(req, timeout=2) as resp:
                if resp.status == 200:
                    print(f"[TUNNEL] Sinkronisasi URL aktif -> {url}", flush=True)
                    return
        except Exception:
            time.sleep(0.5)


def _pump_cloudflared(proc: subprocess.Popen[str], port: int) -> None:
    assert proc.stdout is not None
    published = False
    for line in proc.stdout:
        sys.stdout.write(line)
        sys.stdout.flush()
        if not published:
            m = TUNNEL_RE.search(line)
            if m:
                published = True
                threading.Thread(
                    target=_post_tunnel_url, args=(port, m.group(0)), daemon=True
                ).start()


def main() -> int:
    cfg = load_settings()
    uvicorn_cmd = [
        sys.executable,
        "-m",
        "uvicorn",
        "app:app",
        "--host",
        cfg.host,
        "--port",
        str(cfg.port),
    ]
    cf_cmd = [
        os.getenv("CLOUDFLARED_BIN", "cloudflared"),
        "tunnel",
        "--no-autoupdate",
        "--protocol",
        "http2",
        "--url",
        f"http://{cfg.host}:{cfg.port}",
    ]

    api_proc = subprocess.Popen(uvicorn_cmd, cwd=str(Path(__file__).resolve().parent))
    cf_proc: subprocess.Popen[str] | None = None
    if cfg.enable_tunnel or "--with-tunnel" in sys.argv[1:]:
        try:
            cf_proc = subprocess.Popen(
                cf_cmd,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
            )
            threading.Thread(target=_pump_cloudflared, args=(cf_proc, cfg.port), daemon=True).start()
        except FileNotFoundError:
            print("[WARN] cloudflared tidak ditemukan; menjalankan server lokal tanpa tunnel.", flush=True)
    else:
        print(f"[INFO] Server berjalan tanpa Cloudflare tunnel ({cfg.host}:{cfg.port}, UDP {cfg.udp_host}:{cfg.udp_port}).", flush=True)

    def _stop(*_args) -> None:
        if cf_proc and cf_proc.poll() is None:
            cf_proc.terminate()
        if api_proc.poll() is None:
            api_proc.terminate()

    signal.signal(signal.SIGTERM, _stop)
    signal.signal(signal.SIGINT, _stop)
    code = api_proc.wait()
    _stop()
    return code


if __name__ == "__main__":
    raise SystemExit(main())
