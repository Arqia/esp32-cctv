# Panduan Kontribusi Tim — IoT Smart Door & CCTV

Dokumen ini menjadi aturan kerja bersama untuk seluruh anggota kelompok pada repositori `esp32-cctv`.

## 1. Aturan Keamanan (Wajib)

- **Dilarang keras commit kredensial atau data sensitif**:
  - `include/secrets.h` (SSID/password Wi-Fi, kredensial MQTT, token kamera, key WireGuard)
  - `server/secrets/` (`config.json`, `session.key`, PIN dashboard/pintu, token Telegram Bot)
  - `server/data/` (database SQLite, foto wajah terdaftar, snapshot)
  - `HOME_SERVER.md`, `.env`, atau file konfigurasi server pribadi lainnya.
- Gunakan file template saat setup lokal:
  - Firmware: salin `include/secrets.example.h` menjadi `include/secrets.h`.
  - Backend: salin `server/secrets.example.json` menjadi `server/secrets/config.json`.
- Selalu jalankan `git status` sebelum commit agar tidak ada file rahasia atau hasil build/artifak tes (`server/public/`, `web/test-results/`, `web/playwright-report/`) yang ikut tercatat.

## 2. Alur Kerja Git

1. Sinkronkan branch `main` sebelum mulai bekerja:
   ```bash
   git checkout main
   git pull origin main
   ```
2. Gunakan branch terpisah untuk fitur/perbaikan besar (`feat/<nama>`, `fix/<nama>`, `ui/<bagian>`, `docs/<bagian>`) agar riwayat perubahan tetap rapi.
3. Buat commit yang fokus dan ringkas (mis. `feat(smart-door): tahap 1 backend, ui heroui v3, dan firmware led-buzzer`).

## 3. Batasan Arsitektur & Kode

Mengacu pada [PLAN.md](PLAN.md) dan [HANDOFF.md](HANDOFF.md), hal berikut **dikunci bersama**:

- **Pinout & UART `ESP32-D` ↔ `ESP32-CAM`:**
  - `ESP32-D GPIO 16 (RX2)` ← `ESP32-CAM GPIO 14 (TX)`
  - `ESP32-D GPIO 17 (TX2)` → `ESP32-CAM GPIO 15 (RX)`
  - Indikator Kunci: `LED Merah` → `GPIO 26`, `LED Hijau` / Calon Relay Solenoid → `GPIO 27`
  - Audio: `Buzzer Aktif` → `GPIO 32`
  - Cadangan VSPI Layar & Sentuh `ILI9341 + XPT2046` (Tahap 2): `SCK GPIO 18`, `MISO GPIO 19`, `MOSI GPIO 23`, `CS GPIO 5`, `DC GPIO 21`, `RESET GPIO 22`, `T_CS GPIO 25`
  - Flash LED `ESP32-CAM`: `GPIO 4`
  - Pertahankan `monitor_dtr = 0` dan `monitor_rts = 0` di `platformio.ini`.
- **Format video & AI:**
  - Kamera memakai `VGA 640×480 JPEG` dengan `CAMERA_FB_IN_DRAM` (tanpa `PSRAM`, `15 MHz XCLK`) serta fallback otomatis `HVGA`/`CIF`/`QVGA` via chunked HMAC-UDP di atas WireGuard (`wg0`). Jangan mengembalikan ke `CAMERA_FB_IN_PSRAM` (memicu interferensi Wi-Fi pada board target).
  - Backend `server/` memakai OpenCV CPU-only (`YuNet + SFace`) dan Telegram Bot stdlib long-polling (`server/telegram_bot.py`); hindari menambah library berat (PyTorch/CUDA/TensorFlow) karena target server `fvault` hanya memiliki RAM 3,7 GiB.
- **Kompatibilitas build:** firmware di `src/` harus tetap bisa di-compile menggunakan `secrets.example.h` jika `secrets.h` belum ada.
- **Frontend `web/`:** gunakan pola compound component **HeroUI v3** (`@heroui/react`, `@heroui/styles`) dan token semantik di `web/src/styles/globals.css`. Jangan mengedit isi folder `server/public/` secara manual karena folder tersebut di-generate oleh `npm run build`.

## 4. Setup Lokal & Checklist Wajib Sebelum Push

Pastikan semua komponen yang tersentuh lolos pengecekan berikut:

### A. Frontend & Playwright E2E (`web/`)
```bash
cd web
npm install
npm run build
npm run test:e2e
```
*(Perintah `npm run build` menghasilkan bundle statis ke `server/public/` yang dipakai unit test backend maupun suite E2E Playwright terhadap `web/e2e/test_backend.py`.)*

### B. Backend (`server/`)
```bash
cd server
python -m venv .venv
# Aktifkan .venv, lalu:
pip install -r requirements.txt
python -m unittest discover -s tests -v
```
Pastikan seluruh unit test berstatus `OK`.

### C. Firmware (`src/esp32d/` & `src/esp32cam/`)
Compile kedua environment PlatformIO dari root repo:
```bash
pio run -e esp32d -e esp32cam
```
Pastikan `esp32d` dan `esp32cam` sama-sama sukses tanpa error kompilasi.
