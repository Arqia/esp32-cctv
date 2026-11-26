#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiUdp.h>
#include <WireGuard-ESP32.h>
#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <lwip/netif.h>
#include <mbedtls/md.h>
#include <time.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

// Pinout kamera AI-Thinker ESP32-CAM
#define PWDN_GPIO_NUM  32
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM   0
#define SIOD_GPIO_NUM  26
#define SIOC_GPIO_NUM  27
#define Y9_GPIO_NUM    35
#define Y8_GPIO_NUM    34
#define Y7_GPIO_NUM    39
#define Y6_GPIO_NUM    36
#define Y5_GPIO_NUM    21
#define Y4_GPIO_NUM    19
#define Y3_GPIO_NUM    18
#define Y2_GPIO_NUM     5
#define VSYNC_GPIO_NUM 25
#define HREF_GPIO_NUM  23
#define PCLK_GPIO_NUM  22

static constexpr uint8_t PIN_FLASH_LED = 4;
static constexpr uint8_t PIN_UART_RX = 15; // Terhubung ke ESP32-D TX2 (GPIO 17)
static constexpr uint8_t PIN_UART_TX = 14; // Terhubung ke ESP32-D RX2 (GPIO 16)

static constexpr unsigned long FRAME_INTERVAL_MS = 66; // ~15 FPS target

// Muatan UDP di bawah WireGuard MTU (1420B) agar nol fragmentasi IP
static constexpr size_t UDP_HDR_SIZE = 20;
static constexpr size_t UDP_CHUNK_MAX = 1280;
static constexpr size_t UDP_MAX_CHUNKS = 128;
static constexpr size_t CTRL_HDR_SIZE = 16;
static constexpr size_t CTRL_MAX_PAYLOAD = 480;
static constexpr uint16_t UDP_LOCAL_PORT = 3302;
static constexpr uint8_t CTRL_KIND_STATUS = 1;
static constexpr uint8_t CTRL_KIND_EVENT = 2;
static constexpr uint8_t CTRL_KIND_CMD = 3;
static constexpr uint8_t CTRL_KIND_PIN = 4;
static constexpr time_t MIN_VALID_EPOCH = 1700000000;

struct ResolutionCandidate {
  framesize_t fs;
  int width;
  int height;
  const char *name;
};

static constexpr ResolutionCandidate RES_CANDIDATES[] = {
  { FRAMESIZE_VGA,  640, 480, "VGA" },
  { FRAMESIZE_HVGA, 480, 320, "HVGA" },
  { FRAMESIZE_CIF,  400, 296, "CIF" },
  { FRAMESIZE_QVGA, 320, 240, "QVGA" },
};

WiFiMulti wifiMulti;
WiFiUDP udpClient;
WireGuard wg;
uint8_t udpPktBuf[UDP_HDR_SIZE + UDP_CHUNK_MAX];
mbedtls_md_context_t hmacCtx;
bool hmacReady = false;

bool cameraReady = false;
const char *activeResName = "VGA";

bool wifiWasConnected = false;
bool ntpStarted = false;
bool wgStarted = false;
unsigned long wgStartMs = 0;
String activeEndpoint = SECRET_WG_WAN_ENDPOINT;
String currentWgEndpoint;
uint16_t activeWgPort = SECRET_WG_PORT;
IPAddress udpTargetIp(SECRET_WG_SERVER_IP);
uint16_t wgPort = SECRET_WG_PORT;
uint16_t udpTargetPort = SECRET_UDP_VIDEO_PORT;
uint32_t frameSeq = 0;
uint8_t ctrlBuf[CTRL_HDR_SIZE + CTRL_MAX_PAYLOAD + 1];
bool udpBound = false;
bool tunnelLinkUp = false;
uint32_t ctrlTxSeq = 0;
uint32_t seenRxSeq[16] = {};
uint8_t seenRxIdx = 0;

String uart1Buf;
String uart0Buf;

