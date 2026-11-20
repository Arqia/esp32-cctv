# HANDOFF — Proyek Tugas Akhir IoT Smart Door & CCTV (`ESP32-CAM` + `ESP32-D` + `fvault`)

Dokumen ini berisi rangkuman arsitektur perangkat keras, firmware mikrokontroler, backend AI & Telegram Bot di server `fvault`, Web Dashboard HeroUI v3 + Playwright E2E, progres verifikasi terbaru, serta langkah aktivasi/uji lanjutan.

- **Konteks Proyek:** Tugas Akhir Mata Kuliah Mikroprosesor dan Mikrokontroler (IoT *Edge-to-Server Computer Vision*, Smart Door Offline/Online, & Notifikasi Telegram).
- **Rancangan Lengkap:** Lihat cetak biru arsitektur di [PLAN.md](PLAN.md).
- **Status Saat Ini (21 November 2026):**
  - **Transport Cara 2 (`WireGuard wg0 + chunked HMAC-UDP VGA 640×480 DRAM` + Dashboard Tailscale):** Terverifikasi live di LAN (`9,4 FPS`, `drop=0`) maupun WAN hotspot seluler (`5,2–7,8 FPS`, `drop=0` via `IPv4 Port Mapping 51820/udp`).
  - **Smart Door Tahap 1 (`LED 2-warna + Buzzer Aktif + Telegram Bot + HeroUI v3 Web`):**
    - Backend `server/` terdeploy & aktif di `fvault` (`iot-cctv.service` di `100.69.251.58:3300`), lulus `9/9` unit test Python.
    - Web Dashboard `web/` (HeroUI v3 tema monokrom + merah `--danger`) lulus `7/7` tes End-to-End Playwright dan terdeploy di `/home/farrel/iot-cctv/public/`.
    - Firmware `src/esp32cam/main.cpp` dan `src/esp32d/main.cpp` sudah tercompile bersih (`pio run -e esp32d -e esp32cam`), menunggu board dihubungkan ke `COM9`/`COM10` untuk *flashing* dan uji hardware meja.
  - **Tahap 2 (Layar Sentuh `ILI9341 2,8"` + `XPT2046` + Wajah Robot):** Menunggu paket layar tiba.

---

## 1. Keputusan Arsitektur Perangkat Keras & Firmware (Terkunci)

### 1.1 Topologi Perangkat Keras (2 Board + Full 5V)
Sistem memisahkan beban akuisisi citra (*Edge Vision*) dari logika pintu, antarmuka pengguna, dan telemetri IoT:

| Komponen | Peran Utama | Catatan Teknis |
|---|---|---|
| **Board 1: AI-Thinker ESP32-CAM** | *Vision & Flash Node* (Kamera OV2640) | Streaming `VGA 640×480 JPEG` DRAM (`15 MHz XCLK`) via WireGuard `wg0` + chunked HMAC-UDP. `computeMotionCentroid` (`esp_jpg_decode`) dihapus untuk membebaskan DRAM & meningkatkan kelancaran FPS. Slot MicroSD dinonaktifkan agar `GPIO 4` (Flash LED) & `GPIO 14/15` (`UART1`) bebas bentrok. |
| **Board 2: ESP32-D (`ESP32-WROOM-32D` DevKit)** | *Master Smart Door Controller* | Menjalankan *Door State Machine*, verifikasi PIN 6-digit offline (salted `SHA-256` di NVS), 2 LED indikator solenoid, Buzzer Aktif, komunikasi `EMQX MQTT TLS`, `UART2` ke `ESP32-CAM`, serta driver layar `ILI9341 + XPT2046` (Tahap 2). |
| **Jalur Antar-Board** | Kabel Serial `UART` Langsung + Daya | 4 kabel antara ESP32-D (`UART2`) dan ESP32-CAM (`UART1`): `TX2`/`RX2` silang, `5V`, dan `GND`. |
| **Aktuator Prototipe (Tahap 1)** | **2 LED (`Merah` & `Hijau`) + Buzzer Aktif** | Tanpa servo & tanpa solenoid fisik di meja; pin `LED Hijau (GPIO 27)` disiapkan agar kelak tinggal diparalel/diganti Relay 1-channel ke solenoid 12V. |
| **Layar & Sentuh (Tahap 2)** | **ILI9341 2,8" SPI + XPT2046 Touch** | Modul PCB merah 14-pin (`320×240` Landscape), menampilkan wajah robot ekspresif, keypad PIN 6-digit, dan tombol `[BEL]`. |
| **Catu Daya** | 1x Adaptor Eksternal `5V` (`2A–3A`) | Menyuplai ESP32-D (`VIN`/`5V`) dan ESP32-CAM (`5V`) secara paralel dengan **Common `GND`** saat live streaming Wi-Fi. *(Cabut jalur `+5V` adaptor pada board yang sedang dicolok USB laptop).* |

