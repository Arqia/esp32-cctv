# PLAN — Redesign IoT Smart Door (`Face Recognition + CCTV + Robot Face ILI9341 + Telegram`)

Dokumen ini menjadi cetak biru teknis hasil diskusi desain (`/grilling`, 21 November 2026) untuk mengubah proyek `esp32-cctv` dari kamera *Pan-Tilt* berservo menjadi prototipe **Smart Door + CCTV** dengan **ekspresi wajah robot pada layar sentuh `ILI9341 2,8"`**, indikator kunci fisik, dan notifikasi interaktif **Telegram Bot**.

> **Status Dokumen (Diperbarui 21 November 2026):** **Tahap 1 selesai di sisi kode, backend, & UI** (`server/` lulus 9/9 unit test & aktif di `fvault`, `web/` HeroUI v3 + tema kustom lulus 7/7 Playwright E2E & terdeploy di `/home/farrel/iot-cctv/public/`, firmware `esp32cam` & `esp32d` tercompile bersih via PlatformIO). Tinggal pengisian kredensial Telegram di `fvault` (opsional), flash board ke `COM9`/`COM10` saat board terhubung, lalu lanjut **Tahap 2** saat layar sentuh `ILI9341 2,8"` tiba. Status sistem aktif dicatat di [HANDOFF.md](HANDOFF.md).

---

## 1. Ringkasan Keputusan Arsitektur

| Domain | Keputusan Final |
|---|---|
| **Aktuator Servo** | **Dihapus total** (tanpa servo Pan/Tilt, tanpa mode `AUTO`/`MANUAL`, tanpa `computeMotionCentroid` di `ESP32-CAM`). |
| **Kunci Pintu (Prototipe)** | Tanpa solenoid fisik; status kunci ditunjukkan oleh **2 LED indikator** (`Merah` = Terkunci, `Hijau` = Terbuka / simulasi solenoid) + status di layar & Web Dashboard. Pin `LED Hijau` disiapkan agar kelak tinggal diparalel/diganti ke modul Relay 1-channel untuk solenoid 12V. |
| **Audio** | **Buzzer Aktif** (1 nada ON/OFF dengan pola durasi: beep sentuh, pola bel, konfirmasi buka pintu, dan alarm lockout). |
| **Layar Sentuh** | **ILI9341 2,8" SPI (`240×320`) + XPT2046 Resistive Touch** (modul PCB merah 14-pin, orientasi **Landscape `320×240`**, *always-on*). |
| **Transport & Server** | Dipertahankan penuh dari **Cara 2**: `ESP32-CAM` `VGA 640×480 DRAM` (`15 MHz XCLK`) via `WireGuard wg0` (`51820/udp`) + `HMAC-UDP` (`3301/udp`), `EMQX MQTT TLS` (`8883`), CPU-only `YuNet + SFace` (`face_score_threshold = 0.68`) di `fvault`, Web Dashboard privat via `Tailscale` (`100.69.251.58:3300`). |
| **Notifikasi & Kontrol HP** | **Telegram Bot 2 arah** (long-polling dari `fvault`, tanpa webhook/port publik baru), whitelist multi-`chat_id`, tombol inline + perintah teks. |
| **Strategi Repo** | **Refactor total** langsung di repositori `esp32-cctv` (menghapus kode servo/Pan-Tilt di firmware, backend, dan Web UI). |

---

## 2. Arsitektur Perangkat Keras & Rancangan Pinout

### 2.1 Pembagian Peran Board
- **`ESP32-CAM` (*Vision & Flash Node*):**
  - Fokus 100% streaming `VGA 640×480 JPEG` (`CAMERA_FB_IN_DRAM`, `15 MHz XCLK`) via `WireGuard-ESP32` + `WiFiUDP` (`HMAC-SHA256`).
  - `computeMotionCentroid` (`esp_jpg_decode`) dihapus agar DRAM bebas lebih besar (~9,6 KB kembali) dan frame rate `VGA` lebih mulus.
  - `Flash LED (GPIO 4)` dan `UART1 (GPIO 14/15)` dipertahankan untuk kontrol flash & sinkronisasi endpoint `wg://<wan_ip>:51820`.
