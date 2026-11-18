#include <Arduino.h>
#include <WiFi.h>
#include <WiFiMulti.h>
#include <WebSocketsClient.h>
#include "esp_camera.h"
#include "esp_jpg_decode.h"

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

static constexpr int GRID_W = 40;
static constexpr int GRID_H = 30;
static constexpr int GRID_SIZE = GRID_W * GRID_H;
static constexpr uint8_t PIXEL_DIFF_THRESH = 22;
static constexpr int MIN_CHANGED_PIXELS = 15;
static constexpr unsigned long FRAME_INTERVAL_MS = 85; // ~11.8 FPS stabil untuk upload Wi-Fi/TLS
static constexpr unsigned long MOTION_INTERVAL_MS = 200;

WiFiMulti wifiMulti;
WebSocketsClient wsClient;

bool cameraReady = false;
bool wifiWasConnected = false;
bool wsConfigured = false;
bool wsConnected = false;
String activeHost;
String uart1Buf;
String uart0Buf;

uint8_t prevGrid[GRID_SIZE];
uint8_t currGrid[GRID_SIZE];
bool hasPrevGrid = false;

unsigned long nextFrameAfterMs = 0;
unsigned long lastMotionMs = 0;
unsigned long lastHeartbeatMs = 0;
unsigned long lastCamRetryMs = 0;

struct JpgDecodeCtx {
  const uint8_t *buf;
  size_t len;
  uint8_t *grid;
};

static size_t jpgReadCb(void *arg, size_t index, uint8_t *buf, size_t len) {
  auto *ctx = static_cast<JpgDecodeCtx *>(arg);
  size_t avail = (index < ctx->len) ? (ctx->len - index) : 0;
  size_t n = (len < avail) ? len : avail;
  if (buf && n > 0) {
    memcpy(buf, ctx->buf + index, n);
  }
  return n;
}

static bool jpgWriteCb(void *arg, uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t *data) {
  if (!data) return true;
  auto *ctx = static_cast<JpgDecodeCtx *>(arg);
  for (uint16_t r = 0; r < h; ++r) {
    uint16_t gy = y + r;
    if (gy >= GRID_H) continue;
    for (uint16_t c = 0; c < w; ++c) {
      uint16_t gx = x + c;
      if (gx >= GRID_W) continue;
      size_t idx = (static_cast<size_t>(r) * w + c) * 3;
      uint16_t sum = static_cast<uint16_t>(data[idx]) + data[idx + 1] + data[idx + 2];
      ctx->grid[gy * GRID_W + gx] = static_cast<uint8_t>(sum / 3);
    }
  }
  return true;
}

static bool computeMotionCentroid(const camera_fb_t *fb, int &outDx, int &outDy) {
  memset(currGrid, 0, sizeof(currGrid));
  JpgDecodeCtx ctx{fb->buf, fb->len, currGrid};
  if (esp_jpg_decode(fb->len, JPG_SCALE_8X, jpgReadCb, jpgWriteCb, &ctx) != ESP_OK) {
    return false;
  }

  if (!hasPrevGrid) {
    memcpy(prevGrid, currGrid, sizeof(currGrid));
    hasPrevGrid = true;
    return false;
  }

  long sumX = 0;
  long sumY = 0;
  int count = 0;
  for (int y = 0; y < GRID_H; ++y) {
    for (int x = 0; x < GRID_W; ++x) {
      int i = y * GRID_W + x;
      int diff = abs(static_cast<int>(currGrid[i]) - static_cast<int>(prevGrid[i]));
      if (diff > PIXEL_DIFF_THRESH) {
        sumX += x;
        sumY += y;
        ++count;
      }
    }
  }
  memcpy(prevGrid, currGrid, sizeof(currGrid));

  if (count < MIN_CHANGED_PIXELS) {
    return false;
  }

  float cx = static_cast<float>(sumX) / count;
  float cy = static_cast<float>(sumY) / count;
  outDx = constrain(static_cast<int>(((cx - 19.5f) / 19.5f) * 100.0f), -100, 100);
  outDy = constrain(static_cast<int>(((cy - 14.5f) / 14.5f) * 100.0f), -100, 100);
  return true;
}

static String extractHost(String rawUrl) {
  rawUrl.trim();
  int schemePos = rawUrl.indexOf("://");
  if (schemePos >= 0) {
    rawUrl = rawUrl.substring(schemePos + 3);
  }
  int slashPos = rawUrl.indexOf('/');
  if (slashPos >= 0) {
    rawUrl = rawUrl.substring(0, slashPos);
  }
  return rawUrl;
}

