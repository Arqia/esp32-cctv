# IoT Smart Door & CCTV (`ESP32-CAM` + `ESP32-D` + `ILI9341` + `Telegram Bot`)

Prototipe sistem **Smart Door & CCTV** berbasis *Edge-to-Server Computer Vision* yang menggabungkan `ESP32-CAM`, `ESP32-D` dengan layar sentuh `ILI9341 2,4"` (ekspresi wajah robot **EVE 2.5D**), backend AI CPU-only (`YuNet + SFace` di FastAPI), Web Dashboard **HeroUI v3**, serta kontrol dan notifikasi interaktif **Telegram Bot**.

---

## Fitur Utama

- **Face Recognition Auto-Unlock (`YuNet + SFace`):**
  - Deteksi & pengenalan wajah CPU-only pada `VGA 640×480 JPEG` (`9,4 FPS`, `tx_err=0`, `q_drop=0`, `inc=0`).
  - Wajah terdaftar (`Known`) yang bertahan **`3,0 detik`** berturut-turut (*grace gap* `0,5 detik`) otomatis membuka pintu selama **`5 detik`** lalu **auto-relock** dengan *re-trigger cooldown* `10 detik`.
- **Antarmuka Pintu `ILI9341 2,4"` + `XPT2046` & Keypad PIN Offline:**
  - Layar sentuh `320×240` Landscape menampilkan ekspresi robot **EVE 2.5D** sesuai state pintu (`IDLE`, `VERIFYING`, `UNLOCKED`, `INTRUDER`, `BELL_RINGING`, `ACCESS_DENIED`, `LOCKOUT`, `OFFLINE`).
  - Keypad PIN 6-digit tersimpan sebagai salted `SHA-256` di **NVS `ESP32-D`** agar tetap bisa membuka pintu saat Wi-Fi/server mati. Salah PIN `3×` berturut-turut memicu **lockout + alarm buzzer `30 detik`**.
  - Tombol `[BEL]` fisik di layar untuk memanggil pemilik lewat Telegram.
- **Arsitektur Single-Radio (Bebas Interferensi RF):**
  - Hanya `ESP32-CAM` yang mengaktifkan radio Wi-Fi 2,4 GHz + `WireGuard wg0` (`CAMERA_FB_IN_DRAM`, `15 MHz XCLK`, `1280B` chunk, `802.11g`).
  - `ESP32-D` menonaktifkan Wi-Fi/MQTT sepenuhnya dan berkomunikasi dua arah lewat **`UART2 ↔ UART1`** dengan relay paket kontrol terotentikasi **HMAC-SHA256 (`EC`)** di `ESP32-CAM` (`MqttBridge` tetap tersedia sebagai *fallback* sisi server).
- **Web Dashboard (`HeroUI v3` — Light & Dark Mode):**
  - Autentikasi PIN Gate 6-digit, live stream MJPEG, progress verifikasi wajah, kontrol **Buka Pintu**, **Kunci Paksa**, **Alarm Buzzer**, **Flash LED**, ubah PIN pintu 6-digit, manajemen penghuni (`EnrollModal`), dan log akses + preview snapshot.
- **Telegram Bot 2-Arah (`Long-Polling`, Whitelist `chat_id`):**
  - Perintah: `/status`, `/snapshot`, `/unlock`, `/alarm`, `/setpin <6-digit>`.
  - Notifikasi terkalibrasi anti-spam:
    - **Intruder:** kirim foto + `[Buka Pintu]` / `[Bunyikan Alarm]` / `[Abaikan]` hanya jika wajah asing bertahan **`1,8 detik`** (*grace gap* `0,5 detik`), diabaikan saat pintu `UNLOCKED`, cooldown **`30 detik`**.
    - **Tombol `[BEL]`:** kirim foto + `[Buka Pintu]` / `[Tolak]` setiap ditekan.
    - **Salah PIN 3× (Lockout):** kirim foto + `[Matikan Alarm]`.
    - **Akses Berhasil:** `Wajah Known` (foto + teks), `PIN Benar` (teks), `Remote Unlock` (teks; tanpa pesan ganda saat dipicu dari Telegram sendiri).
    - **Status Perangkat:** *debounce* **`20 detik`** sebelum lapor Offline, digabung menjadi **1 pesan (`ESP32-CAM & ESP32-D`)** pada mode Single-Radio.

---

## Arsitektur Sistem

```mermaid
flowchart LR
    D["ESP32-D\n(ILI9341 + XPT2046 + LED + Buzzer + NVS PIN)"] <-->|"UART2 / UART1\n(GPIO 16/17 <-> 14/15)"| CAM["ESP32-CAM (OV2640)\n(Single-Radio Wi-Fi + Flash GPIO 4)"]
    CAM <-->|"WireGuard wg0\nHMAC-UDP Video (:3301) & Ctrl EC (:3301/:3302)"| SRV["Backend Server\nFastAPI + OpenCV YuNet/SFace + SQLite"]
    SRV <-->|"HTTP / MJPEG / WS /ws/ui"| WEB["Web Dashboard\nReact 19 + Vite + HeroUI v3"]
    SRV <-->|"HTTPS Long-Polling"| TG["Telegram Bot\n(/status, /snapshot, /unlock, /alarm, /setpin)"]
```

---

## Pinout & Catatan Hardware

