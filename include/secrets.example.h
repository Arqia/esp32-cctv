#pragma once

// Salin file ini menjadi "include/secrets.h" lalu isi kredensial asli Anda.
// File "include/secrets.h" otomatis diabaikan oleh Git (.gitignore).

struct WifiCredential {
  const char *ssid;
  const char *pass;
};

static const WifiCredential WIFI_LIST[] = {
  { "WIFI_KOS_ANDA", "PASSWORD_WIFI_KOS" },
  { "HOTSPOT_HP_KAMPUS", "PASSWORD_HOTSPOT" }
};
static constexpr size_t WIFI_COUNT = sizeof(WIFI_LIST) / sizeof(WIFI_LIST[0]);

// Private Cloud MQTT (EMQX Serverless / HiveMQ Cloud) - port TLS 8883
#define SECRET_MQTT_HOST   "xxx.emqxsl.com"
#define SECRET_MQTT_PORT   8883
#define SECRET_MQTT_USER   "esp32_cctv"
#define SECRET_MQTT_PASS   "ganti-password-mqtt"
#define SECRET_MQTT_PREFIX "cctv"

// Harus sama persis dengan "cam_token" di /home/farrel/iot-cctv/secrets/config.json
#define SECRET_CAM_TOKEN   "ganti-dengan-token-acak-panjang"
// PIN cadangan awal (6 digit) sebelum sinkronisasi hash NVS dari fvault
#define SECRET_DOOR_PIN    "654321"

// Konfigurasi WireGuard + UDP video streaming (Cara 2)
#define SECRET_WG_ENABLE            1
#define SECRET_WG_PRIVATE_KEY       "ganti-dengan-private-key-wireguard-esp32"
#define SECRET_WG_SERVER_PUBLIC_KEY "ganti-dengan-public-key-wireguard-fvault"
#define SECRET_WG_LOCAL_IP          10, 8, 0, 2
#define SECRET_WG_SERVER_IP         10, 8, 0, 1
#define SECRET_WG_LAN_ENDPOINT      "192.168.100.16"
#define SECRET_WG_WAN_ENDPOINT      "125.160.155.195"
#define SECRET_WG_PORT              51820
#define SECRET_UDP_VIDEO_PORT       3301