unsigned long nextFrameAfterMs = 0;
unsigned long lastHeartbeatMs = 0;
unsigned long lastCamRetryMs = 0;

static void logHeapStats(const char *stage) {
  size_t freeInt = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  size_t dmaMax = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
  Serial.printf("[MEM] %s | free_int=%uB | dma_max=%uB\n",
                stage, static_cast<unsigned>(freeInt), static_cast<unsigned>(dmaMax));
}

static void initHmac() {
  mbedtls_md_init(&hmacCtx);
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (info && mbedtls_md_setup(&hmacCtx, info, 1) == 0) {
    mbedtls_md_hmac_starts(
        &hmacCtx,
        reinterpret_cast<const uint8_t *>(SECRET_CAM_TOKEN),
        strlen(SECRET_CAM_TOKEN));
    hmacReady = true;
  }
}

static bool isWgLinkUp() {
#if SECRET_WG_ENABLE
  if (!wgStarted) return false;
  for (struct netif *n = netif_list; n != nullptr; n = n->next) {
    if (n->name[0] == 'w' && n->name[1] == 'g') {
      return netif_is_link_up(n);
    }
  }
  return false;
#else
  return wgStarted;
#endif
}

static String chooseEndpointForNetwork() {
  IPAddress lanIp;
  IPAddress local = WiFi.localIP();
  if (lanIp.fromString(SECRET_WG_LAN_ENDPOINT) &&
      local[0] == lanIp[0] && local[1] == lanIp[1] && local[2] == lanIp[2]) {
    return String(SECRET_WG_LAN_ENDPOINT);
  }
  return activeEndpoint;
}

static void ensureTunnelStarted() {
  if (!WiFi.isConnected()) return;

#if SECRET_WG_ENABLE
  if (time(nullptr) < MIN_VALID_EPOCH) return;

  String desired = chooseEndpointForNetwork();
  if (wgStarted && desired == currentWgEndpoint && wgPort == activeWgPort) return;

  if (wgStarted) {
    wg.end();
    wgStarted = false;
  }
  currentWgEndpoint = desired;
  activeWgPort = wgPort;

  wg.setDefaultRoute(false);
  IPAddress localWg(SECRET_WG_LOCAL_IP);
  IPAddress subnetWg(255, 255, 255, 0);
  IPAddress gwWg(0, 0, 0, 0);
  if (wg.begin(localWg, subnetWg, gwWg, SECRET_WG_PRIVATE_KEY,
               desired.c_str(), SECRET_WG_SERVER_PUBLIC_KEY, wgPort)) {
    wgStarted = true;
    wgStartMs = millis();
    udpTargetIp = IPAddress(SECRET_WG_SERVER_IP);
    if (!udpBound) {
      udpBound = udpClient.begin(UDP_LOCAL_PORT);
    }
    Serial.printf("[WG] Tunnel aktif -> endpoint %s:%u | server %s:%u\n",
                  desired.c_str(), wgPort, udpTargetIp.toString().c_str(), udpTargetPort);
    logHeapStats("post-wg");
  } else {
    Serial.printf("[WG] Gagal init tunnel ke %s:%u\n", desired.c_str(), wgPort);
  }
#else
  String desired = chooseEndpointForNetwork();
  IPAddress parsed;
  if (parsed.fromString(desired) || WiFi.hostByName(desired.c_str(), parsed)) {
    udpTargetIp = parsed;
    wgStarted = true;
    if (!udpBound) {
      udpBound = udpClient.begin(UDP_LOCAL_PORT);
    }
  }
#endif
}

