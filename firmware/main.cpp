/*
 Remote Controller
  - Runs ESP32 in WiFi AP mode with DHCP
  - Serves a simple web UI to configure Ethernet static IP, netmask, gateway
  - Saves settings to EEPROM (emulated in flash)
  - Prints status information to the serial port
*/

#include <Arduino.h>
#include <WiFiClient.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ETH.h>
#if __has_include("Network.h")
#include "Network.h"
#endif
#include <EEPROM.h>
#include <ArduinoOTA.h>
#include <Update.h>
#include <SPI.h>
#include <string.h>
#include <TFT_eSPI.h>
#include <ESP32Ping.h>
#include "webui_shared.h"
#include "webui.h"

// -----------------------------
// WT32-ETH01 complete pinout (this firmware)
// -----------------------------
//
//  GPIO  Board label   In this firmware        Pull-up
//  ----  -----------   -----------------      --------
//   0    IO0           ETH clock (framework)  (do not use)
//   1    IO1 / TX0     Serial (USB) TX        -
//   2    IO2           TFT_DC (display)       -
//   3    IO3 / RX0     Serial (USB) RX        -
//   4    IO4           TFT_CS (display)       -
//   5    IO5 / RXD     UART2 RX               -
//  12    IO12          ENC_SW (encoder btn)   INTERNAL (INPUT_PULLUP)
//  14    IO14 / MOSI   TFT_SCLK (display)     -
//  15    IO15 / MISO   TFT_MOSI (display)     -
//  16    -             ETH_PHY_POWER          -
//  17    IO17 / TXD    UART2 TX               -
//  18    -             ETH_PHY_MDIO           -
//  23    -             ETH_PHY_MDC            -
//  32    IO32 / SCL    TFT_RST (display)      -
//  33    IO33 / SDA    TFT_BL (backlight)     -
//  35    IO35          (free, input-only)     -
//  36    IO36          ENC_B (encoder B)      EXTERNAL 10k to 3V3
//  39    IO39          ENC_A (encoder A)       EXTERNAL 10k to 3V3
//
// Pull-up: Add external 10k to 3V3 on IO36 and IO39 if the encoder
//          does not provide pull-ups. IO12 uses internal pull-up.
//
// -----------------------------
// WT32-ETH01 specific ETH pins
// NOTE: The official WT32-ETH01 board variant already defines
//       all required ETH_* macros in pins_arduino.h.
// -----------------------------

// -----------------------------
// GC9A01 240x240 round display (7-pin: RST CS DC SDA SCL GND VCC)
// -----------------------------
//
// Connect your LCD to WT32-ETH01 as follows:
//
//   LCD pin    →  WT32-ETH01 (GPIO / name)
//   -------       -------------------------
//   VCC        →  3V3
//   GND        →  GND
//   CS         →  IO4   (GPIO 4)
//   RST        →  IO32  (GPIO 32, board label SCL/CFG)
//   DC         →  IO2   (GPIO 2)   ← must be connected
//   SDA (MOSI) →  IO15  (GPIO 15)
//   SCL (SCLK) →  IO14  (GPIO 14)
//

// Display pins (GPIO number) — see table above for WT32-ETH01 names
// Backlight pin is defined in TFT_eSPI User_Setup; we only use the macro TFT_BL.

TFT_eSPI tft = TFT_eSPI();  // Configured via lib/tft_espi_config/User_Setup.h

// -----------------------------
// Second UART (board labels TX / RX, not TX0/RX0)
// -----------------------------
// WT32-ETH01: TX = GPIO 17 (pin 14), RX = GPIO 5 (pin 15). Matches schematic: MCU TX→MAX3232 DIN1, ROUT1→MCU RX.
static const int UART2_TX = 17;  // TXD2 → UART_RS232_TX → MAX3232 DIN1 (pin 11)
static const int UART2_RX = 5;   // RXD2 ← UART_RS232_RX ← MAX3232 ROUT1 (pin 12)
static const uint32_t UART2_BAUD = 9600;
// Serial2 is provided by the ESP32 framework; we just set pins in setup()

// -----------------------------
// Rotary encoder
// -----------------------------
// PCB wiring:
//   - Side pin 1 → IO12 (quadrature phase A), uses internal pull-up
//   - Side pin 2 → IO39 (quadrature phase B), external 10k pull-up to 3V3
//   - Push button → IO36, external pull-up to 3V3
// IO39/IO36 are input-only on ESP32 (no internal pull-up); IO12 supports INPUT_PULLUP.
static const int ENC_A  = 12;   // quadrature A (CLK) using internal pull-up
static const int ENC_B  = 39;   // quadrature B (DT) with external pull-up
static const int ENC_SW = 36;   // switch (button) with external pull-up

static int32_t encoderPos = 0;
static uint8_t lastEncState = 0;
static bool lastButtonState = true;  // active-low, so released = true
static uint32_t btnDownAt = 0;
static bool longPressFired = false;
static const uint32_t LONG_PRESS_MS = 1500;
static const uint32_t BTN_DEBOUNCE_MS = 40;
static bool encoderLocked = false;  // long-press toggles: when true, rotate and short-press do nothing

// Gray code quadrature table: index = (prevA<<3)|(prevB<<2)|(curA<<1)|curB
static const int8_t encTable[] = {
  0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0
};

// -----------------------------
// WiFi AP configuration
// -----------------------------
// SSID is derived from MAC so each device is unique; password is AP_WIFI_PASSWORD in webui_shared.h.
char AP_SSID[32];

static void generateApSsidFromMac() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(AP_SSID, sizeof(AP_SSID), "REMOTE-CONTROL-%02X%02X%02X",
           mac[3], mac[4], mac[5]);
}

// -----------------------------
// EEPROM layout
// -----------------------------

// Change this if you alter the struct layout to force re-init
static const uint32_t CONFIG_MAGIC = 0x57453332UL; // "WE32"-ish

// Size in bytes reserved for EEPROM emulation. See EEPROM.md for full layout.
static const size_t EEPROM_SIZE = 512;
static const int EEPROM_ADDR = 0;                   // EthConfig (16 bytes)
static const int WIFI_TIMEOUT_EEPROM_OFFSET = 64;   // uint16_t: 0=never, else minutes
static const int PROTOCOL_EEPROM_OFFSET = 66;
static const int PROTOCOL_CONFIG_EEPROM_SIZE = 32;  // transport mode + device IP
static const int TAP_MODE_EEPROM_OFFSET = 98;
static const int ENCODER_STEP_EEPROM_OFFSET = 99;
static const int DISPLAY_CAL_EEPROM_OFFSET = 100;  // 4 bytes: offset_x, offset_y (int16_t each)
static const int ENCODER_AUTOLOCK_EEPROM_OFFSET = 106; // uint16_t seconds: 0=never, else one of allowed values
// Types and protocol/tap constants are in webui_shared.h for shared use with webui.cpp.

const char FIRMWARE_VERSION[] = "1.1.6";
const int ENCODER_STEP_OPTIONS[] = { 1, 2, 5 };
const int ENCODER_STEP_OPTIONS_COUNT = 3;

EthConfig ethConfig;