### 1.2 Tabel Pinout & Wiring Lengkap (`ESP32-D` + `ESP32-CAM`)

| Kelompok | Pin `ESP32-D` | Tujuan / Perangkat | Pin Tujuan | Fungsi |
|---|---|---|---|---|
| **UART2 → CAM** | `GPIO 17` (`TX2`) | **ESP32-CAM `UART1 RX`** | `GPIO 15` | Kirim `URL:wg://<wan_ip>:51820` & perintah Flash `FLASH:1/0` |
| **UART2 ← CAM** | `GPIO 16` (`RX2`) | **ESP32-CAM `UART1 TX`** | `GPIO 14` | Terima heartbeat `CAM_OK:<bytes>` dari ESP32-CAM |
| **Indikator Kunci (Tahap 1)** | `GPIO 26` | **LED Merah** | Anoda (+) | Menyala saat pintu `TERKUNCI` (seri resistor `220–330 Ω` ke `GND`) |
| **Indikator Kunci (Tahap 1)** | `GPIO 27` | **LED Hijau / Calon Relay Solenoid** | Anoda (+) | Menyala `5 detik` saat pintu `TERBUKA` (seri resistor `220–330 Ω` ke `GND`) |
| **Audio (Tahap 1)** | `GPIO 32` | **Buzzer Aktif** | Pin `+` | Beep tombol, pola ding-dong bel, konfirmasi buka pintu, dan alarm lockout `30 dtk` |
| **VSPI Bus (Tahap 2)** | `GPIO 18 / 19 / 23` | **ILI9341 + XPT2046** | `SCK / MISO / MOSI` | Bus SPI bersama layar & touchscreen *(dibebaskan dari fungsi servo)* |
| **Display Control (Tahap 2)** | `GPIO 5 / 21 / 22` | **ILI9341** | `CS / DC / RESET` | Kendali panel TFT `320×240` |
| **Touch Control (Tahap 2)** | `GPIO 25` | **XPT2046** | `T_CS` | Chip select layar sentuh |
| **ESP32-CAM Internal** | — | **Built-in Flash LED** | `GPIO 4` | Penerangan kamera (toggle dari Web/Telegram) |

> Seluruh pin di atas menghindari pin SPI Flash (`GPIO 6–11`), pin *input-only* (`GPIO 34–39`), dan pin *strapping* (`GPIO 0, 2, 12, 15`).

### 1.3 Logika Akses, Verifikasi Wajah 3 Detik, & Toolchain Firmware
1. **Verifikasi Wajah `Known` 3 Detik (`FaceHoldTracker`):**
   - `YuNet` (`face_score_threshold = 0.68`) + `SFace` di `fvault` memverifikasi kemiripan wajah terdaftar secara konsisten selama **`3,0 detik`** (dengan toleransi kedip/blur singkat `0,5 detik`).
   - Selama proses tahan, progres `%` dikirim ke `ESP32-D` (`cctv/door/cmd -> face_state`). Setelah penuh `3 detik`, pintu terbuka **`5 detik`** lalu **auto-relock** dengan cooldown `10 detik` untuk wajah yang sama.
