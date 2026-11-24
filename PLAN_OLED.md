# PLAN OLED — Rencana Cadangan (`OLED I2C + Keypad Membrane 4×4`)

Dokumen ini menjadi cetak biru teknis untuk branch **`plan-b/oled-keypad`**: opsi cadangan *Smart Door + CCTV* memakai **OLED I2C 4-pin (`128×64`)** dan **Keypad Membrane 4×4 fisik** apabila layar sentuh **`ILI9341 2,4"`** di branch `main` ([PLAN.md](PLAN.md)) belum sempat tiba tepat waktu.

> **Isolasi Branch & Kompatibilitas:**
> - Branch `main` (`ILI9341 2,4"` SPI Touch) **tidak disentuh sama sekali**.
> - Branch `plan-b/oled-keypad` **100% kompatibel** dengan backend `fvault` (`server/`), Telegram Bot, firmware `ESP32-CAM`, dan Web Dashboard (`web/`) tanpa mengubah kontrak topik MQTT (`cctv/door/cmd`, `cctv/door/event`, `cctv/status`, `cctv/config/door_pin`, `cctv/config/tunnel_url`).

---

## 1. Perbandingan Hardware & Keputusan Desain

| Aspek | Rencana Utama (`main`) | Rencana Cadangan (`plan-b/oled-keypad`) |
|---|---|---|
| **Layar** | `ILI9341 2,4"` SPI (`320×240`) + Touch `XPT2046` | **OLED I2C 4-pin (`128×64`)** (`SSD1306` / `SH1106` switchable via flag) |
| **Input Lokal** | Touch screen (`[PIN]`, `[BEL]`, keypad virtual) | **Keypad Membrane Matrix 4×4 fisik** (8 pin, tanpa push-button tambahan) |
| **Indikator & Audio** | `LED Merah (GPIO 26)`, `LED Hijau (GPIO 27)`, `Buzzer Aktif (GPIO 32)` | Identik (`GPIO 26`, `GPIO 27`, `GPIO 32`) |
| **Kamera & Server** | `ESP32-CAM` (`UART2`) + `fvault` (`YuNet + SFace`) + Telegram | Identik 100% |

### Catatan Driver OLED Switchable (`U8g2`)
- Flag tunggal berada di `src/esp32d/oled_ui.h`:
  - `#define OLED_DRIVER_SH1106 0` *(default)* → OLED **0,96" `SSD1306`** (monokrom maupun dual-color kuning-biru).
  - `#define OLED_DRIVER_SH1106 1` → OLED **1,3" `SH1106`**.
- Alamat I2C (`0x3C` / `0x3D`) otomatis dipindai saat `setup()`. Jika OLED belum terpasang atau tidak merespons I2C, `ESP32-D` mencatat warning di Serial Monitor dan tetap berjalan normal dalam mode *headless* (`LED + Buzzer + Keypad + MQTT`).

---

## 2. Tabel Pinout Lengkap `ESP32-D` (Bebas Bentrok 30-Pin & 38-Pin)

> ⚠️ **Periksa Urutan Pin Modul OLED pada Foto:** Modul biru di tanganmu memiliki urutan header kiri-ke-kanan **`1: GND` · `2: VDD` · `3: SCK` · `4: SDA`**. Pastikan kabel `GND` dan `VDD` (`3V3`) tidak tertukar sebelum menyalakan daya!

| Kelompok | Pin `ESP32-D` | Pin Tujuan | Fungsi / Keterangan |
|---|---|---|---|
| **UART2 ↔ CAM (Tetap)** | `GPIO 16` (`RX2`) | `ESP32-CAM GPIO 14` (`TX`) | Terima `CAM_OK:<bytes>` |
| **UART2 ↔ CAM (Tetap)** | `GPIO 17` (`TX2`) | `ESP32-CAM GPIO 15` (`RX`) | Kirim `URL:wg://...` & `FLASH:1/0` |
| **LED Indikator (Tetap)** | `GPIO 26` | `LED Merah` (+) | Terkunci *(seri resistor `220–330 Ω` ke `GND`)* |
| **LED Indikator (Tetap)** | `GPIO 27` | `LED Hijau` (+) | Terbuka / simulasi solenoid *(seri `220–330 Ω` ke `GND`)* |
| **Audio (Tetap)** | `GPIO 32` | `Buzzer Aktif` (+) | Beep tombol, ding-dong bel, konfirmasi, & alarm |
| **OLED I2C** | `GPIO 21` (`SDA`) | `SDA` (pin 4 OLED) | Bus I2C data (`Wire`) |
| **OLED I2C** | `GPIO 22` (`SCL`) | `SCK` (pin 3 OLED) | Bus I2C clock (`Wire`) |
| **Daya OLED** | `3V3` & `GND` | `VDD` (pin 2) & `GND` (pin 1) | Gunakan rel `3V3` agar level logika I2C aman dengan `ESP32-D` |
| **Keypad 4×4 Rows (`R1–R4`)** | `GPIO 13, 14, 25, 33` | Pin baris 1–4 keypad | Scan matrix hi-Z (`INPUT` idle, `OUTPUT LOW` sesaat saat scan) |
| **Keypad 4×4 Cols (`C1–C4`)** | `GPIO 4, 18, 19, 23` | Pin kolom 1–4 keypad | `INPUT_PULLUP` internal (tanpa resistor eksternal) |