// Device state (level/mute)
static int deviceLevel = -1;           // 0..100, -1 = unknown
static int deviceMuted = -1;           // 0/1, -1 = unknown
static uint32_t deviceLastResponseMs = 0;
static WiFiClient deviceTcpClient;
// CP command network: default TCP port for ASCII commands (61408).
static const uint16_t DEVICE_TCP_PORT = 61408;
static const uint32_t DEVICE_BAUD = 9600;  // RS-232: 9600 8N1
enum DevicePendingCommandType : uint8_t { DEVICE_CMD_NONE = 0, DEVICE_CMD_SET_LEVEL = 1, DEVICE_CMD_SET_MUTE = 2 };
static uint32_t nextTcpConnectAttemptMs = 0;
static volatile bool displayRefreshRequested = false;
static int pendingEncoderDelta = 0;
static uint32_t lastEncoderDeltaMs = 0;
static uint32_t lastEncoderSendMs = 0;
static DevicePendingCommandType pendingDeviceCmd = DEVICE_CMD_NONE;
static int pendingDeviceLevel = -1;
static int pendingDeviceMute = -1;
static uint32_t nextDevicePollMs = 0;
static const uint32_t TCP_CONNECT_RETRY_MS = 2000;
static const uint32_t ENCODER_SETTLE_MS = 18;
static const uint32_t ENCODER_SEND_INTERVAL_MS = 25;
// Avoid flooding the connected CP device (serial or TCP) with rapid level/mute changes.
// Applies at the actual transmit point so all sources (encoder, tap, web, etc.) are covered.
static const uint32_t DEVICE_SEND_MIN_INTERVAL_MS = 100;
static uint32_t lastDeviceSendMs = 0;
static const uint32_t DEVICE_POLL_INTERVAL_MS = 500;

// CP950 wire-protocol command tokens (defined by the device firmware, not this project).
static const char DEVICE_PROTO_QUERY_LEVEL[] = "sys.fader ?\r\n";
static const char DEVICE_PROTO_SET_LEVEL[] = "sys.fader ";
static const char DEVICE_PROTO_RESP_LEVEL[] = "fader";

// -----------------------------
// Globals
// -----------------------------

WebServer server(80);
DNSServer dnsServer;
bool ethConnected = false;

// Optional static Ethernet configuration (from EEPROM)
bool ethUseStaticConfig = false;
IPAddress ethStaticIP;
IPAddress ethStaticMask;
IPAddress ethStaticGw;

// WiFi AP auto-disable: 0 = never, else minutes after startup (saved to EEPROM)
uint16_t wifiTimeoutMinutes = 15;
static uint32_t apStartMillis = 0;       // set when AP starts
static bool wifiApDisabled = false;      // true after we turned off AP

// Device protocol and IP (in EEPROM at PROTOCOL_EEPROM_OFFSET); tap/encoder (98, 99); display cal (100–103). Extern in webui_shared.h.
uint8_t deviceProtocol = PROTOCOL_SERIAL;
uint32_t deviceIpRaw = 0;
uint8_t deviceTapMode = TAP_MUTE;
uint8_t encoderStepSize = 1;
uint16_t encoderAutoLockSeconds = 0; // 0=never; supported: 10, 30, 300
int16_t displayOffsetX = 0;
int16_t displayOffsetY = 0;

// Forward declarations (used by device poll/connect before their definitions)
void updateDisplay();
IPAddress uint32ToIP(uint32_t ipRaw);

// -----------------------------
// Device communication (Serial UART2 or TCP)
// -----------------------------

// True if device is connected via serial (UART2).
static bool isDeviceSerial() {
  return deviceProtocol == PROTOCOL_SERIAL;
}
// True if device is connected via Ethernet TCP.
static bool isDeviceEthernet() {
  return deviceProtocol == PROTOCOL_ETHERNET;
}

static bool deviceSendLine(const String &lineWithCrlf) {
  if (isDeviceSerial()) {
    return Serial2.print(lineWithCrlf) == lineWithCrlf.length();
  } else if (isDeviceEthernet()) {
    if (deviceTcpClient.connected())
      return deviceTcpClient.print(lineWithCrlf) == lineWithCrlf.length();
  }
  return false;
}

static bool deviceQueryLevel() {
  return deviceSendLine(DEVICE_PROTO_QUERY_LEVEL);
}
static bool deviceQueryMute() {
  return deviceSendLine(F("sys.mute ?\r\n"));
}

static bool deviceSetLevel(int v0_100) {
  if (v0_100 < 0 || v0_100 > 100) return false;
  pendingDeviceCmd = DEVICE_CMD_SET_LEVEL;
  pendingDeviceLevel = v0_100;
  return true;
}

static bool deviceSetMute(bool on) {
  pendingDeviceCmd = DEVICE_CMD_SET_MUTE;
  pendingDeviceMute = on ? 1 : 0;
  return true;
}

static bool deviceHasPendingWrite() {
  return pendingDeviceCmd != DEVICE_CMD_NONE;
}

// Display redraw hint. Must be declared before pollDeviceRxSerial() uses it.
static bool mainScreenDirty = true;

static bool deviceServicePendingWrite() {
  if (!deviceHasPendingWrite()) return false;

  uint32_t now = millis();
  if (lastDeviceSendMs != 0 && (uint32_t)(now - lastDeviceSendMs) < DEVICE_SEND_MIN_INTERVAL_MS) {
    return false;
  }

  bool sent = false;
  if (pendingDeviceCmd == DEVICE_CMD_SET_LEVEL) {
    sent = deviceSendLine(String(DEVICE_PROTO_SET_LEVEL) + String(pendingDeviceLevel) + "\r\n");
  } else if (pendingDeviceCmd == DEVICE_CMD_SET_MUTE) {
    sent = deviceSendLine(String(F("sys.mute ")) + (pendingDeviceMute ? "1\r\n" : "0\r\n"));
  }

  if (sent) {
    lastDeviceSendMs = now;
    pendingDeviceCmd = DEVICE_CMD_NONE;
    nextDevicePollMs = millis() + DEVICE_POLL_INTERVAL_MS;
  }
  return sent;
}

static void deviceServicePoll() {
  if (deviceHasPendingWrite()) return;
  uint32_t now = millis();
  if ((int32_t)(now - nextDevicePollMs) < 0) return;
  if (deviceQueryLevel()) {
    deviceQueryMute();
    nextDevicePollMs = now + DEVICE_POLL_INTERVAL_MS;
  }
}

static bool parseFirstIntInRange(const String &line, int minV, int maxV, int &out) {
  for (int i = 0; i < (int)line.length(); i++) {
    if (isDigit((unsigned char)line[i])) {
      int j = i;
      while (j < (int)line.length() && isDigit((unsigned char)line[j])) j++;
      int val = line.substring(i, j).toInt();
      if (val >= minV && val <= maxV) { out = val; return true; }
      i = j;
    }
  }
  return false;
}

static void processDeviceLine(const String &line) {
  int f;
  if (parseFirstIntInRange(line, 0, 100, f) && (line.indexOf(DEVICE_PROTO_RESP_LEVEL) >= 0 || deviceLevel < 0)) {
    deviceLastResponseMs = millis();
    if (f != deviceLevel) {
      deviceLevel = f;
      updateDisplay();
    }
  }
  int m;
  if (parseFirstIntInRange(line, 0, 1, m) && line.indexOf("mute") >= 0) {
    deviceLastResponseMs = millis();
    if (m != deviceMuted) {
      deviceMuted = m;
      mainScreenDirty = true;
      updateDisplay();
    }
  }
}

static void pollDeviceRxSerial() {
  static String buf;
  static uint32_t lastRxMs = 0;
  while (Serial2.available()) {
    char c = (char)Serial2.read();
    lastRxMs = millis();
    if (c == '\r' || c == '\n') {
      String line = buf;
      buf = "";
      line.trim();
      if (line.length() == 0) continue;
      processDeviceLine(line);
    } else {
      if (buf.length() < 200) buf += c;
    }
  }
  if (buf.length() > 0 && (millis() - lastRxMs) > 200) {
    String line = buf;
    buf = "";
    line.trim();
    if (line.length() > 0) processDeviceLine(line);
  }
}

