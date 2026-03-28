/*
 * Web UI: config page, save handlers, OTA update.
 */

#include "webui.h"
#include "webui_shared.h"
#include <Update.h>
#include <ESP.h>
#include <ETH.h>
#include <WiFi.h>

// -----------------------------
// HTML pages
// -----------------------------

static String htmlPage() {
  IPAddress currentIP = uint32ToIP(ethConfig.ip);
  IPAddress currentMask = uint32ToIP(ethConfig.netmask);
  IPAddress currentGw = uint32ToIP(ethConfig.gateway);
  IPAddress deviceIP = uint32ToIP(deviceIpRaw);

  IPAddress ethIP = ETH.localIP();
  IPAddress ethMask = ETH.subnetMask();
  IPAddress ethGw = ETH.gatewayIP();

  String html = F(
      "<!DOCTYPE html>"
      "<html><head><meta charset='utf-8'/>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'/>"
      "<title>Remote Controller Config</title>"
      "<style>"
      "body{font-family:Arial,Helvetica,sans-serif;margin:20px;background:#f5f5f5;color:#333;}"
      ".card{max-width:520px;margin:auto;background:#fff;padding:24px;border-radius:8px;box-shadow:0 2px 8px rgba(0,0,0,0.08);}"
      "h1{font-size:20px;margin:0 0 20px 0;}"
      "fieldset{border:1px solid #ddd;border-radius:6px;margin-bottom:16px;padding:12px 14px;}"
      "legend{font-weight:bold;padding:0 8px;color:#555;}"
      "label{display:block;margin-top:10px;font-weight:bold;font-size:13px;}"
      "label:first-of-type{margin-top:0;}"
      "input[type=text],input[type=number],select{width:100%;padding:8px;margin-top:4px;box-sizing:border-box;border-radius:4px;border:1px solid #ccc;font-size:14px;}"
      "button{margin-top:16px;padding:10px 20px;border:none;border-radius:4px;background:#007bff;color:#fff;font-weight:bold;cursor:pointer;font-size:14px;}"
      "button:hover{background:#0056b3;}"
      ".status{font-size:13px;color:#666;margin-top:16px;padding-top:16px;border-top:1px solid #eee;}"
      ".status span{display:block;margin-bottom:4px;}"
      ".status a{color:#007bff;}"
      "</style>"
      "</head><body><div class='card'>"
      "<h1>Remote Controller Config</h1>"
      "<form method='POST' action='/save'>");

  html += F("<fieldset><legend>Board Ethernet</legend>"
            "<label>Static IP (0.0.0.0 = DHCP)</label>"
            "<input type='text' name='ip' value='");
  html += ipToString(currentIP);
  html += F("'>"
            "<label>Netmask</label>"
            "<input type='text' name='netmask' value='");
  html += ipToString(currentMask);
  html += F("'>"
            "<label>Gateway</label>"
            "<input type='text' name='gateway' value='");
  html += ipToString(currentGw);
  html += F("'></fieldset>");

  html += F("<fieldset><legend>Device connection</legend>"
            "<label>Transport</label>"
            "<select name='device_protocol'>"
            "<option value='0'");
  if (deviceProtocol == PROTOCOL_SERIAL) html += F(" selected");
  html += F(">Serial (RS-232)</option>"
            "<option value='1'");
  if (deviceProtocol == PROTOCOL_ETHERNET) html += F(" selected");
  html += F(">Ethernet (TCP)</option>"
            "</select>"
            "<label>Device IP address (Ethernet only)</label>"
            "<input type='text' name='device_ip' placeholder='e.g. 192.168.1.100' value='");
  html += ipToString(deviceIP);
  html += F("'></fieldset>");

  html += F("<fieldset><legend>WiFi</legend>"
            "<label>Disable WiFi AP after</label>"
            "<select name='wifi_timeout'>");
  const uint16_t opts[] = { 0, 5, 15, 120, 360 };
  const char* labels[] = { "Never", "5 minutes", "15 minutes", "120 minutes", "6 hours" };
  for (int i = 0; i < 5; i++) {
    html += F("<option value='");
    html += String(opts[i]);
    if (wifiTimeoutMinutes == opts[i]) html += F("' selected>");
    else html += F("'>");
    html += labels[i];
    html += F("</option>");
  }
  html += F("</select></fieldset>");

  html += F("<fieldset><legend>Encoder</legend>"
            "<label>Tap behaviour (encoder button short-press)</label>"
            "<select name='tap_mode'>"
            "<option value='0'");
  if (deviceTapMode == TAP_DISABLED) html += F(" selected");
  html += F(">Disabled</option>"
            "<option value='1'");
  if (deviceTapMode == TAP_MUTE) html += F(" selected");
  html += F(">Mute</option>"
            "<option value='2'");
  if (deviceTapMode == TAP_SET_TO_7) html += F(" selected");
  html += F(">Set to 7</option>"
            "</select>"
            "<label>Rotary encoder sensitivity (step size)</label>"
            "<select name='encoder_step'>");
  for (int i = 0; i < ENCODER_STEP_OPTIONS_COUNT; i++) {
    int v = ENCODER_STEP_OPTIONS[i];
    html += F("<option value='");
    html += String(v);
    if (encoderStepSize == (uint8_t)v) html += F("' selected>");
    else html += F("'>");
    html += String(v);
    html += F("</option>");
  }
  html += F("</select></fieldset>");

  html += F("<fieldset><legend>Encoder lock</legend>"
            "<label>Automatically lock encoder after</label>"
            "<select name='encoder_autolock'>");
  const uint16_t lockOpts[] = { 0, 10, 30, 300 };
  const char* lockLabels[] = { "Never", "10 seconds", "30 seconds", "5 minutes" };
  for (int i = 0; i < 4; i++) {
    html += F("<option value='");
    html += String(lockOpts[i]);
    if (encoderAutoLockSeconds == lockOpts[i]) html += F("' selected>");
    else html += F("'>");
    html += lockLabels[i];
    html += F("</option>");
  }
  html += F("</select></fieldset>");

  html += F("<fieldset><legend>Display calibration</legend>"
            "<p style='margin:0 0 10px 0;font-size:12px;color:#666;'>Adjust if the display is off-center after mounting.</p>"
            "<label>Display offset X (pixels)</label>"
            "<input type='number' name='display_offset_x' min='-120' max='120' value='");
  html += String(displayOffsetX);
  html += F("'>"
            "<label>Display offset Y (pixels)</label>"
            "<input type='number' name='display_offset_y' min='-120' max='120' value='");
  html += String(displayOffsetY);
  html += F("'>"
            "</fieldset>"
            "<button type='submit'>Save &amp; Restart</button>"
            "</form>");

  html += F("<div class='status'><strong>Status</strong>");
  html += F("<span>Link: ");
  html += ethConnected ? "UP" : "DOWN";
  html += F("</span><span>IP: ");
  html += ethIP.toString();
  html += F("</span><span>Netmask: ");
  html += ethMask.toString();
  html += F("</span><span>Gateway: ");
  html += ethGw.toString();
  html += F("</span><span>Hardware ID: ");
  html += getHardwareId();
  html += F("</span><span>WiFi SSID: ");
  html += (AP_SSID[0] != '\0') ? AP_SSID : "(AP off)";
  html += F("</span><span>WiFi password: ");
  html += AP_WIFI_PASSWORD;
  html += F("</span><span>Firmware: ");
  html += FIRMWARE_VERSION;
  html += F("</span><span><a href='/update'>Firmware update (OTA)</a></span></div></div></body></html>");

  return html;
}