- **`ESP32-D` (*Master Smart Door & UI Controller*):**
  - Menjalankan *Door State Machine*, verifikasi PIN offline (NVS), kontrol 2 LED + Buzzer Aktif, komunikasi `EMQX MQTT TLS`, `UART2` ke `ESP32-CAM`, serta driver layar & sentuh **`ILI9341 + XPT2046`** (Tahap 2).

### 2.2 Tabel Pinout `ESP32-D` (Bebas Bentrok 30-Pin & 38-Pin)

| Kelompok | Pin `ESP32-D` | Tujuan / Perangkat | Catatan |
|---|---|---|---|
| **UART2 ↔ CAM (Terkunci)** | `GPIO 16` (`RX2`) | `ESP32-CAM GPIO 14` (`TX`) | Terima `CAM_OK` |
| **UART2 ↔ CAM (Terkunci)** | `GPIO 17` (`TX2`) | `ESP32-CAM GPIO 15` (`RX`) | Kirim `URL:wg://...` & `FLASH:1/0` |
| **Indikator Kunci (Tahap 1)** | `GPIO 26` | `LED Merah` (`TERKUNCI`) | Seri resistor `220–330 Ω` ke `GND` |
| **Indikator Kunci (Tahap 1)** | `GPIO 27` | `LED Hijau` (`TERBUKA` / Solenoid) | Seri resistor `220–330 Ω` ke `GND` *(siap diparalel ke Relay 1-ch nanti)* |
| **Audio (Tahap 1)** | `GPIO 32` | `Buzzer Aktif` (`+`) | Jika arus buzzer `> 25 mA`, gunakan driver transistor NPN + resistor basis `1 kΩ` |
| **SPI Layar & Touch (Tahap 2)** | `GPIO 18` | `SCK` + `T_CLK` | Bus VSPI CLK bersama |
| **SPI Layar & Touch (Tahap 2)** | `GPIO 19` | `SDO(MISO)` + `T_DO` | Bus VSPI MISO bersama |
| **SPI Layar & Touch (Tahap 2)** | `GPIO 23` | `SDI(MOSI)` + `T_DIN` | Bus VSPI MOSI bersama |
| **Display Control (Tahap 2)** | `GPIO 5` | `CS` (`ILI9341`) | Chip select display |
| **Display Control (Tahap 2)** | `GPIO 21` | `DC` (`ILI9341`) | Data/Command |
| **Display Control (Tahap 2)** | `GPIO 22` | `RESET` (`ILI9341`) | Reset hardware display |
| **Touch Control (Tahap 2)** | `GPIO 25` | `T_CS` (`XPT2046`) | Chip select touchscreen |
| **Daya & Backlight Layar** | `3V3` / `5V` & `GND` | `VCC`, `LED`, `GND` | `LED` ke `3V3` (*always-on*). Cek jumper `J1` & regulator 3,3V di PCB saat barang tiba sebelum menghubungkan `VCC`. |

> Seluruh pin di atas aman (tidak memakai pin SPI Flash `GPIO 6–11`, bukan pin *input-only* `GPIO 34–39`, dan menghindari konflik *strapping* `GPIO 0, 2, 12, 15`).

---

## 3. Aturan Akses Pintu, PIN, Buzzer & State Machine

### 3.1 Kebijakan Akses Multi-Jalur
1. **Wajah Terdaftar (`Known` Auto-Unlock):**
   - Server `fvault` melacak durasi kemunculan wajah `Known` yang sama secara konsisten selama **`3,0 detik`** berturut-turut (dengan toleransi *dropout* singkat `<= 0,5 detik` agar 1–2 frame blur tidak me-reset progres).
   - Selama 0–3 detik, `fvault` mengirim progres verifikasi ke `ESP32-D` untuk ditampilkan di layar robot.
   - Setelah mencapai `3,0 detik`, `fvault` mengirim perintah buka pintu ke `ESP32-D` -> pintu **terbuka `5 detik`** -> **auto-relock** + **jeda *re-trigger* `10 detik`** untuk wajah yang sama agar tidak membuka berulang saat pemilik masih di depan kamera.
