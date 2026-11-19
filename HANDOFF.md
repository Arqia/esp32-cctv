# HANDOFF — Proyek Tugas Akhir IoT Smart CCTV (`ESP32-CAM` + `ESP32-D` + `fvault`)

Dokumen ini berisi rangkuman lengkap keputusan arsitektur perangkat keras, firmware mikrokontroler, integrasi server `fvault`, progres *onboarding* perangkat yang sudah lolos uji, serta panduan langkah perakitan dan pengujian lanjutan.

- **Konteks Proyek:** Tugas Akhir Mata Kuliah Mikroprosesor dan Mikrokontroler (Penekanan pada IoT, *Edge-to-Server Computer Vision*, dan Kendali Aktuator).
- **Status Saat Ini:** Tahap A (Onboarding + `UART`), Tahap B (Firmware Stage 1, Backend `fvault`, Web Dashboard HeroUI v3), dan **Migrasi Transport Cara 2 (`WireGuard wg0 + chunked HMAC-UDP VGA 640×480 DRAM` + Dashboard Tailscale)** sudah terverifikasi live di LAN maupun WAN (hotspot seluler via `IPv4 Port Mapping 51820/udp`).

---

## 1. Keputusan Arsitektur Perangkat Keras & Firmware (Terkunci)

### 1.1 Topologi Perangkat Keras (2 Board + Full 5V)
Sistem menggunakan arsitektur **2 mikrokontroler terpisah** untuk memisahkan beban akuisisi citra (*Edge Vision*) dari kendali aktuator dan telemetri IoT:

| Komponen | Peran Utama | Catatan Teknis |
|---|---|---|
| **Board 1: AI-Thinker ESP32-CAM** | *Vision Node* (Kamera OV2640 + *Stage 1 Tracking*) | Dipasang di atas *bracket* motor servo *Pan-Tilt*. Diflash menggunakan shield **ESP32-CAM-MB / FTDI**. Slot MicroSD **dinonaktifkan** agar `GPIO 4` (Flash LED) dan `GPIO 14/15` (`UART1`) bebas bentrok. |
| **Board 2: ESP32-D (`ESP32-WROOM-32D` DevKit)** | *Master IoT & Actuator Controller* | Mengendalikan 2 motor servo *Pan-Tilt* (16-bit hardware PWM `LEDC`) dan menangani komunikasi dua arah via MQTT TLS dengan server `fvault`. |
| **Jalur Antar-Board** | Kabel Serial `UART` Langsung + Daya | 4 kabel dari ESP32-D (`UART2`) ke ESP32-CAM (`UART1`): `TX2`/`RX2` silang, `5V`, dan `GND`. Latensi pengiriman koordinat $< 2\text{ ms}$ dan kebal interferensi Wi-Fi. |
| **Aktuator Fisik** | 2x Motor Servo (*Pan & Tilt*) + Flash LED (`GPIO 4`) | **Tanpa Solenoid Door Lock & Tanpa Buzzer/OLED Tambahan** (seluruh status verifikasi akses ditampilkan di Web Dashboard). |
| **Catu Daya** | 1x Adaptor Eksternal $5\text{V}$ ($2\text{A}\text{--}3\text{A}$) | Menyuplai rel $5\text{V}$ untuk servo, ESP32-D (`VIN`/`5V`), dan ESP32-CAM (`5V`) secara paralel dengan **Common `GND`** guna mencegah *brownout reset*. |

### 1.2 Tabel Pinout & Wiring Lengkap

