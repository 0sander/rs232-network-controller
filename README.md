# RS-232 over WiFi / Ethernet Controller

An open-hardware **Remote Controller** board for driving equipment over **RS-232** or **TCP** from your network, built around a **WT32-ETH01** module (ESP32 + WiFi + 100 Mbit Ethernet), a round **LCD**, a rotary encoder, and a **MAX3232** line driver.

Free to use, modify and sell — for hobby or commercial projects.

---

## What this is

A proof-of-concept board that sits between your network and a serial or Ethernet-controllable device:

- **Board networking:** wired Ethernet and a WiFi access point (for configuration and OTA)
- **Device link:** RS-232 (±10 V via MAX3232) **or** TCP to a device IP — selectable in firmware
- **Local UI:** round 240×240 LCD, rotary encoder, and push button for level/mute control
- **Remote setup:** HTML configuration page served over HTTP when you join the board's WiFi AP

The reference firmware sends plain-text level/mute commands at 9600 8N1 (serial) or on TCP port 61408 (Ethernet). The default command set targets a CP-class cinema processor (`sys.fader` / `sys.mute`); the parser is easy to retarget for other text protocols.

---

## Features

- **WiFi AP** on boot — SSID `REMOTE-CONTROL-XXXXXX` (MAC-derived), static password `remotecontroller`; optional auto-shutoff after 5 min – 6 h
- **Captive portal** — phones often open the config page automatically when you connect to the AP
- **Ethernet (RJ45)** — static IP or DHCP for the board; used for OTA and reaching the web UI on the LAN
- **Device transport** — serial (UART2 → MAX3232) or Ethernet TCP to a configured device IP
- **Local control** — encoder adjusts level; short press: mute toggle, jump to 7.0, or no-op (configurable); long press: lock/unlock encoder; optional auto-lock after inactivity
- **Web config** (`GET /`) — board Ethernet, device transport, WiFi timeout, encoder/tap options, display calibration; `POST /save` persists settings and reboots
- **OTA update** (`GET /update`) — upload a `.bin` from the browser
- **Settings in emulated EEPROM** — survive power cycle and OTA (app partition only is replaced)
- **USB serial** — send `HARDWARE_TEST` for a display / Ethernet / encoder / UART2 bench check

---

## Hardware

### Bill of materials (core)

| Part           | Notes                                                                |
| -------------- | -------------------------------------------------------------------- |
| WT32-ETH01     | ESP32 module with on-board 100 Mbit Ethernet PHY (LAN8720) + WiFi    |
| MAX3232        | 3.3 V RS-232 line driver / receiver, with 4× 100 nF charge-pump caps |
| Round LCD      | 240×240 SPI display (GC9A01)                                         |
| Rotary encoder | EC11-style with integrated push button                               |
| DB9 male       | RS-232 connector (or screw terminal, depending on your build)        |
| 5 V supply     | external 5 V regulator                                               |

### PCB

Prototype Gerbers for a 2-layer board are in [`gerber/`](gerber/).

