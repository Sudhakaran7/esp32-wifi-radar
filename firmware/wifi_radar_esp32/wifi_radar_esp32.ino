/*
  WiFi Motion Radar - ESP32 side (works on ESP32 / ESP32-C3 / ESP32-S3 "mini" boards)
  -------------------------------------------------------------------------------
  How it works:
    1. ESP32 joins your home WiFi.
    2. Laptop sends ~100 tiny UDP packets/sec to the ESP32 (port 5000) through the router.
    3. Every packet the router transmits gives us CSI = how the WiFi signal looked on
       each subcarrier. A person moving in the room disturbs those numbers.
    4. ESP32 converts CSI to amplitudes and streams them back to the laptop (port 5001).
    5. Python on the laptop turns that into a live "motion radar".

  Arduino IDE setup:
    - Board package: "esp32 by Espressif" (v3.x)
    - Board: your board (e.g. "ESP32C3 Dev Module" for C3 SuperMini, "ESP32 Dev Module" for D1 Mini ESP32)
    - C3 SuperMini only: Tools -> USB CDC On Boot -> Enabled (so Serial Monitor works)
    - Upload fails with "No serial data received"? Hold BOOT, tap RST, release BOOT, upload, then tap RST.
    - Fill in SSID / PASS below, upload, open Serial Monitor @115200 and note the IP.
*/

#include <WiFi.h>
#include <WiFiUdp.h>
#include "esp_wifi.h"

const char* SSID = "YOUR_WIFI_NAME";
const char* PASS = "YOUR_WIFI_PASSWORD";

const uint16_t LISTEN_PORT = 5000;  // laptop "pings" arrive here
const uint16_t REPLY_PORT  = 5001;  // CSI frames go back to laptop here

#define MAX_SC 64  // LLTF = 64 subcarriers

typedef struct {
  int8_t  rssi;
  uint8_t n;
  uint8_t amp[MAX_SC];
} csi_frame_t;

static QueueHandle_t csiQueue;
static uint8_t routerMac[6];
static volatile bool macReady = false;
static volatile uint32_t csiRaw = 0;
static volatile uint32_t csiCaptured = 0;
static volatile uint32_t csiDropped = 0;
static uint32_t udpRxCount = 0;
static uint32_t lastCsiSeen = 0;
static uint8_t  csiRearmTries = 0;
static unsigned long lastRxMs = 0;
static unsigned long lastCsiMs = 0;
static unsigned long lastStatsMs = 0;

WiFiUDP udp;
IPAddress laptopIP;
bool haveLaptop = false;

// Runs inside the WiFi driver task: keep it short, no networking here.
static void csi_cb(void* ctx, wifi_csi_info_t* info) {
  csiRaw++;
  if (!info || !info->buf || !macReady) return;
  if (memcmp(info->mac, routerMac, 6) != 0) return;  // only frames sent by the router

  csi_frame_t f;
  f.rssi = info->rx_ctrl.rssi;
  int pairs = info->len / 2;
  if (pairs > MAX_SC) pairs = MAX_SC;
  f.n = pairs;

  for (int i = 0; i < pairs; i++) {
    int im = info->buf[2 * i];      // ESP-IDF order: imaginary, then real
    int re = info->buf[2 * i + 1];
    float a = sqrtf((float)(re * re + im * im));
    f.amp[i] = a > 255 ? 255 : (uint8_t)a;
  }
  if (xQueueSend(csiQueue, &f, 0) == pdTRUE) {  // drop if full, never block the WiFi task
    csiCaptured++;
  } else {
    csiDropped++;
  }
}

static void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info) {
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    Serial.printf("\n[WiFi] Disconnected, reason=%d\n", info.wifi_sta_disconnected.reason);
  }
}

static void enableCSI() {
  wifi_csi_config_t cfg = {};
  cfg.lltf_en = true;
  cfg.htltf_en = false;
  cfg.stbc_htltf2_en = false;
  cfg.ltf_merge_en = true;
  cfg.channel_filter_en = true;
  cfg.manu_scale = false;
  cfg.shift = 0;

  esp_err_t e1 = esp_wifi_set_csi_config(&cfg);
  esp_err_t e2 = esp_wifi_set_csi_rx_cb(csi_cb, NULL);
  esp_err_t e3 = esp_wifi_set_csi(true);
  if (e1 || e2 || e3) {
    Serial.printf("CSI init FAILED (%d, %d, %d)\n", e1, e2, e3);
  } else {
    Serial.println("[5] CSI enabled. Now run: python3 wifi_radar.py <this IP>");
  }
}

#define ENABLE_CSI 1     // set to 0 to test WiFi alone (debugging boot loops)
#define SCAN_NETWORKS 1  // set to 0 for faster boot/recovery once SSID is verified

