// TFT_eSPI user setup for WT32-ETH01 + 240x240 GC9A01 round display.
// Pin wiring matches firmware/main.cpp.

#pragma once

#define USER_SETUP_ID 0x0001

#define GC9A01_DRIVER
#define TFT_WIDTH  240
#define TFT_HEIGHT 240

#define LOAD_GLCD
#define LOAD_FONT2
#define LOAD_FONT4
#define LOAD_FONT6
#define LOAD_GFXFF

#define TFT_MOSI 15
#define TFT_SCLK 14
#define TFT_CS    4
#define TFT_DC    2
#define TFT_RST  32

// Backlight on GPIO 33 (see firmware/main.cpp pin table)
#define TFT_BL   33
#define TFT_BACKLIGHT_ON HIGH

#define TOUCH_CS -1

#define SPI_FREQUENCY  80000000