static void pollDeviceRxTcp() {
  if (!deviceTcpClient.connected()) return;
  static String buf;
  static uint32_t lastRxMs = 0;
  while (deviceTcpClient.available()) {
    char c = (char)deviceTcpClient.read();
    lastRxMs = millis();
    if (c == '\r' || c == '\n') {
      String line = buf;
      buf = "";
      line.trim();
      if (line.length() == 0) continue;
      processDeviceLine(line);
    } else {
      if (buf.length() < 200) buf += c;
    }
  }
  if (buf.length() > 0 && (millis() - lastRxMs) > 200) {
    String line = buf;
    buf = "";
    line.trim();
    if (line.length() > 0) processDeviceLine(line);
  }
}

static void deviceTcpConnect() {
  if (!isDeviceEthernet() || deviceIpRaw == 0 || !ethConnected) return;
  if (deviceTcpClient.connected()) return;
  uint32_t now = millis();
  if ((int32_t)(now - nextTcpConnectAttemptMs) < 0) return;
  IPAddress cpIp = uint32ToIP(deviceIpRaw);
  if (!deviceTcpClient.connect(cpIp, DEVICE_TCP_PORT, 250)) {
    Serial.println(F("[Device] TCP connect failed"));
    nextTcpConnectAttemptMs = now + TCP_CONNECT_RETRY_MS;
  } else {
    nextTcpConnectAttemptMs = 0;
  }
}

// -----------------------------
// Display: boot screen, level ring, main view
// -----------------------------

static const int TFT_W = 240, TFT_H = 240;
static const int TFT_CX = 120, TFT_CY = 120;
static const int DISPLAY_outer_r = 100, DISPLAY_inner_w = 22, DISPLAY_seg_full = 60;
static const int ROUND_SAFE_TOP = 20, ROUND_SAFE_BOTTOM = 220;

// Keep the boot screen visible until startup is complete.
// This prevents the main display UI from showing before the networking stack and
// encoder input are fully initialized.
static bool startupUiComplete = false;

static float levelFloat(int v0_100) {
  return (v0_100 < 0) ? (0.0f / 0.0f) : (v0_100 / 10.0f);  // NAN for unknown
}

// Draw circular arc (0° = top, clockwise). Segments in 6° steps.
static void fillArc(int cx, int cy, int start_angle_deg, int seg_count, int rx, int ry, int w, uint16_t colour) {
  const float DEG2RAD = 0.0174532925f;
  const int SEG = 6;
  if (seg_count <= 0) return;
  float sx = cosf((float)(start_angle_deg - 90) * DEG2RAD);
  float sy = sinf((float)(start_angle_deg - 90) * DEG2RAD);
  int x0 = (int)(sx * (rx - w) + cx);
  int y0 = (int)(sy * (ry - w) + cy);
  int x1 = (int)(sx * rx + cx);
  int y1 = (int)(sy * ry + cy);
  int px0 = x0, py0 = y0, px1 = x1, py1 = y1;
  for (int i = start_angle_deg; i < start_angle_deg + SEG * seg_count; i += SEG) {
    float sx2 = cosf((float)(i + SEG - 90) * DEG2RAD);
    float sy2 = sinf((float)(i + SEG - 90) * DEG2RAD);
    int x2 = (int)(sx2 * (rx - w) + cx);
    int y2 = (int)(sy2 * (ry - w) + cy);
    int x3 = (int)(sx2 * rx + cx);
    int y3 = (int)(sy2 * ry + cy);
    tft.fillTriangle(px0, py0, px1, py1, x2, y2, colour);
    tft.fillTriangle(px1, py1, x2, y2, x3, y3, colour);
    px0 = x2; py0 = y2; px1 = x3; py1 = y3;
  }
}

static int displayCenterX() { return TFT_CX + displayOffsetX; }
static int displayCenterY() { return TFT_CY + displayOffsetY; }

static void drawRoundLevelRing(int v0_100, int last_v0_100) {
  const int dcx = displayCenterX(), dcy = displayCenterY();
  const int rx = DISPLAY_outer_r, ry = DISPLAY_outer_r, w = DISPLAY_inner_w;

  // Convert 0..100 level values into segment counts.
  auto valueToSeg = [](int v) -> int {
    if (v <= 0) return 0;
    if (v > 100) v = 100;
    int seg = (int)((long)DISPLAY_seg_full * v / 100);
    if (seg > DISPLAY_seg_full) seg = DISPLAY_seg_full;
    return seg;
  };

  int newSeg = valueToSeg(v0_100);
  int oldSeg = (last_v0_100 < 0) ? 0 : valueToSeg(last_v0_100);

  uint16_t levelColor = (deviceMuted == 1) ? TFT_MAROON : TFT_GREEN;

  if (last_v0_100 < 0) {
    // First draw: clear full arc and draw current value.
    fillArc(dcx, dcy, 0, DISPLAY_seg_full, rx, ry, w, TFT_DARKGREY);
    if (newSeg > 0) {
      fillArc(dcx, dcy, 0, newSeg, rx, ry, w, levelColor);
    }
    return;
  }

  if (newSeg == oldSeg) {
    return;
  }

  if (newSeg > oldSeg) {
    int segCount = newSeg - oldSeg;
    fillArc(dcx, dcy, oldSeg * 6, segCount, rx, ry, w, levelColor);
  } else {
    int segCount = oldSeg - newSeg;
    fillArc(dcx, dcy, newSeg * 6, segCount, rx, ry, w, TFT_DARKGREY);
  }
}

static void lcdCenterText(const String &s, int y, int textSize) {
  // Use GLCD (1) for small text, Font4 for larger
  int font = (textSize <= 1) ? 1 : 4;
  tft.setTextFont(font);
  tft.setTextSize(1);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(s, TFT_CX, y);
}

// Drawn below the level when no response from CP device for >8 s
static void clearIconBox(int cx, int cy, int w, int h) {
  tft.fillRect(cx - w / 2, cy - h / 2, w, h, TFT_BLACK);
}

// Drawn above the level when no response from CP device for >8 s.
// Simple red circle with white "X" (like the reference image).
static void drawDisconnectedIcon(bool visible) {
  const int dcx = displayCenterX(), dcy = displayCenterY();
  const int cx = dcx;
  const int cy = dcy - 46;

  // Keep this box small so we don't overwrite the level ring.
  const int boxW = 52, boxH = 32;
  if (!visible) {
    clearIconBox(cx, cy, boxW, boxH);
    return;
  }

  clearIconBox(cx, cy, boxW, boxH);

  // Red circle
  const int r = 13;
  tft.fillCircle(cx, cy, r, TFT_RED);

  // White X (thick-ish)
  // Keep some margin so the lines don't reach the circle edge.
  const int d = 6;
  tft.drawLine(cx - d, cy - d, cx + d, cy + d, TFT_WHITE);
  tft.drawLine(cx - d, cy + d, cx + d, cy - d, TFT_WHITE);
  tft.drawLine(cx - d, cy - d + 1, cx + d, cy + d + 1, TFT_WHITE);
  tft.drawLine(cx - d, cy + d - 1, cx + d, cy - d - 1, TFT_WHITE);
}

// Lock icon (padlock) when encoder is locked; drawn just above the level number
static void drawLockIcon() {
  const int dcx = displayCenterX(), dcy = displayCenterY();
  const int x0 = dcx - 14;
  const int y0 = dcy + 22;
  // Shackle (arc shape)
  tft.drawRoundRect(x0 + 6, y0, 16, 14, 4, TFT_WHITE);
  tft.fillRect(x0 + 10, y0 + 4, 8, 8, TFT_BLACK);
  // Body
  tft.fillRoundRect(x0 + 4, y0 + 12, 20, 12, 3, TFT_WHITE);
}
static int lastLevelDrawn = -999;
static int lastMuteDrawn = -999;

