from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import json
import secrets
import threading
import time
import urllib.error
import urllib.request
from typing import Any, Callable


def _build_multipart(
    fields: dict[str, str],
    file_field: str,
    filename: str,
    content_type: str,
    file_bytes: bytes,
) -> tuple[bytes, str]:
    boundary = f"----IoTCctv{secrets.token_hex(12)}"
    parts: list[bytes] = []
    for key, val in fields.items():
        parts.append(
            f"--{boundary}\r\n"
            f'Content-Disposition: form-data; name="{key}"\r\n\r\n'
            f"{val}\r\n".encode("utf-8")
        )
    parts.append(
        f"--{boundary}\r\n"
        f'Content-Disposition: form-data; name="{file_field}"; filename="{filename}"\r\n'
        f"Content-Type: {content_type}\r\n\r\n".encode("utf-8")
        + file_bytes
        + b"\r\n"
    )
    parts.append(f"--{boundary}--\r\n".encode("utf-8"))
    return b"".join(parts), f"multipart/form-data; boundary={boundary}"


def _build_inline_markup(buttons: list[list[tuple[str, str]]] | None) -> dict[str, Any] | None:
    if not buttons:
        return None
    return {
        "inline_keyboard": [
            [{"text": label, "callback_data": cb} for label, cb in row]
            for row in buttons
            if row
        ]
    }