| Sumber (ESP32-D / Adaptor $5\text{V}$) | Pin ESP32-D | Tujuan (ESP32-CAM / Servo) | Pin Tujuan | Fungsi |
|---|---|---|---|---|
| **ESP32-D `UART2 TX`** | `GPIO 17` (`TX2`) | **ESP32-CAM `UART1 RX`** | `GPIO 15` | Kirim update endpoint WireGuard (`wg://<wan_ip>:51820`) & perintah Flash LED (`GPIO 4`) ke ESP32-CAM |
| **ESP32-D `UART2 RX`** | `GPIO 16` (`RX2`) | **ESP32-CAM `UART1 TX`** | `GPIO 14` | Terima deviasi koordinat gerakan `(dx, dy)` / heartbeat `CAM_OK` dari ESP32-CAM |
| **ESP32-D PWM Channel 0** | `GPIO 18` | **Servo Pan (Horizontal)** | Kabel Sinyal (Oranye/Kuning) | Sinyal PWM $50\text{ Hz}$ (batas mekanik aman $20^\circ\text{--}160^\circ$) |
| **ESP32-D PWM Channel 1** | `GPIO 19` | **Servo Tilt (Vertikal)** | Kabel Sinyal (Oranye/Kuning) | Sinyal PWM $50\text{ Hz}$ (batas mekanik aman $35^\circ\text{--}135^\circ$) |
| **ESP32-CAM Internal** | — | **Built-in Flash LED** | `GPIO 4` | Penerangan tambahan kamera (dikontrol otomatis/manual) |
| **Rel Positif Adaptor $5\text{V}$** | `VIN` / `5V` | **ESP32-CAM + 2x Servo** | `5V` & `VCC` Servo (Merah) | Suplai daya utama $5\text{V}$ paralel *(cabut jalur `+5V` adaptor pada board yang sedang dicolok USB laptop)* |
| **Rel Negatif Adaptor (`GND`)** | `GND` | **ESP32-CAM + 2x Servo** | `GND` (Cokelat/Hitam) | **Wajib Common Ground** seluruh komponen |

> **Catatan Pin Aman ESP32-D:** Pin `GPIO 16, 17, 18, 19` bebas dari pin *strapping* (`GPIO 0, 2, 12, 15`), bebas dari SPI Flash internal (`GPIO 6–11`), dan bukan pin *input-only* (`GPIO 34–39`).

### 1.3 Pembagian Tugas Computer Vision & Redaman Servo
1. **Format Kamera & Buffer DRAM:** Sensor OV2640 memakai `JPEG` **`VGA (640×480)`** dengan **`CAMERA_FB_IN_DRAM`** (`fb_count = 1`, `xclk_freq_hz = 15000000`, `jpeg_quality = 20`) dan fallback otomatis (`HVGA 480×320 -> CIF 400×296 -> QVGA 320×240`) bila DRAM gagal dialokasikan. `CAMERA_FB_IN_PSRAM` tidak dipakai karena memicu *packet loss* Wi-Fi tinggi pada board target.
2. **Stage 1 — *Edge Motion Centroid* (Di ESP32-CAM):**
   - Mengekstrak *downscaled grayscale* (`JPG_SCALE_8X`, grid dinamis hingga $80\times60$ untuk `VGA`) untuk menghitung perubahan piksel (*Frame Differencing / Motion Centroid*) pada $\sim 9{,}4\text{ FPS}$.
   - Mengirimkan deviasi titik tengah objek bergerak `(dx, dy)` via kabel UART ke ESP32-D.
3. **Proteksi Osilasi Kamera (*Self-Motion Blanking*) & Batas Mekanik (Di ESP32-D):**
   - **Deadzone Tengah $\pm 15\%$:** Servo tidak bergerak jika objek sudah berada di area tengah frame.
   - **Settling Cooldown $\sim 200\text{ ms}$:** Setiap kali servo bergerak, pergeseran latar belakang selama $200\text{ ms}$ diabaikan agar gerakan kamera sendiri tidak memicu *infinite loop* deteksi gerakan.
   - **Batas Sudut Mekanik:** Pan dikunci pada **$20^\circ\text{--}160^\circ$** dan Tilt pada **$35^\circ\text{--}135^\circ$** agar kabel ESP32-CAM tidak tertarik dan servo tidak mengalami *stall current*.