static void drawMainScreen() {
  const bool haveData = (deviceLevel >= 0);
  const bool onlyLevelChanged = haveData && !mainScreenDirty &&
      (lastLevelDrawn >= 0) &&
      (deviceLevel != lastLevelDrawn) &&
      ((int)deviceMuted == lastMuteDrawn);

  if (onlyLevelChanged) {
    const int dcx = displayCenterX(), dcy = displayCenterY();
    drawRoundLevelRing(deviceLevel, lastLevelDrawn);

    const int numW = 140, numH = 40;
    tft.fillRect(dcx - numW / 2, dcy - numH / 2, numW, numH, TFT_BLACK);
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setTextFont(6);
    tft.setTextSize(1);
    tft.setTextDatum(MC_DATUM);
    tft.setTextPadding(numW);
    char buf[8];
    snprintf(buf, sizeof(buf), "%.1f", levelFloat(deviceLevel));
    tft.drawString(buf, dcx, dcy);
    tft.setTextPadding(0);
    const bool disconnected = (deviceLastResponseMs == 0 || (millis() - deviceLastResponseMs) > 8000);
    drawDisconnectedIcon(disconnected);
    if (encoderLocked)
      drawLockIcon();
    lastLevelDrawn = deviceLevel;
    return;
  }
  mainScreenDirty = false;
  lastLevelDrawn = deviceLevel;
  lastMuteDrawn = (int)deviceMuted;

  const int dcx = displayCenterX(), dcy = displayCenterY();
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  drawRoundLevelRing(haveData ? deviceLevel : 0, -1);
  tft.setTextFont(6);
  tft.setTextSize(1);
  tft.setTextDatum(MC_DATUM);
  tft.setTextPadding(140);
  if (haveData) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%.1f", levelFloat(deviceLevel));
    tft.drawString(buf, dcx, dcy);
  } else {
    tft.drawString("-", dcx, dcy);
  }
  tft.setTextPadding(0);
  const bool disconnected = (deviceLastResponseMs == 0 || (millis() - deviceLastResponseMs) > 8000);
  drawDisconnectedIcon(disconnected);
  if (encoderLocked)
    drawLockIcon();
}

void drawBootScreen() {
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_DARKGREY, TFT_BLACK);
  // Larger version text using Font4
  lcdCenterText(String(F("v")) + FIRMWARE_VERSION, 90, 2);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  lcdCenterText(F("Remote Controller"), 130, 1);

  // Startup hint (small)
  tft.setTextColor(TFT_DARKGREY, TFT_BLACK);
  // Show per-device WiFi AP SSID during startup so the user can connect immediately.
  if (AP_SSID[0] != '\0') {
    String ssidLine = String(AP_SSID);
    if (ssidLine.length() > 22) ssidLine = ssidLine.substring(0, 20) + F("..");
    lcdCenterText(ssidLine, 160, 1);
  } else {
    lcdCenterText(F("Starting...."), 160, 1);
  }
}

// Regions for legacy status bar (optional)
static const int ETH_Y = 0, ETH_H = 120;
static const int ENC_Y = 120, ENC_H = 120;
static const int W = 240;

static uint16_t ethBgColor() { return ethConnected ? TFT_GREEN : TFT_RED; }
static uint16_t ethTextColor() { return ethConnected ? TFT_BLACK : TFT_WHITE; }

static void drawEthArea() {
  tft.fillRect(0, ETH_Y, W, ETH_H, ethBgColor());
  tft.setTextColor(ethTextColor());
  tft.setTextSize(3);
  tft.setCursor(ethConnected ? 40 : 10, 70);
  tft.print(ethConnected ? F("ETH UP") : F("ETH DOWN"));
}

static void drawEncoderArea() {
  tft.fillRect(0, ENC_Y, W, ENC_H, ethBgColor());
  tft.setTextColor(ethTextColor());
  tft.setTextSize(2);
  tft.setCursor(20, 140);
  tft.print(F("pos "));
  tft.println(encoderPos);
  tft.print(F("BTN "));
  tft.println(lastButtonState ? F("off") : F("ON "));
}

void updateDisplay() {
  if (!startupUiComplete) {
    return;
  }
  static bool inited = false;
  static bool lastEth = !ethConnected;
  static int lastDeviceLevel = deviceLevel - 1;
  static int lastDeviceMuted = deviceMuted - 1;
  static bool lastEncoderLocked = !encoderLocked;

  if (!inited) {
    mainScreenDirty = true;
    drawMainScreen();
    lastEth = ethConnected;
    lastDeviceLevel = deviceLevel;
    lastDeviceMuted = deviceMuted;
    lastEncoderLocked = encoderLocked;
    inited = true;
    return;
  }

  if (lastEncoderLocked != encoderLocked) {
    lastEncoderLocked = encoderLocked;
    mainScreenDirty = true;
    drawMainScreen();
    return;
  }

  if (lastDeviceLevel != deviceLevel || lastDeviceMuted != deviceMuted) {
    lastDeviceLevel = deviceLevel;
    lastDeviceMuted = deviceMuted;
    drawMainScreen();
    return;
  }

  if (lastEth != ethConnected) {
    lastEth = ethConnected;
    mainScreenDirty = true;
    drawMainScreen();
  }
}

// -----------------------------
// Helpers
// -----------------------------

IPAddress uint32ToIP(uint32_t ipRaw) {
  return IPAddress(
      (uint8_t)(ipRaw & 0xFF),
      (uint8_t)((ipRaw >> 8) & 0xFF),
      (uint8_t)((ipRaw >> 16) & 0xFF),
      (uint8_t)((ipRaw >> 24) & 0xFF));
}

uint32_t ipToUint32(const IPAddress &ip) {
  return ((uint32_t)ip[0]) |
         ((uint32_t)ip[1] << 8) |
         ((uint32_t)ip[2] << 16) |
         ((uint32_t)ip[3] << 24);
}

String ipToString(const IPAddress &ip) {
  return ip.toString();
}

// -----------------------------
// EEPROM configuration
// -----------------------------