> **This is a proof-of-concept design only.** Nothing here has been through production build or systematic validation. Verify the design against your own requirements before manufacturing. See [Project status & limitations](#project-status--limitations) and the [Disclaimer](#disclaimer) below.

> **Schematic files:** the editable schematic / PCB project files are not in this repository yet. If you need them, open an issue on this repository or reach out via my GitHub profile.

### RS-232 pinout

The MAX3232 sits between the WT32-ETH01's 3.3 V UART and the DB9. Wiring follows standard DCE conventions:

| DB9 pin | Signal | MAX3232 side |
| ------- | ------ | ------------ |
| 2       | RX     | T1OUT        |
| 3       | TX     | R1IN         |
| 5       | GND    | GND          |

**UART2 (firmware defaults):** TX = GPIO 17, RX = GPIO 5, 9600 8N1.

---

## Firmware

Source lives in [`firmware/`](firmware/) (`main.cpp`, `webui_shared.cpp`). Arduino framework on ESP32.

### Device transport

| Mode | Connection | When to use |
| ---- | ---------- | ----------- |
| Serial | RS-232 via MAX3232 (UART2, GPIO 17/5) | Device has a local serial port |
| Ethernet | TCP to configured device IP, port 61408 | Device exposes an ASCII command port on the LAN |

WiFi and Ethernet on the WT32-ETH01 are for **this board** (web config, OTA, ArduinoOTA). The controlled device is reached over RS-232 or TCP — not over the board's WiFi link.

### Dependencies

Managed automatically by PlatformIO (see [`platformio.ini`](platformio.ini)):

- [TFT_eSPI](https://github.com/Bodmer/TFT_eSPI) — GC9A01 display (pins in [`lib/tft_espi_config/User_Setup.h`](lib/tft_espi_config/User_Setup.h))
- [ESP32Ping](https://github.com/marian-craciunescu/ESP32Ping) — used by the hardware test
- Arduino-ESP32 bundled libraries: `WiFi`, `WebServer`, `DNSServer`, `ETH`, `EEPROM`, `ArduinoOTA`, `Update`, `SPI`

### Build (PlatformIO)

From the repository root (where [`platformio.ini`](platformio.ini) lives):

```bash
pio run -e wt32-eth01
pio run -e wt32-eth01 -t upload    # flash via USB
pio device monitor -b 115200
```

The project config:

```ini
[platformio]
src_dir = firmware

[env:wt32-eth01]
platform = espressif32
board = wt32-eth01
framework = arduino
monitor_speed = 115200

lib_deps =
  bodmer/TFT_eSPI
  ESP32Ping

build_flags =
  -DUSER_SETUP_LOADED=1
  -include lib/tft_espi_config/User_Setup.h
```

UART and GPIO assignments are **constants in `main.cpp`** (not build flags). Adjust `UART2_TX`, `UART2_RX`, encoder pins, and TFT wiring there if your PCB differs.

### Build (Arduino IDE)

1. Install the ESP32 board package → select **WT32-ETH01**
2. Install **TFT_eSPI** and **ESP32Ping** via Library Manager
3. Copy or symlink [`lib/tft_espi_config/User_Setup.h`](lib/tft_espi_config/User_Setup.h) into your TFT_eSPI setup (or add the same `-DUSER_SETUP_LOADED=1` / `-include` flags to your build)
4. Open all `.cpp` files under `firmware/` as a sketch (or use PlatformIO instead)

### Web interface

Join the board's WiFi AP, then open `http://192.168.4.1/` (default AP address).

| Route | Method | Purpose |
| ----- | ------ | ------- |
| `/` | GET | Configuration page |
| `/save` | POST | Save settings and reboot |
| `/update` | GET | OTA upload form |
| `/update` | POST | Upload `.bin` firmware |

Captive-portal probe URLs (`/generate_204`, `/hotspot-detect.html`, etc.) redirect to the config page.

![Config page](docs/screenshots/webui-config-full.png)

There is **no JSON control API** in this firmware — level/mute are driven locally by the encoder or by changing device commands in source.

### Adapting to other devices

Edit the device layer in [`firmware/main.cpp`](firmware/main.cpp):

- `DEVICE_BAUD` / `DEVICE_TCP_PORT` — line speed and TCP port
- `DEVICE_PROTO_QUERY_LEVEL`, `DEVICE_PROTO_SET_LEVEL`, `DEVICE_PROTO_RESP_LEVEL` — wire-format strings for your device's command set
- `deviceSendLine`, `deviceQueryLevel`, `deviceSetLevel`, `deviceSetMute` — command helpers
- `processDeviceLine` / `pollDeviceRxSerial` — response parsing

The LCD, encoder UI, web config, and transport switching are largely device-agnostic.

---

## Repository layout

```
.
├── firmware/           main.cpp, webui_shared.cpp, headers
├── lib/
│   └── tft_espi_config/   TFT_eSPI User_Setup.h for the round GC9A01
├── gerber/             PCB Gerber + drill files
├── docs/
│   ├── screenshots/    Web UI screenshots
│   └── webui-preview/  Static HTML used to generate screenshots
├── platformio.ini
├── LICENSE             Firmware (MIT)
└── LICENSE-HARDWARE    Hardware (CERN-OHL-P v2)
```

---

## Project status & limitations

This repository is **proof-of-concept only**. The PCB layout, Gerbers, and firmware exist as an experimental starting point. Treat everything here as untested work-in-progress.

### Hardware

The current PCB is a proof-of-concept layout. Known gaps and missing protections include:

- **No dedicated ground plane** — routing and return paths are not optimised for EMC or signal integrity
- **No ESD protection** on external connectors (RS-232, USB, Ethernet, encoder, display)
- **No overcurrent / reverse-polarity protection** on the 5 V input
- **No galvanic isolation** on RS-232 or Ethernet
- **No EMI filtering or shielding** — not tested for emissions or susceptibility
- **Limited design review** — no formal DFM, thermal, or safety review

### Firmware

- **Single protocol** — level/mute over serial or TCP; CP-style commands only today
- **No plug-in protocol layer** — new devices need source changes
- **Config-only web UI** — no live level slider; no HTTP authentication on the AP
- **No automated tests** — builds compile; hardware/network coverage is manual (`HARDWARE_TEST` over USB serial)

Further protocols (other processors, switchers, Modbus, etc.) are welcome as contributions.

---

## License

Dual-licensed:

- **Firmware** ([`firmware/`](firmware/)) — [MIT License](LICENSE)
- **Hardware** ([`gerber/`](gerber/) + future schematics) — [CERN-OHL-P v2](LICENSE-HARDWARE)

SPDX: `MIT` (firmware), `CERN-OHL-P-2.0` (hardware).

---

## Disclaimer

This project is provided **"as is"**, without warranty of any kind. The authors are not liable for damage to connected equipment or any other loss arising from use of this design or firmware.

The PCB is a **proof-of-concept**. Before connecting a built board to expensive or safety-critical equipment, verify schematic, layout, RS-232 wiring, and firmware against your requirements. RS-232 pinouts and polarity vary between devices.

---

## Contributing

Issues and pull requests are welcome — especially new device protocol adapters and hardware hardening (ESD, input protection, ground planes, isolation).

If you build a board from this project, a link back is appreciated but not required.