4. **Stage 2 — *Face Detection & Recognition* (Di Home Server `fvault`):**
   - Server menerima *stream* `JPEG` UDP dari ESP32-CAM dan menjalankan deteksi (**YuNet**, `face_score_threshold = 0.68`) + pengenalan wajah (**SFace** asinkron di *worker pool* dengan *track cache* `0,45 detik` / `65 px`) serta penulisan snapshot SQLite WAL asinkron guna mencegah *stutter* frame.

### 1.4 Toolchain & Manajemen Jaringan Firmware
- **Toolchain Monorepo PlatformIO (`platformio.ini`):** Menggunakan `platform = espressif32@^6.9.0` (`6.13.0`), `framework = arduino`, dengan 2 environment (`[env:esp32d]` dan `[env:esp32cam]`), `upload_speed = 460800`, `monitor_speed = 115200`, serta `monitor_dtr = 0` dan `monitor_rts = 0`.
- **Multi-WiFi Otomatis (`WiFiMulti`):** Menyimpan daftar SSID Wi-Fi Kos dan Hotspot HP/Kampus sekaligus di dalam `include/secrets.h` (di-`.gitignore`) sehingga board otomatis berpindah jaringan tanpa *flash* ulang.
- **Auto-Discovery Endpoint WireGuard (`wg://<wan_ip>:51820`):**
  - Saat startup di `fvault`, server mendeteksi IP WAN aktif (STUN) lalu mem-publish `wg://<wan_ip>:51820` sebagai **MQTT Retained Message**.
  - **ESP32-D** meneruskan update tersebut lewat `UART2` (`GPIO 17` $\rightarrow$ `GPIO 15`) ke **ESP32-CAM**, sehingga bila IP WAN ISP berubah, `ESP32-CAM` tetap bisa handshake tanpa *flash* ulang.
  - Saat berada di subnet LAN rumah, `ESP32-CAM` mencoba endpoint LAN (`192.168.100.16`) lebih dulu dengan *auto-failover* 15 detik ke endpoint WAN (`IPv4 Port Mapping`).

---

## 2. Spesifikasi Integrasi dengan Home Server `fvault`

Mengacu pada dokumen infrastruktur [HOME_SERVER.md](HOME_SERVER.md):

### 2.1 Stack CV CPU-Only (Tanpa MX130)
- **Aturan Host:** `HOME_SERVER.md` melarang penggunaan GPU NVIDIA MX130 untuk *inference* dan membatasi RAM ketat (total RAM host $4\text{ GB}$ dengan `earlyoom` aktif di sisa $8\%$ / $4\%$).
- **Solusi Stack CV di `fvault`:**
  - **Python 3.13 (`venv`)** dengan `opencv-python-headless`.
  - Model ONNX bawaan OpenCV: `cv2.FaceDetectorYN` (**YuNet**) + `cv2.FaceRecognizerSF` (**SFace**) berjalan murni di atas **CPU Intel i5-8250U** pada setiap frame penuh ($12\text{--}15\text{ FPS}$, waktu inferensi $\sim 15\text{--}25\text{ ms}$/frame, RAM $\sim 150\text{--}220\text{ MB}$).
  - **Live Face Enrollment:** Pendaftaran wajah *Known* dilakukan dari Web Dashboard (ambil *snapshot* kamera / unggah foto + nama) ke `/home/farrel/iot-cctv/data/faces/`.

