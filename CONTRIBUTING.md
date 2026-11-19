# Panduan Kontribusi Tim — IoT Smart CCTV

Dokumen ini menjadi aturan kerja bersama untuk seluruh anggota kelompok pada repositori `esp32-cctv`.

## 1. Aturan Keamanan (Wajib)

- **Dilarang keras commit kredensial atau data sensitif**:
  - `include/secrets.h` (SSID/password Wi-Fi, kredensial MQTT, token kamera)
  - `server/secrets/` (`config.json`, `session.key`, PIN dashboard)
  - `server/data/` (database SQLite, foto wajah terdaftar, snapshot)
  - `HOME_SERVER.md`, `.env`, atau file konfigurasi server pribadi lainnya.
- Gunakan file template saat setup lokal:
  - Firmware: salin `include/secrets.example.h` menjadi `include/secrets.h`.
  - Backend: salin `server/secrets.example.json` menjadi `server/secrets/config.json`.
- Selalu jalankan `git status` sebelum commit agar tidak ada file rahasia atau hasil build yang ikut tercatat.

## 2. Alur Kerja Git & Pull Request

1. **Jangan push langsung ke branch `main`.**
2. Sinkronkan `main` lokal sebelum mulai bekerja:
   ```bash
   git checkout main
   git pull origin main
   ```
3. Buat branch baru per fitur atau perbaikan:
   - `feat/<nama-fitur>` — penambahan fitur (mis. `feat/servo-preset`)
   - `fix/<nama-bug>` — perbaikan bug (mis. `fix/cam-reconnect`)
   - `ui/<bagian>` — pembaruan antarmuka dashboard
   - `docs/<bagian>` — pembaruan dokumentasi
4. Buat commit yang fokus dan ringkas (mis. `fix(esp32cam): tambah retry init ov2640`).
5. Buka **Pull Request (PR)** ke `main`, jelaskan ringkas apa yang diubah serta cara mengetesnya, dan minta review minimal 1 teman kelompok sebelum merge.

## 3. Batasan Arsitektur & Kode

Mengacu pada [HANDOFF.md](HANDOFF.md), hal berikut **dikunci bersama** dan tidak boleh diubah sepihak tanpa persetujuan tim:

- **Pinout & UART ESP32-D ↔ ESP32-CAM:**
  - `ESP32-D GPIO 16 (RX2)` ← `ESP32-CAM GPIO 14 (TX)`
  - `ESP32-D GPIO 17 (TX2)` → `ESP32-CAM GPIO 15 (RX)`
  - Servo Pan → `GPIO 18` (`20°–160°`), Servo Tilt → `GPIO 19` (`35°–135°`), Flash LED → `GPIO 4`
  - Pertahankan `monitor_dtr = 0` dan `monitor_rts = 0` di `platformio.ini`.
- **Format video & AI:**
  - Kamera memakai `VGA 640×480 JPEG` dengan `CAMERA_FB_IN_DRAM` (tanpa `PSRAM`, `15 MHz XCLK`) serta fallback otomatis `HVGA`/`CIF`/`QVGA` via chunked HMAC-UDP di atas WireGuard (`wg0`). Jangan mengembalikan ke `CAMERA_FB_IN_PSRAM` (memicu interferensi Wi-Fi pada board target).
  - Backend `server/` memakai OpenCV CPU-only (`YuNet + SFace`); hindari menambah library berat (PyTorch/CUDA/TensorFlow) karena target server memakai CPU dengan RAM terbatas.
- **Kompatibilitas build:** firmware di `src/` harus tetap bisa di-compile menggunakan `secrets.example.h` jika `secrets.h` belum ada.
- **Frontend `web/`:** gunakan HeroUI v3 dan token warna di `web/src/styles/globals.css`. Jangan mengedit isi folder `server/public/` secara manual karena folder tersebut di-generate oleh `npm run build`.

## 4. Setup Lokal & Checklist Wajib Sebelum PR

Pastikan semua komponen yang tersentuh lolos pengecekan berikut sebelum membuka PR:

### A. Frontend (`web/`)
```bash
cd web
npm install
npm run build
```
*(Perintah ini sekaligus menghasilkan bundle statis ke `server/public/` yang dipakai test backend.)*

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
pio run
```
Pastikan `esp32d` dan `esp32cam` sama-sama sukses tanpa error kompilasi sebelum merge.