static void applyEndpointOverride(String rawUrl) {
  rawUrl.trim();
  int schemePos = rawUrl.indexOf("://");
  if (schemePos >= 0) {
    rawUrl = rawUrl.substring(schemePos + 3);
  }
  int slashPos = rawUrl.indexOf('/');
  if (slashPos >= 0) {
    rawUrl = rawUrl.substring(0, slashPos);
  }
  int colonPos = rawUrl.indexOf(':');
  String host = (colonPos >= 0) ? rawUrl.substring(0, colonPos) : rawUrl;
  uint16_t newPort = wgPort;
  if (colonPos >= 0) {
    long p = rawUrl.substring(colonPos + 1).toInt();
    if (p > 0 && p <= 65535) newPort = static_cast<uint16_t>(p);
  }
  host.trim();
  if (host.isEmpty() || (host == activeEndpoint && newPort == wgPort)) return;
  activeEndpoint = host;
  wgPort = newPort;
  Serial.printf("[NET] Endpoint WAN diperbarui: %s:%u\n", activeEndpoint.c_str(), wgPort);
  String desired = WiFi.isConnected() ? chooseEndpointForNetwork() : activeEndpoint;
  if (wgStarted && (desired != currentWgEndpoint || wgPort != activeWgPort)) {
    wg.end();
    wgStarted = false;
  }
}

static bool initCamera() {
  logHeapStats("pre-cam");
  pinMode(PWDN_GPIO_NUM, OUTPUT);
  digitalWrite(PWDN_GPIO_NUM, HIGH);
  delay(100);
  digitalWrite(PWDN_GPIO_NUM, LOW);
  delay(100);

  camera_config_t config = {};
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 15000000;
  config.pixel_format = PIXFORMAT_JPEG;
  config.jpeg_quality = 20;
  config.fb_count = 1;
  config.fb_location = CAMERA_FB_IN_DRAM;
  config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

  Serial.println("[CAM] Mode=DRAM x1 (nol PSRAM contention)...");
  for (const auto &cand : RES_CANDIDATES) {
    config.frame_size = cand.fs;
    esp_err_t err = esp_camera_init(&config);
    if (err == ESP_OK) {
      activeResName = cand.name;
      Serial.printf("[CAM] Init OK: %s (%dx%d)\n", activeResName, cand.width, cand.height);
      logHeapStats("post-cam");
      return true;
    }
    Serial.printf("[CAM] %s (%dx%d) DRAM gagal: 0x%x\n",
                  cand.name, cand.width, cand.height, err);
    esp_camera_deinit();
    delay(50);
  }

  Serial1.println("CAM_ERR:INIT");
  return false;
}

static bool sendUdpFrame(const uint8_t *buf, size_t len, unsigned int &txErrors) {
  if (!hmacReady || len == 0) return false;
  size_t totalChunks = (len + UDP_CHUNK_MAX - 1) / UDP_CHUNK_MAX;
  if (totalChunks > UDP_MAX_CHUNKS) return false;

  uint32_t fid = ++frameSeq;
  uint8_t digest[32];
  bool allOk = true;

  for (size_t idx = 0; idx < totalChunks; ++idx) {
    size_t offset = idx * UDP_CHUNK_MAX;
    size_t chunkLen = min(UDP_CHUNK_MAX, len - offset);

    udpPktBuf[0] = 'E';
    udpPktBuf[1] = 'V';
    udpPktBuf[2] = 1;
    udpPktBuf[3] = 0;
    udpPktBuf[4] = static_cast<uint8_t>(fid & 0xFF);
    udpPktBuf[5] = static_cast<uint8_t>((fid >> 8) & 0xFF);
    udpPktBuf[6] = static_cast<uint8_t>((fid >> 16) & 0xFF);
    udpPktBuf[7] = static_cast<uint8_t>((fid >> 24) & 0xFF);
    udpPktBuf[8] = static_cast<uint8_t>(idx & 0xFF);
    udpPktBuf[9] = static_cast<uint8_t>((idx >> 8) & 0xFF);
    udpPktBuf[10] = static_cast<uint8_t>(totalChunks & 0xFF);
    udpPktBuf[11] = static_cast<uint8_t>((totalChunks >> 8) & 0xFF);

    const uint8_t *chunkPtr = buf + offset;
    mbedtls_md_hmac_reset(&hmacCtx);
    mbedtls_md_hmac_update(&hmacCtx, udpPktBuf, 12);
    mbedtls_md_hmac_update(&hmacCtx, chunkPtr, chunkLen);
    mbedtls_md_hmac_finish(&hmacCtx, digest);
    memcpy(udpPktBuf + 12, digest, 8);
    memcpy(udpPktBuf + UDP_HDR_SIZE, chunkPtr, chunkLen);

    bool sent = false;
    for (int attempt = 0; attempt < 2 && !sent; ++attempt) {
      if (udpClient.beginPacket(udpTargetIp, udpTargetPort)) {
        udpClient.write(udpPktBuf, UDP_HDR_SIZE + chunkLen);
        sent = (udpClient.endPacket() == 1);
      }
      if (!sent) delayMicroseconds(400);
    }
    if (!sent) {
      ++txErrors;
      allOk = false;
    }
    if (idx + 1 < totalChunks) {
      delayMicroseconds(250);
    }
  }
  return allOk;
}