### 2.2 Topologi Komunikasi Jaringan & Service
- **Telemetri & Kendali (`ESP32-D` $\leftrightarrow$ `fvault`):** **Private Cloud MQTT Gratis (EMQX Serverless / HiveMQ Cloud)** dengan Username & Password TLS (`8883`).
- **Stream Video (`ESP32-CAM` $\rightarrow$ `fvault`):** **Chunked HMAC-UDP (`<=1280 B` per paket, port `3301/udp`) lewat WireGuard `wg0` (`51820/udp`, tunnel `10.8.0.2/32 -> 10.8.0.1/24`)** — menghilangkan hambatan `TCP_SND_BUF = 5744 B` pada WebSocket TCP. (`/ws/cam` tetap dipertahankan sebagai jalur kompatibilitas internal.)
- **Web Dashboard (`acer` / HP $\rightarrow$ `fvault`):** Diakses privat lewat **Tailscale (`100.69.251.58:3300`)** tanpa Cloudflare Quick Tunnel (`enable_tunnel: false`), dibatasi di `ufw` hanya untuk IP Tailscale pribadi.
- **Lokasi & Service di `fvault`:** `/home/farrel/iot-cctv/`, database SQLite `/home/farrel/iot-cctv/data/cctv.db`, user service `iot-cctv.service` (`MemoryHigh=512M`, `MemoryMax=768M`) & system service `wg-quick@wg0`.

---

## 3. Log Progres & Panduan Langkah Perakitan / Pengujian

### 3.1 Yang Sudah Selesai & Terverifikasi
- **Struktur Proyek PlatformIO:**
  - `platformio.ini` — konfigurasi `[env:esp32d]` (`COM9`) dan `[env:esp32cam]` (`COM10`).
  - `src/esp32cam/main.cpp` — firmware *onboarding* tes kamera OV2640 (`JPEG` QVGA $320 \times 240$), PSRAM check, blink Flash LED (`GPIO 4`), serta kirim heartbeat `CAM_OK:<bytes>` dan terima `FLASH:1` / `FLASH:0` via `UART1` (`GPIO 14/15`).
  - `src/esp32d/main.cpp` — firmware *onboarding* PWM servo `LEDC` $50\text{ Hz}$ (`GPIO 18/19`), otomatis *centering* $90^\circ$ saat boot, perintah serial (`c`, `s`, `p<deg>`, `t<deg>`, `f1`, `f0`), serta *bridge* debug `UART2` (`GPIO 16/17`).
  - `.gitignore` — mengabaikan `.pio/`, `.vscode/`, dan `include/secrets.h`.
- **Tes Board 1 (`ESP32-CAM` di `COM10` — `USB-SERIAL CH340`, `1A86:7523`):**
  - Chip `ESP32-D0WD-V3 (rev v3.1)`, MAC `44:1d:64:f3:e8:6c` lolos upload & tes boot: `[CAM] PSRAM=ADA`, `[CAM] Init OK`, `[CAM] Frame OK: 6738 bytes (320x240 JPEG)`.
  - *(Catatan: satu unit lain `ESP32-D0WDQ6` MAC `f8:b3:b7:a6:f1:28` sebelumnya gagal probe `0x105`; pastikan memakai unit `44:1d:64:f3:e8:6c` yang sudah teruji).*
- **Tes Board 2 (`ESP32-D` di `COM9` — `USB Serial Device`, `1A86:55D4`):**
  - Chip `ESP32-D0WD-V3 (rev v3.1)`, MAC `ec:e3:34:21:4c:7c` lolos upload & tes serial (`[SERVO] Pan=90 deg | Tilt=90 deg`).
  - Catatan penting chip `1A86:55D4`: `monitor_dtr = 0` dan `monitor_rts = 0` wajib dipertahankan di `platformio.ini` agar Serial Monitor tidak menahan pin reset ESP32-D.
- **Tes Integrasi `UART` Antar-Board (`ESP32-D` $\leftrightarrow$ `ESP32-CAM`) — LOLOS UJI:**
  - Wiring 4 kabel (`GPIO 17->15`, `GPIO 16<-14`, `GND<->GND`, `5V<->5V` untuk tes UART awal) berhasil diuji langsung via `COM9`.
  - Arah `CAM -> ESP32-D`: `[UART2 RX <- CAM] CAM_OK:4082` masuk stabil setiap 2 detik tanpa *brownout*.
  - Arah `ESP32-D -> CAM`: Perintah `f1`/`f0` (`FLASH:1` / `FLASH:0`) berhasil menyalakan dan mematikan Flash LED ESP32-CAM secara visual.