void loadEthConfig() {
  EEPROM.begin(EEPROM_SIZE);
  EEPROM.get(EEPROM_ADDR, ethConfig);

  if (ethConfig.magic != CONFIG_MAGIC) {
    Serial.println(F("No valid config in EEPROM. Using defaults."));
    ethConfig.magic = CONFIG_MAGIC;
    // Default: DHCP-like values (0.0.0.0 means use DHCP on ETH)
    ethConfig.ip = 0;
    ethConfig.netmask = 0;
    ethConfig.gateway = 0;
    EEPROM.put(EEPROM_ADDR, ethConfig);
    EEPROM.commit();
  } else {
    Serial.println(F("Loaded Ethernet config from EEPROM:"));
    Serial.print(F("  IP:      ")); Serial.println(uint32ToIP(ethConfig.ip));
    Serial.print(F("  Netmask: ")); Serial.println(uint32ToIP(ethConfig.netmask));
    Serial.print(F("  Gateway: ")); Serial.println(uint32ToIP(ethConfig.gateway));
  }

  // WiFi timeout: 0=never, else 5/15/120/360 minutes
  uint16_t t = (uint16_t)EEPROM.read(WIFI_TIMEOUT_EEPROM_OFFSET) | ((uint16_t)EEPROM.read(WIFI_TIMEOUT_EEPROM_OFFSET + 1) << 8);
  if (t == 0 || t == 5 || t == 15 || t == 120 || t == 360)
    wifiTimeoutMinutes = t;
  else
    wifiTimeoutMinutes = 15;
  if (wifiTimeoutMinutes > 0)
    Serial.print(F("  WiFi disable after: ")); Serial.print(wifiTimeoutMinutes); Serial.println(F(" min"));

  // Device protocol + IP
  deviceProtocol = (uint8_t)EEPROM.read(PROTOCOL_EEPROM_OFFSET);
  if (deviceProtocol > PROTOCOL_ETHERNET)
    deviceProtocol = PROTOCOL_SERIAL;

  deviceIpRaw = (uint32_t)EEPROM.read(PROTOCOL_EEPROM_OFFSET + 1)
    | ((uint32_t)EEPROM.read(PROTOCOL_EEPROM_OFFSET + 2) << 8)
    | ((uint32_t)EEPROM.read(PROTOCOL_EEPROM_OFFSET + 3) << 16)
    | ((uint32_t)EEPROM.read(PROTOCOL_EEPROM_OFFSET + 4) << 24);

  // Tap mode (98), encoder step (99)
  uint8_t tap = (uint8_t)EEPROM.read(TAP_MODE_EEPROM_OFFSET);
  if (tap <= TAP_SET_TO_7) deviceTapMode = tap;
  uint8_t step = (uint8_t)EEPROM.read(ENCODER_STEP_EEPROM_OFFSET);
  if (step == 1 || step == 2 || step == 5) encoderStepSize = step;

  // Display calibration (100–103): offset X, offset Y
  int16_t ox = 0, oy = 0;
  EEPROM.get(DISPLAY_CAL_EEPROM_OFFSET, ox);
  EEPROM.get(DISPLAY_CAL_EEPROM_OFFSET + 2, oy);
  if (ox >= -120 && ox <= 120) displayOffsetX = ox;
  if (oy >= -120 && oy <= 120) displayOffsetY = oy;

  // Encoder auto-lock timeout (106–107): seconds (0=never)
  uint16_t als = (uint16_t)EEPROM.read(ENCODER_AUTOLOCK_EEPROM_OFFSET) |
                 ((uint16_t)EEPROM.read(ENCODER_AUTOLOCK_EEPROM_OFFSET + 1) << 8);
  if (als == 0 || als == 10 || als == 30 || als == 300) {
    encoderAutoLockSeconds = als;
  } else {
    encoderAutoLockSeconds = 0;
  }
  if (encoderAutoLockSeconds > 0) {
    Serial.print(F("  Encoder auto-lock after: "));
    Serial.print(encoderAutoLockSeconds);
    Serial.println(F(" s"));
  }
}

void saveEthConfig() {
  ethConfig.magic = CONFIG_MAGIC;
  EEPROM.put(EEPROM_ADDR, ethConfig);
  EEPROM.commit();

  Serial.println(F("Saved Ethernet config to EEPROM:"));
  Serial.print(F("  IP:      ")); Serial.println(uint32ToIP(ethConfig.ip));
  Serial.print(F("  Netmask: ")); Serial.println(uint32ToIP(ethConfig.netmask));
  Serial.print(F("  Gateway: ")); Serial.println(uint32ToIP(ethConfig.gateway));
}

void saveWifiTimeout(uint16_t minutes) {
  EEPROM.write(WIFI_TIMEOUT_EEPROM_OFFSET, (uint8_t)(minutes & 0xFF));
  EEPROM.write(WIFI_TIMEOUT_EEPROM_OFFSET + 1, (uint8_t)(minutes >> 8));
  EEPROM.commit();
  wifiTimeoutMinutes = minutes;
}

void saveDeviceConfig() {
  EEPROM.write(PROTOCOL_EEPROM_OFFSET, deviceProtocol);
  EEPROM.write(PROTOCOL_EEPROM_OFFSET + 1, (uint8_t)(deviceIpRaw & 0xFF));
  EEPROM.write(PROTOCOL_EEPROM_OFFSET + 2, (uint8_t)((deviceIpRaw >> 8) & 0xFF));
  EEPROM.write(PROTOCOL_EEPROM_OFFSET + 3, (uint8_t)((deviceIpRaw >> 16) & 0xFF));
  EEPROM.write(PROTOCOL_EEPROM_OFFSET + 4, (uint8_t)((deviceIpRaw >> 24) & 0xFF));
  EEPROM.commit();
}

void saveTapMode(uint8_t mode) {
  if (mode > TAP_SET_TO_7) return;
  deviceTapMode = mode;
  EEPROM.write(TAP_MODE_EEPROM_OFFSET, mode);
  EEPROM.commit();
}

void saveEncoderStep(uint8_t step) {
  if (step != 1 && step != 2 && step != 5) return;
  encoderStepSize = step;
  EEPROM.write(ENCODER_STEP_EEPROM_OFFSET, step);
  EEPROM.commit();
}

void saveEncoderAutoLockSeconds(uint16_t seconds) {
  if (!(seconds == 0 || seconds == 10 || seconds == 30 || seconds == 300)) return;
  encoderAutoLockSeconds = seconds;
  EEPROM.write(ENCODER_AUTOLOCK_EEPROM_OFFSET, (uint8_t)(seconds & 0xFF));
  EEPROM.write(ENCODER_AUTOLOCK_EEPROM_OFFSET + 1, (uint8_t)(seconds >> 8));
  EEPROM.commit();
}

void saveDisplayCalibration() {
  EEPROM.put(DISPLAY_CAL_EEPROM_OFFSET, displayOffsetX);
  EEPROM.put(DISPLAY_CAL_EEPROM_OFFSET + 2, displayOffsetY);
  EEPROM.commit();
  Serial.print(F("Display calibration: offset "));
  Serial.print(displayOffsetX);
  Serial.print(',');
  Serial.print(displayOffsetY);
  Serial.println(F(" px"));
}