static void onWsEvent(WStype_t type, uint8_t *payload, size_t length) {
  (void)payload;
  (void)length;
  if (type == WStype_CONNECTED) {
    wsConnected = true;
    Serial.println("[WS] Terhubung ke fvault tunnel");
  } else if (type == WStype_DISCONNECTED) {
    wsConnected = false;
    Serial.println("[WS] Terputus dari fvault tunnel");
  }
}

static void connectWebSocketHost(const String &rawUrl) {
  String host = extractHost(rawUrl);
  if (host.isEmpty() || host == activeHost) return;
  activeHost = host;
  wsConfigured = true;
  wsConnected = false;

  String path = String("/ws/cam?token=") + SECRET_CAM_TOKEN;
  Serial.printf("[WS] Target baru: wss://%s/ws/cam\n", activeHost.c_str());
  wsClient.beginSSL(activeHost.c_str(), 443, path.c_str(), nullptr, "");
  wsClient.onEvent(onWsEvent);
  wsClient.setReconnectInterval(3000);
}

static bool initCamera() {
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
  config.xclk_freq_hz = 20000000;

  // Format dikunci permanen JPEG QVGA (320x240) sesuai HANDOFF.md
  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size = FRAMESIZE_QVGA;
  config.jpeg_quality = 18;
  config.fb_count = psramFound() ? 2 : 1;
  config.fb_location = psramFound() ? CAMERA_FB_IN_PSRAM : CAMERA_FB_IN_DRAM;
  config.grab_mode = psramFound() ? CAMERA_GRAB_LATEST : CAMERA_GRAB_WHEN_EMPTY;

  Serial.printf("[CAM] PSRAM=%s | Menginisialisasi OV2640...\n", psramFound() ? "ADA" : "TIDAK");
  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("[CAM] Init GAGAL: 0x%x\n", err);
    Serial1.printf("CAM_ERR:INIT:0x%x\n", err);
    return false;
  }
  Serial.println("[CAM] Init OK");
  return true;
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
    connectWebSocketHost(cmd.substring(4));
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
  Serial1.begin(115200, SERIAL_8N1, PIN_UART_RX, PIN_UART_TX);

  pinMode(PIN_FLASH_LED, OUTPUT);
  digitalWrite(PIN_FLASH_LED, LOW);

  delay(250);
  Serial.println("\n=== ESP32-CAM Stage 1 + Stream ===");
  cameraReady = initCamera();

  WiFi.mode(WIFI_STA);
  // Matikan modem-sleep agar radio Wi-Fi tidak tertidur di antara beacon DTIM dan memicu stall TCP.
  WiFi.setSleep(false);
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

  bool wifiOk = (wifiMulti.run() == WL_CONNECTED);
  if (wifiOk != wifiWasConnected) {
    wifiWasConnected = wifiOk;
    Serial.println(wifiOk ? String("[WIFI] Terhubung! IP=") + WiFi.localIP().toString() : "[WIFI] Terputus");
  }
  if (wifiOk && wsConfigured) {
    wsClient.loop();
  }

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

  if (now - lastMotionMs >= MOTION_INTERVAL_MS) {
    lastMotionMs = now;
    int dx = 0;
    int dy = 0;
    if (computeMotionCentroid(fb, dx, dy)) {
      Serial1.printf("MOTION:%d,%d\n", dx, dy);
    }
  }

  size_t fbLen = fb->len;
  unsigned long sendMs = 0;
  if (wifiOk && wsConfigured && wsConnected) {
    unsigned long tSend = millis();
    wsClient.sendBIN(fb->buf, fbLen);
    sendMs = millis() - tSend;
    wsClient.loop();
  }
  esp_camera_fb_return(fb);
  nextFrameAfterMs = (sendMs > FRAME_INTERVAL_MS) ? (millis() + 20) : (now + FRAME_INTERVAL_MS);

  if (now - lastHeartbeatMs >= 2000) {
    lastHeartbeatMs = now;
    Serial1.printf("CAM_OK:%u\n", fbLen);
    Serial.printf("[CAM] Frame OK: %u bytes | ws=%d | send=%lums | rssi=%d\n",
                  fbLen, wsConnected ? 1 : 0, sendMs, wifiOk ? WiFi.RSSI() : 0);
  }
}