### 3.2 Langkah Berikutnya (Servo Di-skip Sementara)

> **Catatan:** Melewati tahap servo **tidak menghalangi** pengembangan Wi-Fi, *streaming* kamera ke `fvault`, maupun deteksi/pengenalan wajah. Pin `GPIO 18` dan `GPIO 19` pada ESP32-D aman dibiarkan terbuka (*unconnected*) sampai servo siap dipasang. *(Saat mengaktifkan Wi-Fi/streaming nanti, pindahkan suplai `5V` ESP32-CAM ke adaptor eksternal $5\text{V}$ ($2\text{A}\text{--}3\text{A}$) agar terhindar dari `brownout reset`)*

#### Tahap B: Implementasi Software/CV, Web Dashboard, Cara 2 (`WireGuard + UDP`), & Deploy `fvault` — **SELESAI & TERVERIFIKASI LIVE**
1. **Firmware Stage 1 & Konektivitas (`esp32cam` & `esp32d`):**
   - `include/secrets.example.h` (template Wi-Fi + MQTT TLS + token kamera + WireGuard key/endpoint/port) — salin ke `include/secrets.h` (di-`.gitignore`).
   - `src/esp32cam/main.cpp`: `VGA 640×480` (`CAMERA_FB_IN_DRAM`, `15 MHz XCLK`, fallback otomatis ke `HVGA`/`CIF`/`QVGA`), *Stage 1 Motion Centroid* via `esp_jpg_decode` (`JPG_SCALE_8X`, grid hingga $80\times60$), `WiFiMulti`, klien `WireGuard-ESP32` (`wg0`) + pengirim chunked `WiFiUDP` bertag `HMAC-SHA256`, kontrol Flash (`GPIO 4`), dan update endpoint `URL:` via `UART1`.
   - `src/esp32d/main.cpp`: `WiFiMulti`, MQTT TLS (`PubSubClient`), state machine `AUTO`/`MANUAL` (*deadzone* $\pm 15\%$, *settling cooldown* $200\text{ ms}$, *timeout* $30\text{ dtk}$), serta penerus `URL:` ke ESP32-CAM via `UART2`.
2. **Backend & Deploy `fvault` (`/home/farrel/iot-cctv/` — Terverifikasi Langsung via SSH):**
   - Seluruh file `server/`, build statis UI `public/`, `~/.config/systemd/user/iot-cctv.service`, dan `/etc/wireguard/wg0.conf` (`wg-quick@wg0`) sudah aktif di `fvault`.
   - `.venv` Python 3.13.5 (`--without-pip` + `get-pip.py`) dan model ONNX `YuNet` (`228K`) + `SFace` (`37M`) sudah terpasang (`cloudflared` dinonaktifkan dengan `enable_tunnel: false`).
   - Uji terukur di `fvault`: `6/6` unittest lolos (`0.292s`), stream `VGA` LAN via `wg0` stabil di **`9,4 FPS drop=0 infer_ms=~30 ms`**, serta uji WAN hotspot seluler lewat `IPv4 Port Mapping 51820/udp` tembus di **`5,2–7,8 FPS drop=0`**.
3. **Frontend Web Dashboard (`web/` $\rightarrow$ static build di `server/public/` & `/home/farrel/iot-cctv/public/`):**
   - Dibangun dengan **React 19 + Vite + Tailwind CSS v4 + HeroUI v3 (`@heroui/react`, `@heroui/styles`) + font `Inter Variable`** serta token Light/Dark `oklch` custom pada `web/src/styles/globals.css`.
   - Fitur: PIN Lock 6-digit (`InputOTP`), Live MJPEG stream + alert status verifikasi (`Known`/`Intruder`), kendali `AUTO`/`MANUAL` + D-Pad Pan-Tilt + Flash LED, Log Deteksi (`Table` + modal preview snapshot), dan *Live Face Enrollment*.