String getHardwareId() {
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char buf[13];
  snprintf(buf, sizeof(buf), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(buf);
}

// -----------------------------
// Ethernet event handler
// -----------------------------

void WiFiEvent(WiFiEvent_t event) {
  switch (event) {
  case ARDUINO_EVENT_ETH_START:
    Serial.println(F("[ETH] Started"));
    if (ethUseStaticConfig) {
      Serial.println(F("[ETH] Applying static IP config in ETH_START event:"));
      Serial.print(F("  IP:      ")); Serial.println(ethStaticIP);
      Serial.print(F("  Netmask: ")); Serial.println(ethStaticMask);
      Serial.print(F("  Gateway: ")); Serial.println(ethStaticGw);
      ETH.config(ethStaticIP, ethStaticGw, ethStaticMask);
    }
    // Set hostname if needed
    ETH.setHostname("remote-controller-eth");
    break;
  case ARDUINO_EVENT_ETH_CONNECTED:
    Serial.println(F("[ETH] Connected"));
    break;
  case ARDUINO_EVENT_ETH_GOT_IP:
    Serial.print(F("[ETH] Got IP: "));
    Serial.println(ETH.localIP());
    Serial.print(F("  Subnet: "));
    Serial.println(ETH.subnetMask());
    Serial.print(F("  Gateway: "));
    Serial.println(ETH.gatewayIP());
    Serial.print(F("  Speed: "));
    Serial.print(ETH.linkSpeed());
    Serial.println(F(" Mbps"));
    ethConnected = true;
#if __has_include("Network.h")
    // Force all TCP (including device client) to use Ethernet only, never WiFi.
    // WiFi may be disabled after timeout; device must use the configured ETH interface.
    if (Network.setDefaultInterface(ETH)) {
      Serial.println(F("  Default interface set to ETH (device TCP uses Ethernet only)."));
    }
#endif
    displayRefreshRequested = true;
    break;
  case ARDUINO_EVENT_ETH_DISCONNECTED:
    Serial.println(F("[ETH] Disconnected"));
    ethConnected = false;
    displayRefreshRequested = true;
    break;
  case ARDUINO_EVENT_ETH_STOP:
    Serial.println(F("[ETH] Stopped"));
    ethConnected = false;
    displayRefreshRequested = true;
    break;
  default:
    break;
  }
}

// -----------------------------
// Setup & Loop
// -----------------------------

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.println(F("Remote Controller Configurator starting..."));
  Serial.print(F("  Hardware ID: ")); Serial.println(getHardwareId());

  // Initialize display: backlight and TFT_eSPI
  pinMode(TFT_BL, OUTPUT);
  digitalWrite(TFT_BL, HIGH); // turn on backlight
  tft.init();
  tft.setRotation(0);
  tft.fillScreen(TFT_BLACK);

  // Load config before drawing the boot screen.
  loadEthConfig();

  // Generate WiFi AP SSID early so we can show it on the boot screen.
  WiFi.mode(WIFI_AP);
  generateApSsidFromMac();
  drawBootScreen();
  delay(1500);

  // Register Ethernet event handler
  WiFi.onEvent(WiFiEvent);

#if __has_include("Network.h")
  Network.begin();  // Required before setDefaultInterface() in ETH_GOT_IP
#endif

  // Configure Ethernet according to saved settings (if any)
  IPAddress cfgIp = uint32ToIP(ethConfig.ip);
  IPAddress cfgMask = uint32ToIP(ethConfig.netmask);
  IPAddress cfgGw = uint32ToIP(ethConfig.gateway);

  if (cfgIp != IPAddress(0, 0, 0, 0)) {
    Serial.println(F("Applying saved static IP configuration to ETH:"));
    Serial.print(F("  IP:      ")); Serial.println(cfgIp);
    Serial.print(F("  Netmask: ")); Serial.println(cfgMask);
    Serial.print(F("  Gateway: ")); Serial.println(cfgGw);
    ethUseStaticConfig = true;
    ethStaticIP = cfgIp;
    ethStaticMask = cfgMask;
    ethStaticGw = cfgGw;
  } else {
    Serial.println(F("No static IP configured for ETH. Using DHCP."));
    ethUseStaticConfig = false;
  }

  // Initial network state
  ethConnected = false;

  // Start Ethernet
  if (!ETH.begin(ETH_PHY_ADDR, ETH_PHY_POWER, ETH_PHY_MDC, ETH_PHY_MDIO, ETH_PHY_TYPE, ETH_CLK_MODE)) {
    Serial.println(F("Failed to start Ethernet (ETH.begin)."));
  } else {
    Serial.println(F("Ethernet initialized (ETH.begin)."));
  }

  // Start WiFi AP mode with DHCP
  WiFi.mode(WIFI_AP);
  bool apOk = WiFi.softAP(AP_SSID, AP_WIFI_PASSWORD);
  if (apOk) apStartMillis = millis();

  if (apOk) {
    Serial.println(F("WiFi AP started."));
    Serial.print(F("  SSID: ")); Serial.println(AP_SSID);
    Serial.print(F("  Password: ")); Serial.println(AP_WIFI_PASSWORD);
    Serial.print(F("  AP IP address: "));
    Serial.println(WiFi.softAPIP());
    // Captive portal: resolve all DNS to this AP so the config page opens when user connects
    dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
    dnsServer.start(53, "*", WiFi.softAPIP());
    Serial.println(F("  Captive portal DNS started (browser may auto-open config)."));
  } else {
    Serial.println(F("Failed to start WiFi AP!"));
  }

  setupWebRoutes(server);
  server.begin();
  Serial.println(F("HTTP server started on port 80."));

  // Over-the-air updates (only app partition is flashed; EEPROM/NVS is untouched)
  ArduinoOTA.setHostname("remote-controller-eth");
  ArduinoOTA.onStart([]() {
    Serial.println(F("OTA Start"));
  });
  ArduinoOTA.onEnd([]() {
    Serial.println(F("OTA End"));
  });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    Serial.printf("OTA Progress: %u%%\r", (progress / (total / 100)));
  });
  ArduinoOTA.onError([](ota_error_t err) {
    Serial.printf("OTA Error %u: ", err);
    if (err == OTA_AUTH_ERROR) Serial.println(F("Auth Failed"));
    else if (err == OTA_BEGIN_ERROR) Serial.println(F("Begin Failed"));
    else if (err == OTA_CONNECT_ERROR) Serial.println(F("Connect Failed"));
    else if (err == OTA_RECEIVE_ERROR) Serial.println(F("Receive Failed"));
    else if (err == OTA_END_ERROR) Serial.println(F("End Failed"));
  });
  ArduinoOTA.begin();
  Serial.println(F("OTA ready (EEPROM settings are preserved across OTA)."));

  // Second UART (TX=17, RX=5) for device communication
  Serial2.begin(UART2_BAUD, SERIAL_8N1, UART2_RX, UART2_TX);
  Serial.print(F("UART2 started on TX=IO17 RX=IO5, "));
  Serial.print(UART2_BAUD);
  Serial.println(F(" baud."));
  nextDevicePollMs = millis();

  // Rotary encoder (IO12=A with internal pull-up, IO39=B with external pull-up, IO36=button with external pull-up)
  pinMode(ENC_A, INPUT_PULLUP);
  pinMode(ENC_B, INPUT);
  pinMode(ENC_SW, INPUT);  // external pull-up on IO36
  lastEncState = ((digitalRead(ENC_A) ? 1 : 0) << 1) | (digitalRead(ENC_B) ? 1 : 0);
  lastButtonState = (digitalRead(ENC_SW) == HIGH);
  Serial.println(F("Rotary encoder on IO12 (A), IO39 (B), IO36 (SW)."));

  // Startup complete: switch from boot screen to main UI now.
  startupUiComplete = true;
  displayRefreshRequested = false;
  updateDisplay();
  Serial.println(F("READY"));
}

static void doTapAction() {
  switch (deviceTapMode) {
    case TAP_MUTE:
      if (deviceMuted < 0) {
        nextDevicePollMs = millis();
      }
      else {
        deviceSetMute(deviceMuted == 0);
        deviceMuted = (deviceMuted == 0) ? 1 : 0;
        updateDisplay();
      }
      break;
    case TAP_SET_TO_7:
      deviceSetLevel(70);
      deviceLevel = 70;
      updateDisplay();
      break;
    case TAP_DISABLED:
    default:
      break;
  }
}