2. **PIN Pintu (`6 digit`) di Keypad Layar Sentuh:**
   - Terpisah dari PIN login Web Dashboard (`dashboard_pin`).
   - Dapat diubah dari Web Dashboard atau Telegram (`/setpin <6-digit>`).
   - Disimpan dalam bentuk **salted `SHA-256` hash** di `fvault` dan disinkronkan via MQTT retained ke **NVS `ESP32-D`** sehingga pintu **tetap bisa dibuka secara offline** lewat keypad jika Wi-Fi atau `fvault` sedang mati.
   - Salah PIN **`3×` berturut-turut** -> **lockout `30 detik`** + alarm buzzer aktif otomatis + event `pin_lockout` ke `fvault` (notifikasi foto Telegram).
3. **Remote Unlock & Lock:**
   - Pemilik dapat membuka (`5 detik` auto-relock) atau mengunci paksa kapan saja melalui Web Dashboard maupun Telegram Bot.

### 3.2 Aturan Pola Buzzer Aktif (ON/OFF)
- **Beep sentuh tombol PIN / UI:** 1× pulsa singkat (`35 ms`).
- **Tombol `[BEL]` ditekan:** pola *ding-dong* sederhana (mis. `120 ms ON`, `80 ms OFF`, `220 ms ON`).
- **Pintu Terbuka (`UNLOCKED`):** 2× beep konfirmasi (`70 ms ON`, `60 ms OFF`, `70 ms ON`).
- **Salah PIN (`1×` / `2×`) atau Akses Ditolak:** 1× beep panjang rendah (`350 ms`).
- **Alarm Otomatis (Salah PIN `3×` / Lockout):** pola sirine berulang (`200 ms ON / 150 ms OFF`) selama masa lockout atau hingga dimatikan dari Web/Telegram.
- **Intruder terdeteksi kamera:** buzzer **tetap diam** (hanya ekspresi marah/curiga di layar + foto Telegram). Alarm hanya berbunyi bila pemilik menekan **`[Bunyikan Alarm]`** di Telegram atau Web Dashboard (dengan batas aman auto-stop `30 detik`).

### 3.3 Diagram State Pintu & Ekspresi Robot (`ESP32-D`)

```mermaid
stateDiagram-v2
    [*] --> IDLE
    IDLE --> VERIFYING : "Wajah Known terdeteksi (0..3s)"
    VERIFYING --> IDLE : "Wajah hilang > 0.5s"
    VERIFYING --> UNLOCKED : "Known konsisten 3s"
    IDLE --> INTRUDER : "Wajah tidak dikenal"
    INTRUDER --> IDLE : "Tidak ada wajah > 3s"
    IDLE --> BELL_RINGING : "Tombol [BEL] ditekan"
    BELL_RINGING --> UNLOCKED : "Pemilik klik [Buka Pintu]"
    BELL_RINGING --> ACCESS_DENIED : "Pemilik klik [Tolak]"
    BELL_RINGING --> IDLE : "Timeout 15s"
    ACCESS_DENIED --> IDLE : "Setelah 5s"
    IDLE --> PIN_ENTRY : "Tombol [PIN] ditekan"
    PIN_ENTRY --> UNLOCKED : "PIN 6 digit cocok"
    PIN_ENTRY --> LOCKOUT : "Salah PIN 3x"
    PIN_ENTRY --> IDLE : "Batal / idle 15s"
    LOCKOUT --> IDLE : "Countdown 30s selesai"
    UNLOCKED --> IDLE : "Auto-relock 5s / Kunci Paksa"
```

---

## 4. Rancangan Layar Sentuh `ILI9341` (`320×240` Landscape)

- **Layar Utama (Home — Robot Face):**
  - **Area atas (~75%, `320×176 px`):** Wajah robot animasi (berkedip alami saat `IDLE`, mata fokus + *progress bar* 3 detik + nama saat `VERIFYING`, ekspresi senang + `"TERBUKA (5s)"` saat `UNLOCKED`, ekspresi curiga/marah saat `INTRUDER`, ekspresi berbinar saat `BELL_RINGING`, ekspresi sedih/tolak saat `ACCESS_DENIED`, ekspresi X merah + hitung mundur saat `LOCKOUT`, ekspresi mengantuk saat `OFFLINE`).
  - **Strip status atas (`y=0..24`):** Badge status kunci (`TERKUNCI` merah / `TERBUKA` hijau) + indikator Wi-Fi/MQTT.
  - **Area bawah (`y=180..236`):** 2 tombol sentuh besar berjarak aman agar nyaman ditekan jari di layar resistive: **`[ PIN ]`** dan **`[ BEL ]`**.