static bool sendUdpControl(uint8_t kind, const char *jsonStr, size_t len, int copies) {
  if (!hmacReady || !tunnelLinkUp || !jsonStr || len == 0 || len > CTRL_MAX_PAYLOAD) return false;
  uint32_t seq = ++ctrlTxSeq;
  ctrlBuf[0] = 'E';
  ctrlBuf[1] = 'C';
  ctrlBuf[2] = 1;
  ctrlBuf[3] = kind;
  ctrlBuf[4] = static_cast<uint8_t>(seq & 0xFF);
  ctrlBuf[5] = static_cast<uint8_t>((seq >> 8) & 0xFF);
  ctrlBuf[6] = static_cast<uint8_t>((seq >> 16) & 0xFF);
  ctrlBuf[7] = static_cast<uint8_t>((seq >> 24) & 0xFF);

  uint8_t digest[32];
  mbedtls_md_hmac_reset(&hmacCtx);
  mbedtls_md_hmac_update(&hmacCtx, ctrlBuf, 8);
  mbedtls_md_hmac_update(&hmacCtx, reinterpret_cast<const uint8_t *>(jsonStr), len);
  mbedtls_md_hmac_finish(&hmacCtx, digest);
  memcpy(ctrlBuf + 8, digest, 8);
  memcpy(ctrlBuf + CTRL_HDR_SIZE, jsonStr, len);

  bool anyOk = false;
  for (int i = 0; i < copies; ++i) {
    if (udpClient.beginPacket(udpTargetIp, udpTargetPort)) {
      udpClient.write(ctrlBuf, CTRL_HDR_SIZE + len);
      if (udpClient.endPacket() == 1) anyOk = true;
    }
    if (i + 1 < copies) delayMicroseconds(1500);
  }
  return anyOk;
}