// Poll rotary encoder and button; drive device level and tap action
void pollEncoder() {
  static uint32_t lastEncoderActivityMs = 0;
  static bool lastEncoderLockedForAuto = false;
  uint8_t a = digitalRead(ENC_A) ? 1 : 0;
  uint8_t b = digitalRead(ENC_B) ? 1 : 0;
  uint8_t encState = (a << 1) | b;
  uint8_t idx = (lastEncState << 2) | encState;
  lastEncState = encState;
  int8_t delta = encTable[idx & 0x0F];
  uint32_t now = millis();

  if (delta != 0) {
    encoderPos += delta;
    lastEncoderActivityMs = now;
    if (!encoderLocked) {
      // Accumulate quadrature in quarter-steps and only convert to
      // whole detent steps (±1) once we've seen a full sequence.
      static int8_t encQuarterAccum = 0;
      encQuarterAccum += delta;
      if (encQuarterAccum >= 4) {
        pendingEncoderDelta += 1;
        encQuarterAccum -= 4;
      } else if (encQuarterAccum <= -4) {
        pendingEncoderDelta -= 1;
        encQuarterAccum += 4;
      }
      lastEncoderDeltaMs = now;
    }
  }

  if (!encoderLocked && pendingEncoderDelta != 0) {
    bool settled = (now - lastEncoderDeltaMs) >= ENCODER_SETTLE_MS;
    bool rateLimited = (now - lastEncoderSendMs) >= ENCODER_SEND_INTERVAL_MS;
    int pending = pendingEncoderDelta;
    if (settled || rateLimited) {
      int effective = (deviceLevel >= 0) ? deviceLevel : 50;
      int newLevel = effective + pending * (int)encoderStepSize;
      pendingEncoderDelta = 0;
      lastEncoderSendMs = now;
      if (newLevel < 0) newLevel = 0;
      if (newLevel > 100) newLevel = 100;
      if (newLevel != deviceLevel && deviceSetLevel(newLevel)) {
        deviceLevel = newLevel;
        updateDisplay();
      }
    }
  }

  // --- Debounced encoder button handling (active-low on ENC_SW) ---
  // We keep a separate raw vs. debounced view of the button so that
  // short glitches while turning the knob don't accidentally trigger tap/lock.
  static bool btnRawLast = true;          // last immediate read (true = released)
  static uint32_t btnRawChangedAt = 0;    // when raw state last flipped

  bool btnRaw = (digitalRead(ENC_SW) == HIGH);  // released = true
  if (btnRaw != btnRawLast) {
    btnRawLast = btnRaw;
    btnRawChangedAt = now;
  }

  // Only accept a state change if it has been stable for BTN_DEBOUNCE_MS.
  if ((now - btnRawChangedAt) >= BTN_DEBOUNCE_MS && btnRaw != lastButtonState) {
    bool btn = btnRaw;  // debounced state
    if (!lastButtonState && btn) {
      // Debounced release edge
      uint32_t held = now - btnDownAt;
      lastButtonState = true;
      lastEncoderActivityMs = now;
      if (held >= BTN_DEBOUNCE_MS && held < LONG_PRESS_MS && !longPressFired && !encoderLocked) {
        doTapAction();
      } else {
        updateDisplay();
      }
    } else if (lastButtonState && !btn) {
      // Debounced press edge
      btnDownAt = now;
      longPressFired = false;
      lastButtonState = false;
    }
  }

  // While the button is held down (debounced state = pressed), fire the
  // long-press lock toggle as soon as LONG_PRESS_MS is reached instead of
  // waiting for release.
  if (!lastButtonState && !longPressFired) {
    uint32_t held = now - btnDownAt;
    if (held >= LONG_PRESS_MS) {
      encoderLocked = !encoderLocked;
      // When unlocking, restart the auto-lock timer from now.
      lastEncoderActivityMs = now;
      longPressFired = true;
      updateDisplay();
    }
  }

  // Auto-lock after inactivity when enabled.
  // If timeout is set and we are currently unlocked, lock after N seconds without encoder activity.
  if (encoderAutoLockSeconds > 0) {
    if (!encoderLocked) {
      if (lastEncoderLockedForAuto) {
        // We just transitioned from locked to unlocked previously; ensure timer is initialized.
        lastEncoderLockedForAuto = false;
        lastEncoderActivityMs = now;
      }
      if (lastEncoderActivityMs == 0) lastEncoderActivityMs = now;
      if ((uint32_t)(now - lastEncoderActivityMs) >= (uint32_t)encoderAutoLockSeconds * 1000UL) {
        encoderLocked = true;
        lastEncoderLockedForAuto = true;
        updateDisplay();
      }
    } else {
      lastEncoderLockedForAuto = true;
    }
  }
}

// -----------------------------
// Hardware Test (triggered by "HARDWARE_TEST" on Serial)
// -----------------------------