- **Layar Keypad (`PIN_ENTRY`):**
  - Header kotak 6 titik PIN (`* * * _ _ _`) + sisa percobaan.
  - Grid tombol numerik `3×4` besar (`1–9`, `CLR`, `0`, `OK`) + tombol `Batal` (otomatis kembali ke wajah robot setelah `15 detik` tanpa sentuhan).
- **Kalibrasi Sentuh `XPT2046`:** Rutin kalibrasi 4 sudut sekali-jalan yang hasilnya disimpan di NVS `ESP32-D` (dapat dipicu ulang via serial/MQTT bila perlu).

---

## 5. Kontrak Protokol MQTT, Backend API & Telegram Bot

### 5.1 Topik MQTT (`prefix = cctv`)
- `cctv/config/tunnel_url` *(retained, server → `ESP32-D` → `ESP32-CAM`)*: `wg://<wan_ip>:51820` (dipertahankan).
- `cctv/config/door_pin` *(retained, server → `ESP32-D`)*: `{"salt": "<hex>", "hash": "<sha256_hex>"}` untuk sinkronisasi PIN offline ke NVS tanpa mengekspos plaintext PIN.
- `cctv/door/cmd` *(server → `ESP32-D`)*:
  - `{"action": "unlock", "source": "face"|"web"|"telegram", "label": "Farrel", "durationSec": 5}`
  - `{"action": "lock"}`
  - `{"action": "deny", "reason": "Ditolak pemilik"}`
  - `{"action": "alarm", "enabled": true|false}`
  - `{"action": "flash", "enabled": true|false}`
  - `{"action": "face_state", "state": "idle"|"verifying"|"known"|"intruder", "label": "...", "progressPct": 0..100}`
- `cctv/door/event` *(`ESP32-D` → server)*:
  - `{"event": "bell"|"pin_ok"|"pin_fail"|"pin_lockout"|"unlocked"|"locked", "attemptsLeft": 2, "source": "pin"|"face"|"remote"}`
- `cctv/status` *(`ESP32-D` → server, berkala & saat berubah)*:
  - `{"locked": true, "unlockRemainingSec": 0, "alarm": false, "lockoutSec": 0, "expression": "IDLE", "flash": false, "offlinePinReady": true}`

### 5.2 Backend `fvault` (`server/`) & Database (`cctv.db`)
- **Konfigurasi baru di `secrets/config.json` & `server/config.py`:**
  - `door_pin` (default awal terpisah dari `dashboard_pin`, disimpan sebagai hash di DB/config).
  - `face_unlock_hold_sec` (`3.0`), `face_unlock_grace_sec` (`0.5`), `door_unlock_duration_sec` (`5`), `face_retrigger_cooldown_sec` (`10.0`).
  - `telegram_enabled`, `telegram_bot_token`, `telegram_chat_ids` (list whitelist), `intruder_notify_cooldown_sec` (`30.0`).
- **Endpoint API baru/refactor (`server/app.py`):**
  - Menghapus kontrol `pan`/`tilt`/`mode` (`AUTO`/`MANUAL`).
  - Menambah/memperbarui: `POST /api/door/unlock`, `POST /api/door/lock`, `POST /api/door/alarm`, `POST /api/door/pin`, `POST /api/door/flash`, `POST /api/telegram/test`, serta memperluas `/api/status` dan `/api/events` (kategori event: `Known`, `Intruder`, `Bell`, `PinOk`, `PinLockout`, `RemoteUnlock`, `DeviceStatus`).

### 5.3 Telegram Bot (`server/telegram_bot.py`)
- Berjalan sebagai background worker **long-polling** (`getUpdates`) di `fvault` — tidak membuka port masuk baru di `ufw`.
- **Keamanan:** Semua pesan dan klik *inline button* diabaikan kecuali `chat_id` terdaftar dalam `telegram_chat_ids`. Perintah `/setpin` tidak pernah dicatat plaintext-nya ke log.
- **5 Event Notifikasi:**
  1. **Bel ditekan:** kirim snapshot kamera terakhir + tombol `[Buka Pintu]` `[Tolak]`.
  2. **Wajah Intruder:** kirim snapshot + tombol `[Buka Pintu]` `[Bunyikan Alarm]` `[Abaikan]` *(cooldown `30 detik`)*.
  3. **Salah PIN 3× (Lockout):** kirim snapshot + peringatan keamanan.
  4. **Akses berhasil:** kirim ringkasan teks singkat (`Wajah: <Nama>`, `PIN Pintu`, atau `Remote Unlock`).
  5. **Status perangkat:** notifikasi saat `ESP32-CAM` atau `ESP32-D` terputus (`offline`) maupun tersambung kembali (`online`).
