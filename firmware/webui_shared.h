#ifndef WEBUI_SHARED_H
#define WEBUI_SHARED_H

#include <Arduino.h>
#include <IPAddress.h>
#include <WebServer.h>

struct EthConfig {
  uint32_t magic;
  uint32_t ip;
  uint32_t netmask;
  uint32_t gateway;
};

// Transport to the connected device (serial or Ethernet TCP).
#define PROTOCOL_SERIAL   0
#define PROTOCOL_ETHERNET 1

// WiFi AP: SSID is unique per device (MAC-derived); password is fixed for all units.
#define AP_WIFI_PASSWORD "remotecontroller"
extern char AP_SSID[32];

enum TapMode : uint8_t { TAP_DISABLED = 0, TAP_MUTE = 1, TAP_SET_TO_7 = 2 };

extern const int ENCODER_STEP_OPTIONS[];
extern const int ENCODER_STEP_OPTIONS_COUNT;
extern const char FIRMWARE_VERSION[];

extern WebServer server;
extern EthConfig ethConfig;
extern bool ethConnected;
extern uint16_t wifiTimeoutMinutes;
extern uint8_t deviceProtocol;
extern uint32_t deviceIpRaw;
extern uint8_t deviceTapMode;
extern uint8_t encoderStepSize;
extern uint16_t encoderAutoLockSeconds;
extern int16_t displayOffsetX;
extern int16_t displayOffsetY;

IPAddress uint32ToIP(uint32_t ipRaw);
uint32_t ipToUint32(const IPAddress &ip);
String ipToString(const IPAddress &ip);
String getHardwareId();

void saveEthConfig();
void saveWifiTimeout(uint16_t minutes);
void saveDeviceConfig();
void saveTapMode(uint8_t mode);
void saveEncoderStep(uint8_t step);
void saveEncoderAutoLockSeconds(uint16_t seconds);
void saveDisplayCalibration();

#endif
