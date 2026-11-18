from __future__ import annotations

import json
import ssl
from typing import Callable

import paho.mqtt.client as mqtt


class MqttBridge:
    """Thin Paho-MQTT bridge for ESP32-D commands, telemetry, and tunnel discovery."""

    def __init__(
        self,
        host: str,
        port: int,
        username: str,
        password: str,
        use_tls: bool,
        prefix: str,
        on_status: Callable[[dict], None],
    ) -> None:
        self.host = host.strip()
        self.port = port
        self.prefix = prefix.strip("/")
        self.on_status = on_status
        self.connected = False
        self._last_tunnel_url: str | None = None
        self._client: mqtt.Client | None = None

        if not self.host:
            return

        client = mqtt.Client(
            callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
            client_id=f"fvault-iot-cctv",
        )
        if username:
            client.username_pw_set(username, password)
        if use_tls:
            client.tls_set(cert_reqs=ssl.CERT_REQUIRED)

        client.on_connect = self._handle_connect
        client.on_disconnect = self._handle_disconnect
        client.on_message = self._handle_message
        self._client = client

    def start(self) -> None:
        if self._client is None:
            return
        self._client.connect_async(self.host, self.port, keepalive=30)
        self._client.loop_start()

    def stop(self) -> None:
        if self._client is None:
            return
        self._client.loop_stop()
        self._client.disconnect()

    def _handle_connect(self, client, userdata, flags, reason_code, properties) -> None:
        self.connected = not reason_code.is_failure
        if self.connected:
            client.subscribe(f"{self.prefix}/status", qos=1)
            if self._last_tunnel_url:
                self.publish_tunnel_url(self._last_tunnel_url)

    def _handle_disconnect(self, client, userdata, disconnect_flags, reason_code, properties) -> None:
        self.connected = False

    def _handle_message(self, client, userdata, msg) -> None:
        try:
            payload = json.loads(msg.payload.decode("utf-8"))
        except Exception:
            return
        if isinstance(payload, dict):
            self.on_status(payload)

    def publish_cmd(self, payload: dict) -> bool:
        if self._client is None or not self.connected:
            return False
        self._client.publish(
            f"{self.prefix}/cmd",
            json.dumps(payload),
            qos=1,
            retain=False,
        )
        return True

    def publish_tunnel_url(self, url: str) -> bool:
        self._last_tunnel_url = url
        if self._client is None or not self.connected:
            return False
        self._client.publish(
            f"{self.prefix}/config/tunnel_url",
            url,
            qos=1,
            retain=True,
        )
        return True
