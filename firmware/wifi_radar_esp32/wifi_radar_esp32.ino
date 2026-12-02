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

WiFiUDP udp;
IPAddress laptopIP;
bool haveLaptop = false;

// Runs inside the WiFi driver task: keep it short, no networking here.
static void csi_cb(void* ctx, wifi_csi_info_t* info) {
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
  xQueueSend(csiQueue, &f, 0);  // drop if full, never block the WiFi task
}

#define ENABLE_CSI 1  // set to 0 to test WiFi alone (debugging boot loops)

void setup() {
  Serial.begin(115200);
  // Wait up to 5 s for Serial Monitor (C3 native USB), then run anyway,
  // so the board also works on a phone charger with no computer attached.
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 5000) delay(10);
  delay(300);
  Serial.println("\n[1] Booted");
  csiQueue = xQueueCreate(64, sizeof(csi_frame_t));

  WiFi.mode(WIFI_STA);
  Serial.println("[2] WiFi STA mode on");

  // List visible networks. The SSID must match EXACTLY (spaces, capitals).
  // ESP32 only sees 2.4 GHz networks.
  int found = WiFi.scanNetworks();
  Serial.printf("Found %d networks:\n", found);
  for (int i = 0; i < found; i++)
    Serial.printf("  '%s'  ch%d  %d dBm\n", WiFi.SSID(i).c_str(), WiFi.channel(i), WiFi.RSSI(i));
  WiFi.setSleep(false);  // power-save off = steady CSI stream
  WiFi.begin(SSID, PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);  // C3 SuperMini fix: full power causes resets/failed joins
  Serial.println("[3] WiFi.begin called");
  Serial.print("Connecting");
  while (WiFi.status() != WL_CONNECTED) {
    delay(300);
    Serial.print(".");
  }
  memcpy(routerMac, WiFi.BSSID(), 6);
  macReady = true;
  Serial.printf("\nConnected! ESP32 IP: %s  (channel %d, RSSI %d dBm)\n",
                WiFi.localIP().toString().c_str(), WiFi.channel(), WiFi.RSSI());

#if ENABLE_CSI
  Serial.println("[4] Enabling CSI");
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
#endif

  udp.begin(LISTEN_PORT);
}

void loop() {
  // Drain incoming pings and remember who the laptop is
  uint8_t tmp[32];
  while (udp.parsePacket() > 0) {
    udp.read(tmp, sizeof(tmp));
    IPAddress ip = udp.remoteIP();
    if (!haveLaptop || ip != laptopIP) {
      laptopIP = ip;
      haveLaptop = true;
      Serial.printf("Streaming CSI to laptop %s\n", laptopIP.toString().c_str());
    }
  }

  // Ship queued CSI frames to the laptop
  csi_frame_t f;
  while (haveLaptop && xQueueReceive(csiQueue, &f, 0) == pdTRUE) {
    udp.beginPacket(laptopIP, REPLY_PORT);
    udp.write((const uint8_t*)&f, 2 + f.n);
    udp.endPacket();
  }

  // Reconnect if WiFi drops
  if (WiFi.status() != WL_CONNECTED) {
    macReady = false;
    WiFi.reconnect();
    while (WiFi.status() != WL_CONNECTED) delay(300);
    memcpy(routerMac, WiFi.BSSID(), 6);
    macReady = true;
  }
  delay(1);
}