// -----------------------------
// Helpers
// -----------------------------

static bool parseIP(const String &str, IPAddress &out) {
  return out.fromString(str);
}

// -----------------------------
// Handlers
// -----------------------------

static void handleRoot() {
  server.send(200, "text/html", htmlPage());
}

static void handleSave() {
  if (!server.hasArg("ip") || !server.hasArg("netmask") || !server.hasArg("gateway")) {
    server.send(400, "text/plain", "Missing parameters");
    return;
  }

  String ipStr = server.arg("ip");
  String nmStr = server.arg("netmask");
  String gwStr = server.arg("gateway");

  IPAddress ip, nm, gw;

  if (!ipStr.length() || !parseIP(ipStr, ip)) {
    ip = IPAddress(0, 0, 0, 0);
  }
  if (!nmStr.length() || !parseIP(nmStr, nm)) {
    nm = IPAddress(0, 0, 0, 0);
  }
  if (!gwStr.length() || !parseIP(gwStr, gw)) {
    gw = IPAddress(0, 0, 0, 0);
  }

  ethConfig.ip = ipToUint32(ip);
  ethConfig.netmask = ipToUint32(nm);
  ethConfig.gateway = ipToUint32(gw);

  saveEthConfig();

  int to = server.arg("wifi_timeout").toInt();
  if (to == 0 || to == 5 || to == 15 || to == 120 || to == 360) {
    saveWifiTimeout((uint16_t)to);
    Serial.print(F("WiFi timeout set to ")); Serial.print(to); Serial.println(to ? F(" min") : F(" (never)"));
  }

  int proto = server.arg("device_protocol").toInt();
  if (proto == PROTOCOL_SERIAL || proto == PROTOCOL_ETHERNET) {
    deviceProtocol = (uint8_t)proto;
    IPAddress deviceIp;
    if (server.hasArg("device_ip") && parseIP(server.arg("device_ip"), deviceIp))
      deviceIpRaw = ipToUint32(deviceIp);
    else
      deviceIpRaw = 0;
    saveDeviceConfig();
    Serial.print(F("Device transport: "));
    Serial.println(deviceProtocol == PROTOCOL_SERIAL ? F("Serial") : F("Ethernet"));
  }

  int tap = server.arg("tap_mode").toInt();
  if (tap >= 0 && tap <= TAP_SET_TO_7) {
    saveTapMode((uint8_t)tap);
    Serial.print(F("Tap mode: ")); Serial.println(tap);
  }
  int step = server.arg("encoder_step").toInt();
  if (step == 1 || step == 2 || step == 5) {
    saveEncoderStep((uint8_t)step);
    Serial.print(F("Encoder step: ")); Serial.println(step);
  }

  int autolock = server.arg("encoder_autolock").toInt();
  if (autolock == 0 || autolock == 10 || autolock == 30 || autolock == 300) {
    saveEncoderAutoLockSeconds((uint16_t)autolock);
    Serial.print(F("Encoder auto-lock: "));
    Serial.println(autolock ? (String(autolock) + " s") : String("(never)"));
  }

  if (server.hasArg("display_offset_x") && server.hasArg("display_offset_y")) {
    int ox = server.arg("display_offset_x").toInt();
    int oy = server.arg("display_offset_y").toInt();
    if (ox >= -120 && ox <= 120) displayOffsetX = (int16_t)ox;
    if (oy >= -120 && oy <= 120) displayOffsetY = (int16_t)oy;
    saveDisplayCalibration();
  }

  Serial.println(F("Config saved. Rebooting to apply..."));
  // The device reboots immediately after saving. Redirecting right away causes
  // the browser to hit "/" while the ESP is still down, showing a load error.
  // Instead, return a small page that waits and retries for up to 30 seconds.
  server.send(200, "text/html",
    F("<!DOCTYPE html><html><head><meta charset='utf-8'/>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'/>"
      "<title>Saving…</title>"
      "<style>"
      "body{font-family:Arial,Helvetica,sans-serif;margin:20px;background:#f5f5f5;color:#333;}"
      ".card{max-width:520px;margin:auto;background:#fff;padding:24px;border-radius:8px;box-shadow:0 2px 8px rgba(0,0,0,0.08);}"
      "h1{font-size:20px;margin:0 0 10px 0;}"
      "p{margin:8px 0;color:#555;}"
      ".small{font-size:13px;color:#777;}"
      "</style></head><body><div class='card'>"
      "<h1>Saved. Rebooting…</h1>"
      "<p>Waiting for the device to come back (up to <strong>30 seconds</strong>)…</p>"
      "<p class='small' id='s'>Reconnecting…</p>"
      "<p class='small'>If the page does not load within 30 seconds, you might need to reconnect to the device WiFi and then refresh.</p>"
      "<script>"
      "(function(){"
      "var start=Date.now();"
      "var statusEl=document.getElementById('s');"
      "function tick(){"
      "  var elapsed=Math.floor((Date.now()-start)/1000);"
      "  var left=Math.max(0,30-elapsed);"
      "  statusEl.textContent='Reconnecting… ('+left+'s)';"
      "  fetch('/',{cache:'no-store'}).then(function(r){"
      "    if(r && r.ok){ window.location.href='/'; return; }"
      "    throw new Error('not ready');"
      "  }).catch(function(){"
      "    if(elapsed>=30){ statusEl.textContent='Still not responding. Reconnect to WiFi (if needed) and refresh.'; return; }"
      "    setTimeout(tick,5000);"
      "  });"
      "}"
      "setTimeout(tick,1200);"
      "})();"
      "</script>"
      "</div></body></html>"));

  delay(250);
  ESP.restart();
}