2. **PIN Pintu 6 Digit Offline (NVS `ESP32-D`):**
   - Disimpan terpisah dari PIN Web Dashboard dalam bentuk salted `SHA-256` di database `fvault` (`kv_store`) & NVS `ESP32-D` (`pin_salt`, `pin_hash`) agar keypad tetap berfungsi saat internet mati. Salah PIN `3×` memicu lockout + alarm `30 detik`.
3. **Toolchain PlatformIO (`platformio.ini`) & Jaringan:**
   - Environment `[env:esp32d]` & `[env:esp32cam]`, `upload_speed = 460800`, `monitor_speed = 115200`, **`monitor_dtr = 0`**, **`monitor_rts = 0`** (wajib untuk chip serial `1A86:55D4`).
   - `WiFiMulti` di `include/secrets.h` (multi-SSID) + auto-discovery endpoint WireGuard (`wg://<wan_ip>:51820` via STUN & MQTT retained, dengan prioritas subnet LAN + failover WAN `15 detik`).

---

## 2. Backend `fvault`, Telegram Bot & Web Dashboard

### 2.1 Backend Python (`server/` di `fvault:/home/farrel/iot-cctv/`)
- **Stack:** Python 3.13.5 `.venv`, FastAPI + Uvicorn, OpenCV CPU-only (`cv2.FaceDetectorYN` + `cv2.FaceRecognizerSF`), SQLite WAL (`/home/farrel/iot-cctv/data/cctv.db`), WireGuard `wg0` (`51820/udp`) + `HMAC-UDP` (`3301/udp`), EMQX MQTT TLS (`8883`), dan Telegram Bot worker (`server/telegram_bot.py` long-polling tanpa port masuk baru).
- **Endpoint API Utama (`server/app.py`):**
  - Auth & Stream: `POST /api/auth/login`, `POST /api/auth/logout`, `GET /api/auth/me`, `GET /api/stream`, `WS /ws/ui`, `GET /api/health`.
  - Kendali Smart Door: `POST /api/door/unlock`, `POST /api/door/lock`, `POST /api/door/alarm`, `POST /api/door/flash`, `POST /api/door/pin`, `POST /api/telegram/test`.
  - Data & Wajah: `GET/POST/DELETE /api/faces`, `GET /api/events` (kategori: `Known`, `Intruder`, `Bell`, `PinOk`, `PinLockout`, `RemoteUnlock`, `DeviceStatus`), `GET /api/status`.
- **Telegram Bot 2-Arah (`server/telegram_bot.py`):**
  - Whitelist `telegram_chat_ids` (pesan di luar daftar diabaikan), redaksi PIN plaintext pada log.
  - Perintah: `/status`, `/snapshot`, `/unlock`, `/alarm`, `/setpin <6-digit>`.
  - Notifikasi otomatis + tombol inline (`[Buka Pintu]`, `[Tolak]`, `[Bunyikan Alarm]`, `[Abaikan]`) untuk Bel, Intruder (cooldown `30 detik`), Lockout PIN `3×`, akses berhasil, serta status online/offline ESP32-CAM & ESP32-D.