**Langkah Aktivasi Akhir (Tinggal Isi Kredensial & Start):**
1. Buat akun **EMQX Serverless / HiveMQ Cloud** (TLS port `8883`), isi `include/secrets.h` di laptop (`WIFI_LIST`, `SECRET_MQTT_*`, `SECRET_CAM_TOKEN`), lalu flash ulang `esp32cam` (`COM10`) dan `esp32d` (`COM9`).
2. Di `fvault`, buat `/home/farrel/iot-cctv/secrets/config.json` (`chmod 600`) mengacu pada `/home/farrel/iot-cctv/server/secrets.example.json` (isi `dashboard_pin`, `cam_token` sama dengan `SECRET_CAM_TOKEN`, dan kredensial MQTT), lalu jalankan:
   `systemctl --user daemon-reload && systemctl --user enable --now iot-cctv.service`
3. Pindahkan catu daya `5V` ESP32-CAM ke adaptor eksternal $5\text{V}$ ($2\text{A}\text{--}3\text{A}$) dengan **Common Ground** sebelum menguji *streaming* Wi-Fi penuh.

#### Tahap C: Kalibrasi Tengah Servo ($90^\circ$) & Rakit Bracket Pan-Tilt *(Dilakukan Saat Servo Sudah Siap)*
> ⚠️ **Jangan pasang *horn* / *bracket* kamera ke poros servo sebelum langkah 1–2 selesai.** Saat ESP32-D masih tercolok USB laptop, **jangan** menyambungkan kabel `+5V` adaptor ke pin `5V`/`VIN` ESP32-D (cukup satukan **`GND`** saja).

1. Dalam kondisi adaptor mati/belum dicolok, sambungkan:
   - Adaptor `+5V` $\rightarrow$ kabel merah (`VCC`) Servo Pan & Servo Tilt (serta `5V` ESP32-CAM jika sudah terpasang di bracket).
   - Adaptor `GND` $\rightarrow$ kabel hitam/cokelat (`GND`) Servo Pan & Servo Tilt $\rightarrow$ pin **`GND` ESP32-D** (**Common Ground**).
   - Kabel sinyal Servo **Pan** (oranye/kuning) $\rightarrow$ **`GPIO 18`** ESP32-D.
   - Kabel sinyal Servo **Tilt** (oranye/kuning) $\rightarrow$ **`GPIO 19`** ESP32-D.
2. Nyalakan adaptor $5\text{V}$, lalu tekan `RST`/`EN` pada ESP32-D (atau ketik `c` di Serial Monitor `COM9`). Kedua poros servo akan bergerak ke posisi tengah **$90^\circ$**.
3. Setelah poros servo diam di $90^\circ$, pasang *horn* dan rakit *bracket* Pan-Tilt (beserta ESP32-CAM di atasnya) menghadap lurus ke depan dan rata horizontal.
4. Buka Serial Monitor `esp32d`, ketik **`s`** + Enter untuk menguji *sweep* aman (**Pan $20^\circ\text{--}160^\circ$**, **Tilt $35^\circ\text{--}135^\circ$**) dan pastikan tidak ada bagian mekanik atau kabel 4-pin yang mentok/tertarik.

---

### 3.3 Perintah Cepat PlatformIO (PowerShell)

```powershell
# Kompilasi kedua target
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -d c:\Users\Farrel\.dev\esp32-cctv

# Upload & Monitor ESP32-CAM (COM10)
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -d c:\Users\Farrel\.dev\esp32-cctv -e esp32cam -t upload -t monitor

# Upload & Monitor ESP32-D (COM9)
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" run -d c:\Users\Farrel\.dev\esp32-cctv -e esp32d -t upload -t monitor

# Monitor saja (tutup dengan Ctrl+C sebelum upload!)
& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" device monitor -d c:\Users\Farrel\.dev\esp32-cctv -e esp32d
```