static void handleNotFound() {
  if (server.method() == HTTP_GET) {
    server.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/");
    server.send(302, "text/plain", "");
    return;
  }
  String message = "File Not Found\n\n";
  message += "URI: ";
  message += server.uri();
  message += "\nMethod: ";
  message += (server.method() == HTTP_GET) ? "GET" : "POST";
  message += "\nArguments: ";
  message += server.args();
  message += "\n";
  for (uint8_t i = 0; i < server.args(); i++) {
    message += " " + server.argName(i) + ": " + server.arg(i) + "\n";
  }
  server.send(404, "text/plain", message);
}

// -----------------------------
// OTA update
// -----------------------------

static bool otaUpdateSuccess = false;

static void handleUpdateGet() {
  server.send(200, "text/html",
    F("<!DOCTYPE html><html><head><meta charset='utf-8'/><meta name='viewport' content='width=device-width,initial-scale=1'/>"
      "<title>Firmware Update</title>"
      "<style>body{font-family:Arial;margin:20px;background:#f5f5f5;}.card{max-width:480px;margin:auto;background:#fff;padding:20px;border-radius:8px;box-shadow:0 2px 6px rgba(0,0,0,0.1);}"
      "h1{font-size:22px;} label{display:block;margin-top:12px;font-weight:bold;} input[type=file]{margin-top:6px;}"
      "button{margin-top:16px;padding:10px 16px;border:none;border-radius:4px;background:#28a745;color:#fff;font-weight:bold;cursor:pointer;} button:hover{background:#218838;} .warn{color:#856404;margin-top:12px;}</style></head><body><div class='card'>"
      "<h1>Firmware update</h1>"
      "<p>Upload a <strong>.bin</strong> file.</p>"
      "<form method='POST' action='/update' enctype='multipart/form-data'>"
      "<label>Firmware file</label><input type='file' name='firmware' accept='.bin' required>"
      "<button type='submit'>Upload and reboot</button></form>"
      "<p class='warn'>Do not power off during upload. The device will reboot when done.</p>"
      "<p><a href='/'>Back to config</a></p></div></body></html>"));
}