static void runHardwareTest() {
  Serial.println();
  Serial.println(F("=== HARDWARE TEST ==="));

  // ----- 1. Display test -----
  Serial.println(F("[1] Display test..."));
  tft.setRotation(0);
  tft.fillScreen(TFT_RED);
  delay(500);
  tft.fillScreen(TFT_GREEN);
  delay(500);
  tft.fillScreen((uint16_t)0x001F);  // blue (RGB565)
  delay(500);
  tft.fillScreen(TFT_WHITE);
  delay(500);
  tft.fillScreen(TFT_BLACK);
  // Quickly alternating checkerboard to reveal pixel defects / ghosting
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextSize(1);
  const int cell = 12;  // 20x20 grid of 12x12 px cells over 240x240
  for (int frame = 0; frame < 20; ++frame) {
    bool invert = (frame & 1);
    for (int gy = 0; gy < 240; gy += cell) {
      for (int gx = 0; gx < 240; gx += cell) {
        bool whiteCell = (((gx / cell) + (gy / cell)) & 1) ^ invert;
        uint16_t color = whiteCell ? TFT_WHITE : TFT_BLACK;
        tft.fillRect(gx, gy, cell, cell, color);
      }
    }
    delay(60);
  }
  // Small, centered label so it does not dominate the pattern
  lcdCenterText(F("Display test"), 120, 1);
  delay(700);
  tft.fillScreen(TFT_BLACK);
  Serial.println(F("    Display: color fills + fast checkerboard (visual check)"));

  // ----- 2. Ethernet test (10.10.10.1/24, ICMP ping 10.10.10.10) -----
  Serial.println(F("[2] Ethernet test..."));
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextSize(1);
  lcdCenterText(F("Ethernet test"), 85, 1);
  lcdCenterText(F("Pinging 10.10.10.10"), 120, 1);
  const IPAddress testIP(10, 10, 10, 1);
  const IPAddress testGW(10, 10, 10, 10);
  const IPAddress testMask(255, 255, 255, 0);
  const IPAddress pingTarget(10, 10, 10, 10);

  ETH.config(testIP, testGW, testMask);
  delay(2000);

  bool linkUp = (ETH.linkUp());
  Serial.print(F("    Link: ")); Serial.println(linkUp ? F("UP") : F("DOWN"));

  bool pingOk = false;
  if (linkUp) {
    // Use ICMP echo via ESP32Ping so result matches a real \"ping\".
    pingOk = Ping.ping(pingTarget, 4);
    Serial.print(F("    Ping 10.10.10.10 (ICMP): ")); Serial.println(pingOk ? F("OK") : F("FAIL (no reply)"));
  } else {
    Serial.println(F("    Ping: N/A (no link)"));
  }
  lcdCenterText(linkUp ? (pingOk ? F("Ping OK") : F("Ping FAIL")) : F("No link"), 155, 1);
  delay(700);

  // ----- 3. Rotary encoder test (pins: ENC_A=39, ENC_B=12, ENC_SW=36) -----
  Serial.println(F("[3] Rotary encoder test (3 x 5 s, pins 39/12/36)..."));
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextSize(1);

  bool leftOk = false, rightOk = false, btnOk = false;

  // Helper: read current quadrature state from ENC_A (39) and ENC_B (36)
  auto readEncState = []() -> uint8_t {
    uint8_t a = (digitalRead(ENC_A) != 0) ? 1u : 0u;
    uint8_t b = (digitalRead(ENC_B) != 0) ? 1u : 0u;
    return (a << 1) | b;
  };
  // Stabilize encoder state (discard any transient) before starting a step
  auto stabilizeEncState = [&readEncState]() -> uint8_t {
    uint8_t s = readEncState();
    delay(15);
    s = readEncState();
    delay(15);
    return readEncState();
  };

  // Step 1: Rotate LEFT only (negative delta on A/B). Wrong direction does not pass.
  tft.setCursor(20, 80);
  tft.print(F("Rotate LEFT"));
  tft.setCursor(20, 110);
  tft.print(F("(5 s)"));
  {
    uint8_t encSt = stabilizeEncState();
    const uint32_t endMs = millis() + 5000;
    while (millis() < endMs && !leftOk) {
      uint8_t encState = readEncState();
      uint8_t idx = (encSt << 2) | encState;
      encSt = encState;
      int8_t delta = encTable[idx & 0x0F];
      if (delta < 0) leftOk = true;  // only left (CCW) passes; right (CW) ignored
      delay(5);
    }
  }
  Serial.print(F("    Encoder rotate left (pins 39/12): ")); Serial.println(leftOk ? F("OK") : F("TIMEOUT"));

  // Step 2: Rotate RIGHT only (positive delta on A/B). Wrong direction does not pass.
  tft.fillScreen(TFT_BLACK);
  tft.setCursor(20, 80);
  tft.print(F("Rotate RIGHT"));
  tft.setCursor(20, 110);
  tft.print(F("(5 s)"));
  {
    uint8_t encSt = stabilizeEncState();
    const uint32_t endMs = millis() + 5000;
    while (millis() < endMs && !rightOk) {
      uint8_t encState = readEncState();
      uint8_t idx = (encSt << 2) | encState;
      encSt = encState;
      int8_t delta = encTable[idx & 0x0F];
      if (delta > 0) rightOk = true;  // only right (CW) passes; left (CCW) ignored
      delay(5);
    }
  }
  Serial.print(F("    Encoder rotate right (pins 39/12): ")); Serial.println(rightOk ? F("OK") : F("TIMEOUT"));

  // Step 3: Press button on ENC_SW (pin 36). Pass on any HIGH/LOW transition (press or release).
  tft.fillScreen(TFT_BLACK);
  tft.setCursor(20, 80);
  tft.print(F("Press BUTTON"));
  tft.setCursor(20, 110);
  tft.print(F("(5 s)"));
  {
    pinMode(ENC_SW, INPUT_PULLUP);
    delay(300);
    int lastState = digitalRead(ENC_SW);  // HIGH = released, LOW = pressed
    const uint32_t endMs = millis() + 5000;
    while (millis() < endMs && !btnOk) {
      int state = digitalRead(ENC_SW);
      if (state != lastState) {
        btnOk = true;
        break;
      }
      lastState = state;
      delay(5);
    }
  }
  Serial.print(F("    Encoder button (pin 36): ")); Serial.println(btnOk ? F("OK") : F("TIMEOUT"));
  tft.fillScreen(TFT_BLACK);

  // ----- 4. UART2 loopback test -----
  Serial.println(F("[4] UART2 (Serial2) loopback test..."));
  tft.fillScreen(TFT_BLACK);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.setTextSize(1);
  lcdCenterText(F("UART2 test"), 95, 1);
  lcdCenterText(F("Loopback in progress"), 125, 1);
  const char *uart2TestStr = "HARDWARE_TEST_UART2";
  const size_t uart2TestLen = strlen(uart2TestStr);
  Serial2.flush();
  while (Serial2.available()) Serial2.read();

  Serial2.print(uart2TestStr);
  Serial2.print(F("\r\n"));

  char rxb[64];
  size_t rxn = 0;
  const uint32_t uart2Timeout = millis() + 3000;
  bool uart2Ok = false;

  while (millis() < uart2Timeout) {
    while (Serial2.available()) {
      char c = (char)Serial2.read();
      if (c == '\r' || c == '\n') {
        rxb[rxn] = '\0';
        if (rxn > 0 && strcmp(rxb, uart2TestStr) == 0) uart2Ok = true;
        rxn = 0;
      } else if (rxn < sizeof(rxb) - 1) {
        rxb[rxn++] = c;
      }
    }
    if (uart2Ok) break;
    delay(10);
  }
  Serial.print(F("    UART2 loopback: ")); Serial.println(uart2Ok ? F("OK") : F("FAIL (no echo received)"));
  lcdCenterText(uart2Ok ? F("UART2 OK") : F("UART2 FAIL"), 155, 1);
  delay(700);

  // ----- Report summary -----
  Serial.println();
  Serial.println(F("=== HARDWARE TEST RESULTS ==="));
  Serial.println(F("Display:    patterns drawn (visual check)"));
  Serial.print(F("Ethernet:   Link ")); Serial.print(linkUp ? F("UP") : F("DOWN"));
  Serial.print(F(", Ping 10.10.10.10 ")); Serial.println(linkUp ? (pingOk ? F("OK") : F("FAIL")) : F("N/A"));
  Serial.print(F("Encoder:    left ")); Serial.print(leftOk ? F("OK"): F("TIMEOUT"));
  Serial.print(F(", right ")); Serial.print(rightOk ? F("OK") : F("TIMEOUT"));
  Serial.print(F(", button ")); Serial.println(btnOk ? F("OK") : F("TIMEOUT"));
  Serial.print(F("UART2:      ")); Serial.println(uart2Ok ? F("OK") : F("FAIL"));
  const bool ethernetPass = linkUp && pingOk;
  const bool encoderPass = leftOk && rightOk && btnOk;
  const bool rs232Pass = uart2Ok;
  const bool displayPass = true;  // Display test is validated visually by the operator.
  const bool overallPass = ethernetPass && encoderPass && rs232Pass && displayPass;
  const String hardwareId = getHardwareId();
  Serial.print(F("TEST_RESULT:{\"hardware_id\":\""));
  Serial.print(hardwareId);
  Serial.print(F("\",\"rs232\":\""));
  Serial.print(rs232Pass ? F("pass") : F("fail"));
  Serial.print(F("\",\"ethernet\":\""));
  Serial.print(ethernetPass ? F("pass") : F("fail"));
  Serial.print(F("\",\"encoder\":\""));
  Serial.print(encoderPass ? F("pass") : F("fail"));
  Serial.print(F("\",\"display\":\""));
  Serial.print(displayPass ? F("pass") : F("fail"));
  Serial.print(F("\",\"overall\":\""));
  Serial.print(overallPass ? F("pass") : F("fail"));
  Serial.print(F("\",\"wifi\":{\"ssid\":\""));
  Serial.print(AP_SSID);
  Serial.print(F("\",\"password\":\""));
  Serial.print(AP_WIFI_PASSWORD);
  Serial.print(F("\",\"security\":\"WPA\"}}\r\n"));
  Serial.println(F("=== END HARDWARE TEST ==="));
  Serial.println(F("Rebooting in 2 s..."));
  delay(2000);
  ESP.restart();
}

// Handle HARDWARE_TEST over USB Serial
static void processSerialCommand() {
  static char cmdBuf[64];
  static int cmdLen = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (cmdLen > 0) {
        cmdBuf[cmdLen] = '\0';
        while (cmdLen > 0 && (cmdBuf[cmdLen - 1] == ' ' || cmdBuf[cmdLen - 1] == '\t')) cmdBuf[--cmdLen] = '\0';
        if (strcmp(cmdBuf, "HARDWARE_TEST") == 0) {
          runHardwareTest();
          return;
        }
        cmdLen = 0;
      }
    } else if (cmdLen < (int)sizeof(cmdBuf) - 1) {
      cmdBuf[cmdLen++] = c;
    }
  }
}

void loop() {
  ArduinoOTA.handle();
  dnsServer.processNextRequest();
  if (startupUiComplete && displayRefreshRequested) {
    displayRefreshRequested = false;
    updateDisplay();
  }

  // Auto-disable WiFi AP after configured minutes
  if (wifiTimeoutMinutes > 0 && !wifiApDisabled &&
      (millis() - apStartMillis >= (uint32_t)wifiTimeoutMinutes * 60000UL)) {
    WiFi.softAPdisconnect(true);
    wifiApDisabled = true;
    Serial.println(F("WiFi AP disabled (timeout)."));
  }

  server.handleClient();

  // Device: maintain connection, read responses, then send pending writes,
  // and only poll when no write is waiting to be sent.
  if (isDeviceEthernet()) {
    deviceTcpConnect();
    pollDeviceRxTcp();
  } else if (isDeviceSerial()) {
    pollDeviceRxSerial();
  }

  pollEncoder();
  processSerialCommand();
  deviceServicePendingWrite();
  deviceServicePoll();
  delay(1);
}

