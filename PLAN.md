# PLAN — Redesign IoT Smart Door (`Face Recognition + CCTV + Robot Face ILI9341 + Telegram`)

Dokumen ini menjadi cetak biru teknis hasil diskusi desain (`/grilling`, 21 November 2026) untuk mengubah proyek `esp32-cctv` dari kamera *Pan-Tilt* berservo menjadi prototipe **Smart Door + CCTV** dengan **ekspresi wajah robot pada layar sentuh `ILI9341 2,8"`**, indikator kunci fisik, dan notifikasi interaktif **Telegram Bot**.

> **Status Dokumen (Diperbarui 3 Desember 2026):** **Tahap 1, Tahap 2, & Perakitan Casing 3D selesai dan terverifikasi live** (`ILI9341 2,4"` `320×240` **`TFT_ROTATION=3` 180°** + `XPT2046` NVS `tcal3` + `SPI 10 MHz` + wajah robot EVE 2.5D + keypad PIN 6-digit NVS offline, arsitektur **Single-Radio** bebas interferensi RF dengan kontrol bidirectional `ESP32-D ↔ UART ↔ ESP32-CAM ↔ WireGuard UDP ↔ fvault`, `9,4 FPS` `tx_err=0` `inc=0`, auto-wake ARP `cam_lan_ip`, dan notifikasi Telegram anti-spam `14/14` unit test OK). Status sistem aktif & temuan hardware dicatat di [HANDOFF.md](HANDOFF.md).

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

### 2.1 Pembagian Peran Board (Single-Radio Final)
- **`ESP32-CAM` (*Single-Radio Vision & WireGuard Bridge Node*):**
  - Menjadi **satu-satunya radio Wi-Fi 2,4 GHz + WireGuard** (`192.168.100.20` / `wg0 10.8.0.2`) agar **nol interferensi RF jarak dekat** saat kedua board dirapatkan dalam 1 casing 3D-print.
  - Streaming `VGA 640×480 JPEG` (`CAMERA_FB_IN_DRAM x1`, `15 MHz XCLK`, `1280B` chunk, `802.11g` — *ceiling* terukur `9,4 FPS`, `tx_err=0`, `inc=0`).
  - Meneruskan kontrol/status/event/PIN-sync (`EC` HMAC-SHA256 di port UDP `3301`/`3302`) secara dua arah antara `fvault` dan `ESP32-D` lewat `UART1 (GPIO 14/15)` + kontrol `Flash LED (GPIO 4)`.
- **`ESP32-D` (*Offline-First Master Smart Door & UI Controller*):**
  - Radio Wi-Fi & MQTT **dimatikan total** (`RAM 8,6%`, `Flash 31,4%`) — berkomunikasi murni via `UART2 (GPIO 16/17)` ke `ESP32-CAM`.
  - Menjalankan *Door State Machine*, verifikasi PIN 6-digit offline (salted `SHA-256` di NVS), 2 LED + Buzzer Aktif, serta driver layar & sentuh **`ILI9341 + XPT2046`** (`16 MHz` SPI, wajah robot EVE 2.5D `eve_tft_rle.h` + `tft_ui.cpp`).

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
  - `telegram_enabled`, `telegram_bot_token`, `telegram_chat_ids` (list whitelist), `intruder_hold_sec` (`1.8`), `intruder_notify_cooldown_sec` (`30.0`), `device_offline_hold_sec` (`20.0`).
- **Endpoint API baru/refactor (`server/app.py`):**
  - Menghapus kontrol `pan`/`tilt`/`mode` (`AUTO`/`MANUAL`).
  - Menambah/memperbarui: `POST /api/door/unlock`, `POST /api/door/lock`, `POST /api/door/alarm`, `POST /api/door/pin`, `POST /api/door/flash`, `POST /api/telegram/test`, serta memperluas `/api/status` dan `/api/events` (kategori event: `Known`, `Intruder`, `Bell`, `PinOk`, `PinLockout`, `RemoteUnlock`, `DeviceStatus`).

