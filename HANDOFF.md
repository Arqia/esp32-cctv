# HANDOFF — Proyek Tugas Akhir IoT Smart Door & CCTV (`ESP32-CAM` + `ESP32-D` + `fvault`)

Dokumen ini berisi rangkuman arsitektur perangkat keras, firmware mikrokontroler, backend AI & Telegram Bot di server `fvault`, Web Dashboard HeroUI v3 + Playwright E2E, progres verifikasi terbaru, serta langkah aktivasi/uji lanjutan.

- **Konteks Proyek:** Tugas Akhir Mata Kuliah Mikroprosesor dan Mikrokontroler (IoT *Edge-to-Server Computer Vision*, Smart Door Offline/Online, & Notifikasi Telegram).
- **Rancangan Lengkap:** Lihat cetak biru arsitektur di [PLAN.md](PLAN.md).
- **Status Saat Ini (3 Desember 2026):**
  - **Transport & Ceiling Hardware:** `ESP32-CAM` `VGA 640×480 DRAM x1` (`15 MHz XCLK`, `1280B` chunks, `802.11g`) via `WireGuard wg0` (`51820/udp`) + `HMAC-UDP` (`3301/udp`) mencapai batas maksimal stabil **`9,4 FPS`, `tx_err=0`, `q_drop=0`, `inc=0`, `rx_gap_max_ms=125–206 ms`** di LAN (`ping 4,4–13,7 ms`). *(Catatan: `CAMERA_FB_IN_PSRAM` terbukti memicu kontensi DMA/Wi-Fi `errno 12 ENOMEM`.)*
  - **Arsitektur Single-Radio (Final):** Wi-Fi/MQTT di `ESP32-D` dimatikan total (`RAM 8,6%`, `Flash 31,4%`) untuk menghilangkan interferensi RF jarak dekat di dalam casing 3D-print. Seluruh perintah (`unlock`, `lock`, `flash`, `alarm`, `deny`, `face_state`), status, event, dan sinkronisasi PIN NVS berjalan dua arah lewat **`ESP32-D ↔ UART2/UART1 (IO14/IO15/GND) ↔ ESP32-CAM ↔ WireGuard UDP (:3301/:3302, magic 'EC' HMAC-SHA256) ↔ fvault`** (`MqttBridge` tetap dipertahankan sebagai *fallback* sisi server).
  - **Tahap 2 (`ILI9341 2,4"` + `XPT2046` + Wajah Robot EVE 2.5D):** Terverifikasi live di `COM9` (`idD3=0x41009341`, orientasi **`TFT_ROTATION=3` terbalik 180°** untuk posisi casing dengan kunci NVS sentuh **`tcal3`**, **`SPI 10 MHz`** + interval render **`100 ms`** anti-EMI, Touch `2 MHz` + Z pre-check, keypad PIN 6-digit NVS offline, tombol `[BEL]`, dan remote `Flash`/`Unlock 5s` + auto-relock `IDLE`).
  - **Backend `server/` & Web `web/`:** `server/` aktif di `fvault` (`100.69.251.58:3300`, dilengkapi auto-wake ARP `cam_lan_ip`), lulus **14/14** unit test Python; Web Dashboard HeroUI v3 terdeploy di `/home/farrel/iot-cctv/public/`.
  - **Status Hardware, Casing & Catu Daya Terbaru:** Rangkaian sudah dirakit ke dalam casing 3D (`badan.stl` & `tutup.stl`) dengan `ESP32-CAM-MB` baru (`IO14`/`IO15` disolder di bawah PCB MB). **Temuan penting:** (1) Pin 8 di bawah `U0T` pada `ESP32-CAM` adalah **`GND/R` (`RESET`/`EN`)**, bukan `GND` — menghubungkannya ke `GND` `ESP32-D` menahan kamera dalam mode reset. (2) Port USB laptop yang tidak stabil / sumber terpisah tanpa common `GND` menyebabkan *packet loss* RF (`inc` naik & `ping` drop meski `ESP32-D` ditahan di `RESET`); dengan kedua board dicatu lewat **1 powerbank 2-port** (*shared USB ground*) + kabel USB yang stabil, koneksi kembali normal (**`9,4 FPS`, `tx_err=0`, `q_drop=0`, `inc=0`**) serta **E2E Telegram Bot aktif** (`/status`, `/snapshot`, `/unlock`, `[BEL]` → foto + `[Buka Pintu]`).

---

## 1. Keputusan Arsitektur Perangkat Keras & Firmware (Terkunci)

### 1.1 Topologi Perangkat Keras (2 Board + Full 5V)
Sistem memisahkan beban akuisisi citra (*Edge Vision*) dari logika pintu, antarmuka pengguna, dan telemetri IoT:

| Komponen | Peran Utama | Catatan Teknis |
|---|---|---|
| **Board 1: AI-Thinker ESP32-CAM** | *Vision & Flash Node* (Kamera OV2640) | Streaming `VGA 640×480 JPEG` DRAM (`15 MHz XCLK`) via WireGuard `wg0` + chunked HMAC-UDP. `computeMotionCentroid` (`esp_jpg_decode`) dihapus untuk membebaskan DRAM & meningkatkan kelancaran FPS. Slot MicroSD dinonaktifkan agar `GPIO 4` (Flash LED) & `GPIO 14/15` (`UART1`) bebas bentrok. |
| **Board 2: ESP32-D (`ESP32-WROOM-32D` DevKit)** | *Master Smart Door Controller* | Menjalankan *Door State Machine*, verifikasi PIN 6-digit offline (salted `SHA-256` di NVS), 2 LED indikator solenoid, Buzzer Aktif, `UART2` ke `ESP32-CAM` (**Wi-Fi & MQTT dimatikan**), serta driver layar `ILI9341 + XPT2046` (`eve_tft_rle.h`, `tft_ui.cpp`). |
| **Jalur Antar-Board** | Kabel Serial `UART` + Common `GND` | 3 kabel sinyal antara `ESP32-D` (`GPIO 16/17/GND`) dan `ESP32-CAM` (`IO14/IO15/GND`). **Jangan** menyelipkan kabel di dalam soket *female* `ESP32-CAM-MB`; solder 3 titik di bawah PCB MB baru atau pakai header terpisah + catu daya paralel. |
| **Aktuator Prototipe (Tahap 1)** | **2 LED (`Merah` & `Hijau`) + Buzzer Aktif** | Tanpa servo & tanpa solenoid fisik di meja; pin `LED Hijau (GPIO 27)` disiapkan agar kelak tinggal diparalel/diganti Relay 1-channel ke solenoid 12V. |
| **Layar & Sentuh (Tahap 2)** | **ILI9341 2,4" SPI + XPT2046 Touch** | Modul PCB `320×240` Landscape (`idD3=0x41009341`), menampilkan wajah robot EVE 2.5D, keypad PIN 6-digit, tombol `[BEL]`, dan `INFO`. |
| **Catu Daya** | `5V` Impedansi Rendah (`2A–3A`) | `ESP32-CAM` membutuhkan jalur `5V/GND` pendek/tebal (duduk di `ESP32-CAM-MB` baru, atau kabel tebal + elko `470 µF 16V` langsung dari adaptor `5V 2A–3A` — **jangan** disuplai lewat jumper tipis `20 cm` tunggal atau lewat pin `VIN` `ESP32-D`). |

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
- **Telegram Bot 2-Arah (`server/telegram_bot.py` & `server/app.py`):**
  - Whitelist `telegram_chat_ids` (pesan di luar daftar diabaikan), redaksi PIN plaintext pada log.
  - Perintah: `/status`, `/snapshot`, `/unlock`, `/alarm`, `/setpin <6-digit>`.
  - Syarat notifikasi terkalibrasi anti-spam:
    - **Intruder (Wajah Asing):** tahan **`1,8 detik`** berturut-turut (`grace gap 0,5 detik`), **diabaikan saat pintu `UNLOCKED`**, cooldown **`30 detik`**, kirim foto + `[Buka Pintu]` / `[Bunyikan Alarm]` / `[Abaikan]`.
    - **Bel `[BEL]`:** setiap ditekan (tanpa cooldown) kirim foto + `[Buka Pintu]` / `[Tolak]`.
    - **Salah PIN 3× (Lockout):** kirim foto + `[Matikan Alarm]` (salah PIN 1×/2× hanya masuk Log Dashboard).
    - **Akses Berhasil:** `Wajah Known` (tahan `3,0 detik`, cooldown `10 detik`, dengan foto), `PIN Benar` (teks), `Remote Unlock` (teks; dari Telegram sendiri cukup 1 pesan konfirmasi tanpa duplikasi).
    - **Device Offline/Online:** *debounce* **`20 detik`** sebelum lapor Offline; saat `ESP32-CAM` putus dalam mode Single-Radio, digabung menjadi **1 pesan (`ESP32-CAM & ESP32-D`)** saat Offline dan Online.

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
- **Tahap 1 & 2 Backend, Web UI, Telegram E2E & Firmware Compile — LOLOS:**
  - `server/tests` (`unittest`): **14/14 OK** (`0.80s`).
  - `web/` (`npm run build` + `npm run test:e2e`): **7/7 passed** (`10.1s`), bundle terdeploy ke `/home/farrel/iot-cctv/public/` (`GET http://100.69.251.58:3300/` → `200`, `/api/health` → `{"ok":true}`).
  - PlatformIO (`pio run -e esp32d -e esp32cam`): **2/2 sukses** tanpa error (`esp32d` terpasang dengan `TFT_ROTATION=3`, `tcal3`, `SPI 10 MHz`).
  - **Live Hardware & Telegram Web E2E (`COM9` + `COM3` + `fvault`):** `9,4 FPS`, `tx_err=0`, `q_drop=0`, `inc=0`, `ping 3,95–5,71 ms`; `/status`, `/snapshot`, `/unlock`, dan hardware `[BEL]` → `[Buka Pintu]` terverifikasi langsung di bot `Smart Door`.

### 3.2 Langkah Berikutnya (Persiapan Presentasi)
1. **Kalibrasi Sentuh & Cek Akhir Casing:** Jika koordinat sentuh setelah rotasi `180°` terasa sedikit bergeser di casing, jalankan **`INFO` → `KALIBRASI`** untuk menyimpan ke NVS (`tcal3`). Pastikan kedua kabel micro-USB memakai sumber stabil (**1 powerbank 2-port**), bukan port USB laptop yang longgar/tidak stabil.
2. **Demo Presentasi:** Pastikan `fvault` (`iot-cctv.service`) aktif dan powerbank menyuplai kedua board, lalu demonstrasikan tahan wajah `Known` `3 detik` → `UNLOCKED` `5 detik` → auto-relock `IDLE`, `Intruder` (`1,8 detik` saat `TERKUNCI`), `[BEL]` → Telegram `[Buka Pintu]`, serta Keypad PIN 6-digit + lockout `3×`.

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