- **Perintah Teks:** `/status`, `/snapshot`, `/unlock`, `/alarm`, `/setpin <6-digit>`.

### 5.4 Refactor Web Dashboard (`web/`)
- Mempertahankan: PIN Gate 6 digit, Live CCTV `VGA` (`/api/stream`), *Face Enrollment* (`EnrollModal`), dan tabel Log Event + preview snapshot.
- Mengganti panel Pan-Tilt/Servo menjadi **Panel Smart Door**:
  - Indikator besar status pintu (`TERKUNCI` / `TERBUKA` + countdown), ekspresi robot aktif, dan status alarm/lockout.
  - Tombol aksi cepat: **`Buka Pintu (5 dtk)`**, **`Kunci Paksa`**, **`Alarm On/Off`**, **`Flash LED`**.
  - Pengaturan **Ubah PIN Pintu (6 digit)** + tombol **Tes Notifikasi Telegram**.

---

## 6. Rencana Eksekusi Bertahap

### Tahap 1 — Software, Backend, Telegram, Dashboard & Hardware Meja (`LED + Buzzer`)
1. Refactor `server/` (`config.py`, `db.py`, `mqtt_bridge.py`, `app.py`, tambah `telegram_bot.py`) + unit test lengkap (verifikasi 3 detik wajah + grace 0,5 detik, lockout/PIN hash, webhook/polling Telegram mock, event logging).
2. Refactor `web/` (hapus Pan-Tilt, bangun panel Smart Door + ubah PIN + tes Telegram) -> `npm run build` -> deploy ke `fvault`.
3. Refactor `src/esp32cam/main.cpp`: hapus `computeMotionCentroid` & `esp_jpg_decode`, pertahankan `VGA 640×480 DRAM` + `WireGuard` + `Flash` + `URL:`.
4. Refactor `src/esp32d/main.cpp`: hapus servo PWM, implementasikan *Door State Machine*, driver **2 LED (`GPIO 26/27`)**, **Buzzer Aktif (`GPIO 32`)**, penyimpanan hash PIN di **NVS**, serta jembatan MQTT/UART baru.
5. Uji live di `COM9`, `COM10`, `fvault`, Web Dashboard, dan Telegram Bot.

### Tahap 2 — Integrasi Layar Sentuh `ILI9341 2,8"` (Setelah Paket Tiba)
1. Cek fisik PCB layar (konfirmasi chipset `ILI9341` + `XPT2046`, pin header 14-pin, jumper `J1` 3,3V/5V).
2. Wiring ke pin VSPI `ESP32-D` sesuai Tabel 2.2.
3. Kunci pilihan **gaya visual wajah robot**, pasang library `TFT_eSPI`, jalankan kalibrasi `XPT2046`, dan aktifkan renderer wajah robot + keypad 6-digit + tombol `[BEL]`.
4. Perbarui [HANDOFF.md](HANDOFF.md), [CONTRIBUTING.md](CONTRIBUTING.md), dan [HOME_SERVER.md](HOME_SERVER.md) setelah seluruh fitur live terverifikasi.

---

## 7. Item Terparkir (Menunggu Konfirmasi / Kedatangan Barang)
1. **Gaya visual wajah robot** di layar `320×240` (opsi: *Cyber-Minimalis ala Vector/EMO*, *Cute Robot dengan mulut*, atau *Retro Pixel*) — diputuskan sebelum implementasi renderer layar pada Tahap 2.
2. **Verifikasi fisik modul `ILI9341 2,8" Touch`** saat diterima (pin header tersolder/belum, konfirmasi chipset bukan pengganti seperti `ST7789V`, dan tegangan `VCC` 3,3V/5V).
3. **Kredensial Telegram Bot (`BotFather` token & `chat_id`)** — diisi langsung ke `/home/farrel/iot-cctv/secrets/config.json` saat aktivasi Tahap 1 di `fvault` (tidak pernah masuk Git).