static void pollUdpControl() {
  if (!udpBound || !hmacReady) return;
  for (int n = 0; n < 6; ++n) {
    int pktLen = udpClient.parsePacket();
    if (pktLen <= 0) break;
    if (pktLen <= static_cast<int>(CTRL_HDR_SIZE) ||
        pktLen > static_cast<int>(CTRL_HDR_SIZE + CTRL_MAX_PAYLOAD)) {
      udpClient.flush();
      continue;
    }
    int got = udpClient.read(ctrlBuf, pktLen);
    if (got != pktLen) continue;
    if (ctrlBuf[0] != 'E' || ctrlBuf[1] != 'C' || ctrlBuf[2] != 1) continue;

    uint8_t kind = ctrlBuf[3];
    uint32_t seq = static_cast<uint32_t>(ctrlBuf[4]) |
                   (static_cast<uint32_t>(ctrlBuf[5]) << 8) |
                   (static_cast<uint32_t>(ctrlBuf[6]) << 16) |
                   (static_cast<uint32_t>(ctrlBuf[7]) << 24);
    size_t payLen = static_cast<size_t>(got) - CTRL_HDR_SIZE;

    uint8_t digest[32];
    mbedtls_md_hmac_reset(&hmacCtx);
    mbedtls_md_hmac_update(&hmacCtx, ctrlBuf, 8);
    mbedtls_md_hmac_update(&hmacCtx, ctrlBuf + CTRL_HDR_SIZE, payLen);
    mbedtls_md_hmac_finish(&hmacCtx, digest);

    uint8_t diff = 0;
    for (int i = 0; i < 8; ++i) diff |= (ctrlBuf[8 + i] ^ digest[i]);
    if (diff != 0) continue;

    bool dup = false;
    for (size_t i = 0; i < 16; ++i) {
      if (seenRxSeq[i] == seq) {
        dup = true;
        break;
      }
    }
    if (dup) continue;
    seenRxSeq[seenRxIdx++ & 15U] = seq;

    ctrlBuf[got] = '\0';
    const char *jsonStr = reinterpret_cast<const char *>(ctrlBuf + CTRL_HDR_SIZE);
    if (kind == CTRL_KIND_CMD) {
      Serial1.printf("CMD:%s\n", jsonStr);
    } else if (kind == CTRL_KIND_PIN) {
      Serial1.printf("PIN:%s\n", jsonStr);
    }
  }
}

static void handleUartCommand(String cmd) {
  cmd.trim();
  if (cmd == "FLASH:1") {
    digitalWrite(PIN_FLASH_LED, HIGH);
    Serial.println("[UART1 RX] Flash ON");
  } else if (cmd == "FLASH:0") {
    digitalWrite(PIN_FLASH_LED, LOW);
    Serial.println("[UART1 RX] Flash OFF");
  } else if (cmd.startsWith("URL:")) {
    applyEndpointOverride(cmd.substring(4));
  } else if (cmd.startsWith("STAT:")) {
    sendUdpControl(CTRL_KIND_STATUS, cmd.c_str() + 5, cmd.length() - 5, 1);
  } else if (cmd.startsWith("EVT:")) {
    sendUdpControl(CTRL_KIND_EVENT, cmd.c_str() + 4, cmd.length() - 4, 2);
  }
}

static void drainCommands(Stream &port, String &buf) {
  while (port.available()) {
    char ch = static_cast<char>(port.read());
    if (ch == '\n' || ch == '\r') {
      if (!buf.isEmpty()) {
        handleUartCommand(buf);
        buf = "";
      }
    } else if (buf.length() >= 256) {
      buf = "";
    } else {
      buf += ch;
    }
  }
}

void setup() {
  Serial.begin(115200);
  Serial1.setRxBufferSize(1024);
  Serial1.begin(115200, SERIAL_8N1, PIN_UART_RX, PIN_UART_TX);

  pinMode(PIN_FLASH_LED, OUTPUT);
  digitalWrite(PIN_FLASH_LED, LOW);

  delay(250);
  Serial.println("\n=== ESP32-CAM Smart Door Vision (VGA UDP + WireGuard) ===");
  frameSeq = esp_random();
  ctrlTxSeq = esp_random();
  initHmac();
  cameraReady = initCamera();

  WiFi.mode(WIFI_STA);
  esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20);
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G);
  WiFi.setSleep(false);
  esp_wifi_set_ps(WIFI_PS_NONE);
  for (size_t i = 0; i < WIFI_COUNT; ++i) {
    if (strcmp(WIFI_LIST[i].ssid, "WIFI_KOS_ANDA") != 0 &&
        strcmp(WIFI_LIST[i].ssid, "HOTSPOT_HP_KAMPUS") != 0) {
      wifiMulti.addAP(WIFI_LIST[i].ssid, WIFI_LIST[i].pass);
    }
  }
}