void setup() {
  Serial.begin(115200);
  // Wait up to 5 s for Serial Monitor (C3 native USB), then run anyway,
  // so the board also works on a phone charger with no computer attached.
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 5000) delay(10);
  delay(300);
  Serial.println("\n[1] Booted");
  csiQueue = xQueueCreate(64, sizeof(csi_frame_t));

  WiFi.onEvent(onWiFiEvent);
  WiFi.mode(WIFI_STA);
  Serial.println("[2] WiFi STA mode on");

#if SCAN_NETWORKS
  // List visible networks. The SSID must match EXACTLY (spaces, capitals).
  // ESP32 only sees 2.4 GHz networks.
  int found = WiFi.scanNetworks();
  Serial.printf("Found %d networks:\n", found);
  for (int i = 0; i < found; i++)
    Serial.printf("  '%s'  ch%d  %d dBm\n", WiFi.SSID(i).c_str(), WiFi.channel(i), WiFi.RSSI(i));
  WiFi.scanDelete();
#endif
  WiFi.setSleep(false);  // power-save off = steady CSI stream
  esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G);
  WiFi.begin(SSID, PASS);
#ifdef CONFIG_IDF_TARGET_ESP32C3
  WiFi.setTxPower(WIFI_POWER_8_5dBm);  // C3 SuperMini fix: full power causes resets/failed joins
#endif
  Serial.println("[3] WiFi.begin called");
  Serial.print("Connecting");
  while (WiFi.status() != WL_CONNECTED) {
    delay(300);
    Serial.print(".");
  }
  memcpy(routerMac, WiFi.BSSID(), 6);
  macReady = true;
  esp_wifi_set_ps(WIFI_PS_NONE);
  Serial.printf("\nConnected! ESP32 IP: %s  (channel %d, RSSI %d dBm)\n",
                WiFi.localIP().toString().c_str(), WiFi.channel(), WiFi.RSSI());

#if ENABLE_CSI
  Serial.println("[4] Enabling CSI");
  enableCSI();
#endif

  udp.begin(LISTEN_PORT);
  lastStatsMs = millis();
  lastCsiMs = millis();
}

void loop() {
  // Drain incoming pings and remember who the laptop is
  uint8_t tmp[32];
  while (udp.parsePacket() > 0) {
    udp.read(tmp, sizeof(tmp));
    udpRxCount++;
    lastRxMs = millis();
    IPAddress ip = udp.remoteIP();
    if (!haveLaptop || ip != laptopIP) {
      laptopIP = ip;
      haveLaptop = true;
      Serial.printf("Streaming CSI to laptop %s\n", laptopIP.toString().c_str());
    }
  }

  // Ship up to 16 queued CSI frames per loop tick so WiFi/UDP stays responsive
  csi_frame_t f;
  int sent = 0;
  while (haveLaptop && sent < 16 && xQueueReceive(csiQueue, &f, 0) == pdTRUE) {
    udp.beginPacket(laptopIP, REPLY_PORT);
    udp.write((const uint8_t*)&f, 2 + f.n);
    udp.endPacket();
    sent++;
  }

  // Periodic health stats
  if (millis() - lastStatsMs >= 5000) {
    lastStatsMs = millis();
    Serial.printf("[STAT] IP=%s RSSI=%d udp_rx=%lu csi_raw=%lu csi_rx=%lu csi_drop=%lu laptop=%s\n",
                  WiFi.localIP().toString().c_str(),
                  WiFi.RSSI(),
                  (unsigned long)udpRxCount,
                  (unsigned long)csiRaw,
                  (unsigned long)csiCaptured,
                  (unsigned long)csiDropped,
                  haveLaptop ? laptopIP.toString().c_str() : "none");
  }

  // 2-stage CSI stall recovery: re-arm after 3 s, restart PHY/DMA if still stuck
  if (csiCaptured != lastCsiSeen) {
    lastCsiSeen = csiCaptured;
    lastCsiMs = millis();
    csiRearmTries = 0;
  } else if (ENABLE_CSI && haveLaptop && (millis() - lastRxMs < 2000) && (millis() - lastCsiMs > 3000)) {
    csiRearmTries++;
    if (csiRearmTries == 1) {
      Serial.println("[WDG] CSI stalled while UDP alive, re-arming CSI...");
      esp_wifi_set_csi(false);
      enableCSI();
      lastCsiMs = millis();
    } else {
      Serial.println("[WDG] CSI still stalled after re-arm, restarting ESP32...");
      Serial.flush();
      delay(50);
      ESP.restart();
    }
  }

  // Reconnect if WiFi drops
  if (WiFi.status() != WL_CONNECTED) {
    macReady = false;
    WiFi.reconnect();
    while (WiFi.status() != WL_CONNECTED) delay(300);
    memcpy(routerMac, WiFi.BSSID(), 6);
    macReady = true;
    esp_wifi_set_ps(WIFI_PS_NONE);
  }
  delay(1);
}