### 2.2 Web Dashboard (`web/` → build ke `server/public/`)
- **Stack:** React 19 + Vite + Tailwind CSS v4 + **HeroUI v3** (`@heroui/react`, `@heroui/styles`) + font `@fontsource-variable/inter`.
- **Desain & Tema (`web/src/styles/globals.css`):** Tema monokrom kustom HeroUI v3 (Light & Dark mode dengan FOUC guard di `web/index.html`) dan warna semantik merah (`--danger`) untuk peringatan/alarm/status terkunci.
- **Fitur UI:**
  - `PinGate`: `InputOTP` 6 digit (`variant="secondary"`), reset otomatis saat PIN salah.
  - `Dashboard`: Live stream MJPEG, `ProgressBar` tahan verifikasi wajah 3 detik, panel status pintu (`TERKUNCI`/`TERBUKA` + countdown, ekspresi robot, status NVS PIN & MQTT), tombol aksi simetris (`Buka Pintu`, `Kunci Paksa`, `Alarm Buzzer`, `Switch Flash LED`), form ubah PIN pintu 6 digit, tombol tes Telegram, filter & tabel `Log Akses` + modal snapshot, serta manajemen `Penghuni` (`EnrollModal` & konfirmasi hapus via `AlertDialog`).
- **Playwright E2E (`web/e2e/`):** Diuji terhadap backend FastAPI lokal terisolasi (`web/e2e/test_backend.py`) dan lulus **7/7 skenario** tanpa `pageerror` di desktop (Light/Dark) maupun mobile (`390×844`).

---

## 3. Log Progres & Langkah Uji Lanjutan

### 3.1 Riwayat Verifikasi Terukur
- **Onboarding & UART Hardware (`COM9` + `COM10`) — LOLOS:**
  - `ESP32-CAM` (`COM10`, CH340 `1A86:7523`, MAC `44:1d:64:f3:e8:6c`): probe `OV2640` & streaming `VGA 640×480 DRAM` via `wg0` (`9,4 FPS` LAN, `5,2–7,8 FPS` WAN seluler, `drop=0`).
  - `ESP32-D` (`COM9`, `1A86:55D4`, MAC `ec:e3:34:21:4c:7c`): komunikasi serial `UART2 ↔ CAM` teruji dua arah.
- **Tahap 1 Backend, Web UI & Firmware Compile — LOLOS:**
  - `server/tests` (`unittest`): **9/9 OK**.
  - `web/` (`npm run build` + `npm run test:e2e`): **7/7 passed** (`10.1s`), bundle terdeploy ke `/home/farrel/iot-cctv/public/` (`GET http://100.69.251.58:3300/` → `200`, `/api/health` → `{"ok":true}`).
  - PlatformIO (`pio run -e esp32d -e esp32cam`): sukses tanpa error.

### 3.2 Langkah Berikutnya (Hardware Meja & Telegram)
1. *(Opsional)* Isi `telegram_enabled: true`, `telegram_bot_token`, dan `telegram_chat_ids` pada `/home/farrel/iot-cctv/secrets/config.json` di `fvault`, lalu `systemctl --user restart iot-cctv.service`.
2. Hubungkan `ESP32-D` (`COM9`) dan `ESP32-CAM` (`COM10`), rakit **LED Merah (`GPIO 26`)**, **LED Hijau (`GPIO 27`)**, dan **Buzzer Aktif (`GPIO 32`)**, lalu flash kedua board.
3. Uji serial harness di `COM9` (`bell`, `pin123456`, `f1`/`f0`, `s`) serta uji live kamera → tahan wajah Known `3 detik` → `LED Hijau` menyala `5 detik` → `LED Merah` menyala kembali & notifikasi Telegram/Dashboard masuk.
4. Setelah layar `ILI9341 2,8"` tiba, lanjut **Tahap 2** sesuai [PLAN.md](PLAN.md).

### 3.3 Perintah Cepat Developer (PowerShell)

```powershell
# Compile kedua firmware
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -d c:\Users\Farrel\.dev\esp32-cctv

# Upload & Monitor ESP32-CAM (COM10) / ESP32-D (COM9)
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -d c:\Users\Farrel\.dev\esp32-cctv -e esp32cam -t upload -t monitor
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -d c:\Users\Farrel\.dev\esp32-cctv -e esp32d -t upload -t monitor

# Build UI & jalankan Playwright E2E
cd web; npm run build; npm run test:e2e

# Jalankan unit test backend
server\.venv\Scripts\python.exe -m unittest discover -s server/tests -v
```