static void handleUpdateUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    otaUpdateSuccess = false;
    Serial.print(F("OTA: Start ")); Serial.println(upload.filename);
    size_t size = (upload.totalSize > 0) ? upload.totalSize : UPDATE_SIZE_UNKNOWN;
    if (!Update.begin(size, U_FLASH)) {
      Update.printError(Serial);
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
      Update.printError(Serial);
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (Update.end(true)) {
      Serial.println(F("OTA: Success, rebooting."));
      otaUpdateSuccess = true;
    } else {
      Update.printError(Serial);
    }
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    Serial.println(F("OTA: Aborted."));
  }
}

static void handleUpdatePost() {
  if (otaUpdateSuccess) {
    server.send(200, "text/html",
      F("<!DOCTYPE html><html><head><meta charset='utf-8'/><meta http-equiv='refresh' content='15;url=/'>"
        "<title>Update OK</title></head><body><div style='font-family:Arial;margin:20px;'>"
        "<h1>Update successful</h1><p>Device is rebooting. Settings were preserved.</p>"
        "<p>This page will refresh; reconnect to the AP if needed.</p></div></body></html>"));
    delay(500);
    ESP.restart();
  } else {
    server.send(500, "text/plain", "Update failed. Check serial monitor for errors.");
  }
}

// -----------------------------
// Public API
// -----------------------------

void setupWebRoutes(WebServer &srv) {
  srv.on("/", HTTP_GET, handleRoot);
  srv.on("/index.html", HTTP_GET, handleRoot);
  srv.on("/save", HTTP_POST, handleSave);
  srv.on("/update", HTTP_GET, handleUpdateGet);
  srv.on("/update", HTTP_POST, handleUpdatePost, handleUpdateUpload);
  srv.on("/favicon.ico", HTTP_GET, []() { server.send(204, "text/plain", ""); });
  String redirectRoot = "http://" + WiFi.softAPIP().toString() + "/";
  srv.on("/generate_204", HTTP_GET, [redirectRoot]() { server.sendHeader("Location", redirectRoot); server.send(302, "text/plain", ""); });
  srv.on("/hotspot-detect.html", HTTP_GET, [redirectRoot]() { server.sendHeader("Location", redirectRoot); server.send(302, "text/plain", ""); });
  srv.on("/library/test/success.html", HTTP_GET, [redirectRoot]() { server.sendHeader("Location", redirectRoot); server.send(302, "text/plain", ""); });
  srv.on("/connecttest.txt", HTTP_GET, [redirectRoot]() { server.sendHeader("Location", redirectRoot); server.send(302, "text/plain", ""); });
  srv.on("/ncsi.txt", HTTP_GET, [redirectRoot]() { server.sendHeader("Location", redirectRoot); server.send(302, "text/plain", ""); });
  srv.onNotFound(handleNotFound);
}