| Komponen | Pin `ESP32-D` | Tujuan / Perangkat | Pin Tujuan | Keterangan |
|---|---|---|---|---|
| **UART2 ↔ CAM** | `GPIO 16` (`RX2`) | `ESP32-CAM` | `GPIO 14` (`TX`) | Terima `CAM_OK`, status, event |
| **UART2 ↔ CAM** | `GPIO 17` (`TX2`) | `ESP32-CAM` | `GPIO 15` (`RX`) | Kirim `URL`, perintah, sinkronisasi PIN |
| **LED Terkunci** | `GPIO 26` | LED Merah (+) | Anoda | Seri resistor `220–330 Ω` ke `GND` |
| **LED Terbuka** | `GPIO 27` | LED Hijau / Relay 1-ch | Anoda | Menyala `5 detik` saat `UNLOCKED` |
| **Buzzer Aktif** | `GPIO 32` | Buzzer (+) | Pin `+` | Beep sentuh, bel, unlock, alarm lockout |
| **SPI Layar & Touch** | `GPIO 18 / 19 / 23` | `ILI9341` + `XPT2046` | `SCK / MISO / MOSI` | Bus VSPI bersama |
| **Display Control** | `GPIO 5 / 21 / 22` | `ILI9341` | `CS / DC / RESET` | Panel `320×240` Landscape (`TFT_ROTATION=3` 180°, `SPI 10 MHz`) |
| **Touch Control** | `GPIO 25` | `XPT2046` | `T_CS` | Touch `2 MHz` + *Z pre-check* (NVS key `tcal3`) |
| **Flash Kamera** | — | `ESP32-CAM` | `GPIO 4` | Built-in Flash LED |

> [!WARNING]
> **Catatan Hardware `ESP32-CAM`:**
> - Pada sebagian revisi papan `ESP32-CAM`, **Pin 8 di bawah `U0T` adalah `GND/R` (`RESET`/`EN`), bukan `GND`**. Menghubungkan Pin 8 ke `GND` `ESP32-D` akan menahan kamera dalam kondisi reset. Gunakan pin `GND` asli atau catu kedua board dari **1 powerbank 2-port** (*shared USB ground*).
> - Catu kedua board melalui kabel USB pendek/tebal dari **1 sumber stabil** (`5V 2A–3A` / 1 powerbank 2-port) — port USB laptop yang tidak stabil atau sumber daya terpisah tanpa common `GND` dapat memicu *packet loss* Wi-Fi 2,4 GHz pada `ESP32-CAM`.

---

## Struktur Proyek

```text
esp32-cctv/
├── include/
│   └── secrets.example.h         # Template kredensial Wi-Fi, token kamera, & WireGuard
├── src/
│   ├── esp32cam/main.cpp         # Firmware ESP32-CAM (VGA DRAM, WireGuard UDP, relay UART/EC)
│   └── esp32d/
│       ├── main.cpp              # Firmware ESP32-D (Door State Machine, NVS PIN, LED, Buzzer)
│       ├── tft_ui.h / .cpp       # UI layar sentuh ILI9341 + XPT2046
│       └── eve_tft_rle.h         # Aset & renderer ekspresi wajah robot EVE 2.5D
├── server/
│   ├── app.py                    # FastAPI server, HMAC-UDP ingest, face/intruder/device trackers
│   ├── config.py                 # Konfigurasi & environment loader
│   ├── db.py                     # SQLite WAL (wajah terdaftar, event log, kv_store)
│   ├── vision.py                 # Pipeline OpenCV YuNet + SFace
│   ├── telegram_bot.py           # Worker Telegram Bot long-polling & inline callbacks
│   ├── mqtt_bridge.py            # Fallback MQTT bridge
│   ├── secrets.example.json      # Template konfigurasi server & Telegram
│   └── tests/test_server.py      # Unit test backend (14/14 OK)
├── web/
│   ├── src/                      # React 19 + Vite + Tailwind CSS v4 + HeroUI v3
│   └── e2e/                      # Suite Playwright E2E (7/7 passed)
├── deploy/iot-cctv.service       # Unit systemd user service
├── platformio.ini                # Konfigurasi build PlatformIO (esp32d & esp32cam)
├── PLAN.md                       # Cetak biru arsitektur & protokol
├── HANDOFF.md                    # Status verifikasi & panduan operasional
└── CONTRIBUTING.md               # Aturan keamanan & alur kerja tim
```

---

## Setup & Pengujian Cepat

### 1. Siapkan Konfigurasi Rahasia (Tidak Masuk Git)
- **Firmware:** salin `include/secrets.example.h` → `include/secrets.h`, lalu isi Wi-Fi, token kamera, dan key WireGuard.
- **Backend:** salin `server/secrets.example.json` → `server/secrets/config.json`, lalu sesuaikan `dashboard_pin`, `door_pin`, `cam_token`, `cam_lan_ip`, serta kredensial Telegram jika diaktifkan.

### 2. Compile & Upload Firmware (`PlatformIO`)
```powershell
pio run -e esp32d -e esp32cam
pio run -e esp32cam -t upload -t monitor
pio run -e esp32d -t upload -t monitor
```

### 3. Backend Python & Unit Test
```powershell
cd server
python -m venv .venv
.venv\Scripts\python.exe -m pip install -r requirements.txt
.venv\Scripts\python.exe -m unittest discover -s tests -v
```

### 4. Web Dashboard & Playwright E2E
```powershell
cd web
npm install
npm run build
npm run test:e2e
```

Untuk deployment di Linux (`systemd`), gunakan template unit pada [deploy/iot-cctv.service](deploy/iot-cctv.service).

---

## Dokumentasi Terkait

- [PLAN.md](PLAN.md) — Cetak biru arsitektur, state machine, dan kontrak protokol.
- [HANDOFF.md](HANDOFF.md) — Log verifikasi hardware/server dan checklist presentasi.
- [CONTRIBUTING.md](CONTRIBUTING.md) — Aturan keamanan kredensial dan checklist sebelum push.