### 5.3 Telegram Bot (`server/telegram_bot.py`)
- Berjalan sebagai background worker **long-polling** (`getUpdates`) di `fvault` — tidak membuka port masuk baru di `ufw`.
- **Keamanan:** Semua pesan dan klik *inline button* diabaikan kecuali `chat_id` terdaftar dalam `telegram_chat_ids`. Perintah `/setpin` tidak pernah dicatat plaintext-nya ke log.
- **5 Event Notifikasi:**
  1. **Bel ditekan:** kirim snapshot kamera terakhir + tombol `[Buka Pintu]` `[Tolak]` (setiap tekan, tanpa cooldown).
  2. **Wajah Intruder:** kirim snapshot + tombol `[Buka Pintu]` `[Bunyikan Alarm]` `[Abaikan]` hanya jika bertahan **`1,8 detik`** berturut-turut (`grace gap 0,5 detik`), **diabaikan saat pintu `UNLOCKED`**, dengan cooldown **`30 detik`**.
  3. **Salah PIN 3× (Lockout):** kirim snapshot + peringatan keamanan + tombol `[Matikan Alarm]` *(salah PIN 1×/2× hanya masuk Log Dashboard)*.
  4. **Akses berhasil:** `Wajah Known` (foto + teks), `PIN Pintu` (teks), atau `Remote Unlock` (teks; saat dipicu dari Telegram sendiri hanya kirim 1 balasan konfirmasi tanpa notif ganda).
  5. **Status perangkat:** *debounce* **`20 detik`** sebelum lapor Offline; pada mode Single-Radio, saat `ESP32-CAM` putus digabung menjadi **1 pesan (`ESP32-CAM & ESP32-D`)** untuk Offline maupun Online *(dan lapor terpisah bila hanya `ESP32-D` yang putus saat `CAM` tetap online)*.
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

### Tahap 2 — Integrasi Layar Sentuh `ILI9341`, Single-Radio & Perakitan Casing (Selesai 3 Desember 2026)
1. Layar `ILI9341 2,4"` (`idD3=0x41009341`, `320×240` Landscape `TFT_ROTATION=3` 180°) + `XPT2046` terverifikasi di `SPI_FREQUENCY=10MHz` / `SPI_TOUCH_FREQUENCY=2MHz` dengan Z pre-check (`getTouchRawZ`), NVS key `tcal3`, dan render top-bar inkremental bebas kedip (`FACE_RENDER_INTERVAL_MS=100`).
2. Renderer wajah robot EVE 2.5D (`src/esp32d/eve_tft_rle.h`, `tft_ui.h`, `tft_ui.cpp`) + keypad PIN 6-digit NVS + tombol `[BEL]` + layar `INFO` aktif dan terverifikasi live.
3. Arsitektur **Single-Radio** (Wi-Fi `ESP32-D` dihapus, relay UDP kontrol `EC` + `UART` + auto-wake ARP `cam_lan_ip`) terverifikasi live di `COM9` + `fvault` (`9,4 FPS`, `tx_err=0`, `inc=0`, `Flash`, `Unlock 5s` + auto-relock).
4. **Catu Daya & Perakitan Casing:** Kedua board dirakit ke casing 3D dengan `ESP32-CAM-MB` baru (`IO14/IO15` disolder di bawah PCB MB, Pin 8 `GND/R` dibiarkan lepas) dan wajib disuplai dari **1 sumber stabil** (powerbank 2-port dengan kabel USB baik; port USB laptop yang tidak stabil terbukti memicu *packet loss* RF).

---

## 7. Status Penyelesaian Item Terparkir
1. **Gaya visual wajah robot & layar `ILI9341 2,4"` (`320×240`):** **Selesai** — memakai gaya *EVE 2.5D* (`eve_tft_rle.h`, `tft_ui.cpp`) dengan `TFT_ROTATION=3` (180°), `SPI 10 MHz`, & `XPT2046 Touch 2 MHz` (`tcal3`).
2. **Kredensial Telegram Bot (`BotFather` token & `chat_id`):** **Selesai & terverifikasi live** di `/home/farrel/iot-cctv/secrets/config.json` pada `fvault` (tetap di luar Git).
3. **Perakitan Casing 3D:** **Selesai** — kedua board terpasang di casing 3D (`SPI 10 MHz`, rotasi layar 180°, dan catu daya stabil via powerbank).