void loop() {
  drainCommands(Serial1, uart1Buf);
  drainCommands(Serial, uart0Buf);
  pollUdpControl();

  bool wifiOk = (WiFi.status() == WL_CONNECTED) || (wifiMulti.run() == WL_CONNECTED);
  if (wifiOk != wifiWasConnected) {
    wifiWasConnected = wifiOk;
    if (wifiOk) {
      WiFi.setSleep(false);
      esp_wifi_set_ps(WIFI_PS_NONE);
      if (!ntpStarted) {
        configTime(0, 0, "time.google.com", "time.cloudflare.com", "pool.ntp.org");
        ntpStarted = true;
      }
      Serial.printf("[WIFI] Terhubung! IP=%s | gw=%s | ch=%d\n",
                    WiFi.localIP().toString().c_str(),
                    WiFi.gatewayIP().toString().c_str(),
                    WiFi.channel());
      logHeapStats("post-wifi");
    } else {
      Serial.println("[WIFI] Terputus");
      if (wgStarted) {
        wg.end();
        wgStarted = false;
      }
    }
  }
  if (wifiOk) {
    ensureTunnelStarted();
  }
  tunnelLinkUp = wifiOk && isWgLinkUp();

  unsigned long now = millis();
  if (!cameraReady) {
    if (now - lastCamRetryMs >= 5000) {
      lastCamRetryMs = now;
      cameraReady = initCamera();
    }
    if (now - lastHeartbeatMs >= 2000) {
      lastHeartbeatMs = now;
      Serial1.println("CAM_ERR:INIT");
    }
    return;
  }

  if (static_cast<long>(now - nextFrameAfterMs) < 0) {
    pollUdpControl();
    delay(2);
    return;
  }

  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    nextFrameAfterMs = now + 50;
    if (now - lastHeartbeatMs >= 2000) {
      lastHeartbeatMs = now;
      Serial1.println("CAM_ERR:CAPTURE");
    }
    return;
  }
  if (fb->len <= 4 || fb->buf[0] != 0xFF || fb->buf[1] != 0xD8) {
    esp_camera_fb_return(fb);
    return;
  }

  static unsigned int winFrames = 0;
  static unsigned int winTxErrors = 0;
  static unsigned long winMaxSendMs = 0;

  size_t fbLen = fb->len;
  unsigned long sendMs = 0;
  bool tunnelUp = tunnelLinkUp;
  if (tunnelUp) {
    unsigned long tSend = millis();
    sendUdpFrame(fb->buf, fbLen, winTxErrors);
    sendMs = millis() - tSend;
    if (sendMs > winMaxSendMs) winMaxSendMs = sendMs;
  }
  ++winFrames;

  esp_camera_fb_return(fb);
  unsigned long finishMs = millis();
  nextFrameAfterMs = (sendMs >= FRAME_INTERVAL_MS) ? (finishMs + 10UL) : (now + FRAME_INTERVAL_MS);

  if (finishMs - lastHeartbeatMs >= 2000) {
    float txFps = (winFrames * 1000.0f) / max(1UL, finishMs - lastHeartbeatMs);
    lastHeartbeatMs = finishMs;
    Serial1.printf("CAM_OK:%u:%.1f:%s:%d:%u:%s\n",
                   static_cast<unsigned>(fbLen), txFps,
                   tunnelUp ? "up" : (wgStarted ? "hs" : "off"),
                   wifiOk ? WiFi.RSSI() : 0, winTxErrors,
                   wifiOk ? WiFi.localIP().toString().c_str() : "-");
    Serial.printf("[CAM] %s %uB | fps=%.1f | wg=%s | ep=%s | send=%lums (max=%lums) | tx_err=%u | free=%u | rssi=%d\n",
                  activeResName, fbLen, txFps,
                  tunnelUp ? "up" : (wgStarted ? "hs" : "off"),
                  currentWgEndpoint.c_str(),
                  sendMs, winMaxSendMs, winTxErrors,
                  static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                  wifiOk ? WiFi.RSSI() : 0);
    winFrames = 0;
    winTxErrors = 0;
    winMaxSendMs = 0;
  }
}
