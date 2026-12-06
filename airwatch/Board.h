#pragma once
// The two Waveshare 1.47" LCD boards these sketches run on. The chip a sketch
// is compiled for picks the board, so the same source builds for both:
//
//   ESP32-C6-LCD-1.47  USB-C. The LCD and the TF card share one SPI bus.
//   ESP32-S3-LCD-1.47  USB-A plug. The TF card has its own SPI bus.
//
// Both have an ST7789 172x320 IPS panel (column offset 34), one WS2812 RGB LED
// wired for RGB order (not the usual GRB), and a BOOT button.
//
// Canonical copy lives in common/; tools/sync_shared.sh copies it into each sketch.

#include <sdkconfig.h>

#if defined(CONFIG_IDF_TARGET_ESP32C6)

#define BOARD_NAME            "ESP32-C6-LCD-1.47"
#define BOARD_LCD_SCLK        7
#define BOARD_LCD_MOSI        6
#define BOARD_LCD_MISO        5      // the TF card's MISO: the bus is shared
#define BOARD_LCD_CS          14
#define BOARD_LCD_DC          15
#define BOARD_LCD_RST         21
#define BOARD_LCD_BL          22
#define BOARD_LCD_SPI_HZ      80000000
#define BOARD_SD_OWN_BUS      0      // SD uses the LCD's bus (SPI)
#define BOARD_SD_CS           4
#define BOARD_RGB_PIN         8
#define BOARD_BOOT_PIN        9

#elif defined(CONFIG_IDF_TARGET_ESP32S3)

#define BOARD_NAME            "ESP32-S3-LCD-1.47"
#define BOARD_LCD_SCLK        40
#define BOARD_LCD_MOSI        45
#define BOARD_LCD_MISO        -1     // the panel is write-only
#define BOARD_LCD_CS          42
#define BOARD_LCD_DC          41
#define BOARD_LCD_RST         39
#define BOARD_LCD_BL          48
#define BOARD_LCD_SPI_HZ      40000000  // these pins go through the GPIO matrix
#define BOARD_SD_OWN_BUS      1      // SD on the second SPI controller, in SPI mode:
#define BOARD_SD_SCLK         14     //   SD CLK
#define BOARD_SD_MOSI         15     //   SD CMD
#define BOARD_SD_MISO         16     //   SD D0
#define BOARD_SD_CS           21     //   SD D3
#define BOARD_RGB_PIN         38
#define BOARD_BOOT_PIN        0

#else
#error "Build for the Waveshare ESP32-C6-LCD-1.47 (esp32c6) or ESP32-S3-LCD-1.47 (esp32s3)"
#endif