class TelegramBot:
    """Two-way Telegram Bot client via long-polling (no public webhook required)."""

    def __init__(
        self,
        token: str,
        chat_ids: tuple[str, ...],
        enabled: bool,
        on_action: Callable[[str, str, str], tuple[str, bytes | None]],
        request_fn: Callable[[str, bytes, str, float], dict[str, Any]] | None = None,
    ) -> None:
        self._token = token.strip()
        self.allowed_chat_ids = tuple(str(cid).strip() for cid in chat_ids if str(cid).strip())
        self._allowed_set = set(self.allowed_chat_ids)
        self._enabled = enabled
        self._on_action = on_action
        self._request_fn = request_fn or self._http_post
        self._pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix="telegram")
        self._stop_event = threading.Event()
        self._poll_thread: threading.Thread | None = None
        self._offset = 0

    @property
    def configured(self) -> bool:
        return bool(self._enabled and self._token and self.allowed_chat_ids)

    def _http_post(self, method: str, body: bytes, content_type: str, timeout: float) -> dict[str, Any]:
        url = f"https://api.telegram.org/bot{self._token}/{method}"
        req = urllib.request.Request(
            url,
            data=body,
            headers={"Content-Type": content_type},
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return json.loads(resp.read().decode("utf-8"))

    def _call_json(self, method: str, payload: dict[str, Any], timeout: float = 10.0) -> dict[str, Any]:
        body = json.dumps(payload).encode("utf-8")
        return self._request_fn(method, body, "application/json", timeout)

    def _send_to_chat(
        self,
        chat_id: str,
        text: str,
        photo_jpeg: bytes | None = None,
        buttons: list[list[tuple[str, str]]] | None = None,
    ) -> bool:
        markup = _build_inline_markup(buttons)
        try:
            if photo_jpeg:
                fields: dict[str, str] = {"chat_id": chat_id, "caption": text[:1024]}
                if markup:
                    fields["reply_markup"] = json.dumps(markup)
                body, ctype = _build_multipart(fields, "photo", "snapshot.jpg", "image/jpeg", photo_jpeg)
                res = self._request_fn("sendPhoto", body, ctype, 15.0)
            else:
                payload: dict[str, Any] = {"chat_id": chat_id, "text": text[:4096]}
                if markup:
                    payload["reply_markup"] = markup
                res = self._call_json("sendMessage", payload, timeout=10.0)
            return bool(res.get("ok"))
        except Exception as exc:
            # Redaksi token agar tidak pernah muncul di log error
            msg = str(exc).replace(self._token, "<redacted>") if self._token else str(exc)
            print(f"[WARN] Telegram kirim gagal: {msg}", flush=True)
            return False

    def notify(
        self,
        text: str,
        photo_jpeg: bytes | None = None,
        buttons: list[list[tuple[str, str]]] | None = None,
    ) -> None:
        if not self.configured:
            return

        def _deliver() -> None:
            for chat_id in self.allowed_chat_ids:
                self._send_to_chat(chat_id, text, photo_jpeg=photo_jpeg, buttons=buttons)

        self._pool.submit(_deliver)

    def send_test(self) -> tuple[bool, str]:
        if not self.configured:
            return False, "Telegram belum dikonfigurasi (isi telegram_enabled, token, dan chat_ids di config.json)"
        ok_count = sum(
            1
            for cid in self.allowed_chat_ids
            if self._send_to_chat(cid, "Tes notifikasi IoT Smart Door dari fvault berhasil.")
        )
        if ok_count == 0:
            return False, "Gagal mengirim pesan ke Telegram (cek token/chat_id/koneksi)"
        return True, f"Pesan tes terkirim ke {ok_count} chat Telegram"

    def handle_update(self, update: dict[str, Any]) -> bool:
        if "callback_query" in update:
            cb = update["callback_query"]
            cb_id = str(cb.get("id", ""))
            msg = cb.get("message") or {}
            chat_id = str((msg.get("chat") or {}).get("id", ""))
            data = str(cb.get("data", "")).strip()
            if chat_id not in self._allowed_set:
                return False

            action_map = {
                "door:unlock": ("unlock", "telegram"),
                "door:lock": ("lock", ""),
                "door:deny": ("deny", ""),
                "door:alarm_on": ("alarm", "on"),
                "door:alarm_off": ("alarm", "off"),
                "door:ignore": ("ignore", ""),
            }
            if data not in action_map:
                return False
            act, arg = action_map[data]
            reply_text, photo = self._on_action(act, arg, chat_id)
            if cb_id:
                try:
                    self._call_json(
                        "answerCallbackQuery",
                        {"callback_query_id": cb_id, "text": reply_text[:180]},
                        timeout=6.0,
                    )
                except Exception:
                    pass
            if reply_text and act != "ignore":
                self._send_to_chat(chat_id, reply_text, photo_jpeg=photo)
            return True

        msg = update.get("message")
        if not isinstance(msg, dict):
            return False
        chat_id = str((msg.get("chat") or {}).get("id", ""))
        if chat_id not in self._allowed_set:
            return False
        text = str(msg.get("text", "")).strip()
        if not text.startswith("/"):
            return False

        parts = text.split(maxsplit=1)
        cmd = parts[0].split("@", 1)[0].lower()
        arg = parts[1].strip() if len(parts) > 1 else ""
        cmd_map = {
            "/status": "status",
            "/snapshot": "snapshot",
            "/unlock": "unlock",
            "/lock": "lock",
            "/alarm": "alarm",
            "/setpin": "setpin",
        }
        action = cmd_map.get(cmd)
        if not action:
            self._send_to_chat(
                chat_id,
                "Perintah tersedia: /status, /snapshot, /unlock, /lock, /alarm [on|off], /setpin <6-digit>",
            )
            return True

        reply_text, photo = self._on_action(action, arg, chat_id)
        if reply_text or photo:
            self._send_to_chat(chat_id, reply_text or "OK", photo_jpeg=photo)
        return True

    def _poll_loop(self) -> None:
        while not self._stop_event.is_set():
            try:
                res = self._call_json(
                    "getUpdates",
                    {
                        "timeout": 25,
                        "offset": self._offset,
                        "allowed_updates": ["message", "callback_query"],
                    },
                    timeout=32.0,
                )
                for upd in res.get("result") or []:
                    upd_id = int(upd.get("update_id", 0))
                    if upd_id >= self._offset:
                        self._offset = upd_id + 1
                    self.handle_update(upd)
            except Exception:
                self._stop_event.wait(3.0)

    def start(self) -> None:
        if not self.configured:
            return
        self._stop_event.clear()
        self._poll_thread = threading.Thread(target=self._poll_loop, daemon=True, name="telegram-poll")
        self._poll_thread.start()

    def stop(self) -> None:
        self._stop_event.set()
        self._pool.shutdown(wait=False)