> **Aman Strapping & Flash:** Pin `GPIO 4, 13, 14, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33` tidak memakai pin SPI Flash (`GPIO 6–11`) maupun pin *input-only* (`GPIO 34–39`). Pin `GPIO 4` pada `ESP32-D` dipakai sebagai kolom keypad (`INPUT_PULLUP` aman saat boot karena bukan strapping `0/2/12/15`).
> **Catatan Kabel Ribbon Keypad 4×4:** Beberapa batch keypad membrane memiliki urutan konektor 8-pin terbalik (`C4–C1` lalu `R4–R1`). Array `KEYPAD_ROW_PINS` dan `KEYPAD_COL_PINS` ditempatkan paling atas di `src/esp32d/main.cpp` beserta log tombol `[KEY]` (untuk tombol non-digit) agar mudah dicek dan ditukar bila diperlukan.

---

## 3. Pemetaan Tombol Keypad 4×4 & Alur UX OLED `128×64`

### 3.1 Peta Fungsi Tombol
| Tombol | Mode Utama (Wajah Robot) | Mode Input PIN | Saat `UNLOCKED` / `LOCKOUT` |
|---|---|---|---|
| **`0–9`** | Langsung buka layar `PIN_ENTRY` & tambah digit | Tambah digit; saat 6 digit penuh **auto-submit** | Diblokir dengan beep tolak saat `LOCKOUT` |
| **`#`** | Masuk `PIN_ENTRY` (bila belum ada input) / Submit | **OK / Submit PIN** | Diblokir saat `LOCKOUT` |
| **`*`** | — | **Backspace** (hapus 1 digit) | Diblokir saat `LOCKOUT` |
| **`C`** | — | **Clear All** (hapus semua digit) | Diblokir saat `LOCKOUT` |
| **`A`** | **BEL Pintu** (`triggerBell()`, foto + tombol Telegram) | **BEL Pintu** (keluar PIN atau bunyikan bel) | **Tetap aktif saat `LOCKOUT`** agar tamu tetap bisa panggil pemilik |
| **`B`** | Tampilkan **System Info** (`WiFi/MQTT/CAM/NVS/IP`) selama `5 dtk` | Toggle ke **System Info** selama `5 dtk` | Tetap aktif untuk diagnosa cepat |
| **`D`** | Kembali normal | **Batal** input PIN & kembali ke wajah robot | Saat `UNLOCKED`: **Kunci paksa segera** |

### 3.2 Masking PIN & Timeout
- Digit terakhir yang ditekan tampil jelas sekilas selama **`0,5 detik` (`500 ms`)** lalu berubah menjadi `*` pada slot (`* * * _ _ _`), memudahkan cek salah tekan tanpa meninggalkan angka terbaca lama.
- Timeout tanpa ketikan selama **`12 detik`** otomatis mengosongkan buffer PIN dan kembali ke layar wajah robot (`FACE`).
- Nilai digit PIN plaintext **tidak pernah dicetak ke Serial Monitor** (`Serial.printf` hanya mencatat panjang buffer).

### 3.3 Arsitektur Layar OLED Modular (`src/esp32d/oled_ui.h` & `oled_ui.cpp`)
- **Zona Atas `16 px` (`y = 0..15`):** Strip status kiri (`LOCKED` / `OPEN Xs` / `ALARM!` / `LOCKOUT` / `PIN` / `INFO`) + indikator kanan (`W` Wi-Fi, `M` MQTT, `C` CAM) + garis pemisah `y=15` (aman di OLED dual-color kuning-biru maupun monokrom penuh).
- **Zona Utama `48 px` (`y = 16..63`):** Terpisah bersih menjadi tiga renderer:
  1. `drawRobotFace(...)`: 8 state ekspresi (`IDLE` berkedip, `VERIFYING` + progress bar 3 dtk, `UNLOCKED`, `INTRUDER`, `BELL_RINGING`, `ACCESS_DENIED`, `LOCKOUT`, `OFFLINE`). Disiapkan modular untuk diganti sprite/bitmap referensi wajah robot dan simulasi Wokwi pada langkah berikutnya.
  2. `drawPinScreen(...)`: 6 kotak digit PIN + masking 0,5 detik + sisa percobaan / pesan umpan balik + panduan singkat tombol.
  3. `drawInfoScreen(...)`: IP lokal `ESP32-D`, status Wi-Fi/MQTT/CAM/NVS PIN, serta tipe driver (`SSD1306`/`SH1106`) dan alamat I2C terdeteksi.
