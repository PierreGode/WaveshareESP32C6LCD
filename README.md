# Waveshare ESP32-C6 / ESP32-S3 1.47" LCD Projects

**⚡ [Web Flasher](https://pierregode.github.io/WaveshareESP32C6LCD/)**: flash MultiWatch (all three apps in one), AirWatch, BleWatch or Bandwatch straight from Chrome or Edge, without the Arduino IDE.

This repository contains applications for the Waveshare **ESP32-C6-LCD-1.47** and **ESP32-S3-LCD-1.47** boards, each with a **1.47" LCD display**. The same source builds for both. The chip it is compiled for selects the board's pins (`common/Board.h`).

The projects use the boards' Wi-Fi and BLE radios and the onboard display to create useful monitoring tools.

## Projects

### ⭐ [MultiWatch](./multiwatch): all three in one
AirWatch, BleWatch and Bandwatch in a single firmware. **BOOT** = next app, **double-tap RESET** = previous app, and it starts in the app you used last. With a microSD card, AirWatch and BleWatch write CSV logs and Bandwatch writes Wireshark `.pcap` captures.
- 👉 [Read more](./multiwatch/README.md)

### 1. [Bandwatch](./bandwatch)
A Wi-Fi activity monitor that observes 802.11 traffic.
- **Features**: Promiscuous mode capture, channel hopping (1-13), per-channel metrics, and a "busy score" visualization.
- **Use case**: identifying busy Wi-Fi channels and checking signal activity.
- 👉 [Read more](./bandwatch/README.md)

### 2. [BleWatch](./blewatch)
A Bluetooth Low Energy (BLE) proximity meter and scanner.
- **Features**: Scans for nearby BLE devices, visualizes proximity using RSSI, and performs a basic vendor vulnerability check based on OUI.
- **Use case**: Detecting nearby BLE devices and checking if their vendor chipset has known historical vulnerabilities.
- 👉 [Read more](./blewatch/README.md)

### 3. [AirWatch](./airwatch)
A BLE tracker-tag detector that works like BleWatch but only reacts to location trackers.
- **Features**: Detects AirTags and other Apple Find My accessories, Samsung SmartTags, Tile, Chipolo, Google Find Hub tags and Pebblebee. Shows whether a tag is separated from its owner, guides you to it with a proximity bar and LED pulse, and raises a FOLLOWING alert when a tag stays with you for 10 minutes.
- **Use case**: Sweeping a car for hidden trackers (for example speakerless AirTags planted by thieves) and getting warned while driving.
- 👉 [Read more](./airwatch/README.md)

## Hardware
| | [ESP32-C6-LCD-1.47](https://www.waveshare.com/esp32-c6-lcd-1.47.htm) | [ESP32-S3-LCD-1.47](https://www.waveshare.com/esp32-s3-lcd-1.47.htm) |
| :--- | :--- | :--- |
| **SoC** | ESP32-C6 (RISC-V, single core, Wi-Fi 6, BLE 5) | ESP32-S3 (Xtensa, dual core, Wi-Fi 4, BLE 5) |
| **Flash / PSRAM** | 4 MB / none | 16 MB / 8 MB |
| **microSD** | Shares the LCD's SPI bus | Own SPI bus |
| **Display** | 1.47" IPS LCD (172×320), ST7789 | same |
| **LED** | Onboard RGB LED (WS2812) | same |

Pins for both boards are in [`common/Board.h`](./common/Board.h). Both boards scan BLE and 2.4 GHz Wi-Fi the same way, so every app behaves the same on either.

## Web Flasher

The easiest way to get a firmware onto the board: open **https://pierregode.github.io/WaveshareESP32C6LCD/** in Chrome or Edge, plug the board in and click **Install**. The installer detects whether it's the C6 or the S3 and flashes the matching build. You don't need the Arduino IDE.

The prebuilt binaries live in [`firmware/`](./firmware). To rebuild them after changing a sketch, run:

```bash
tools/build_firmware.sh                 # all projects, both boards
tools/build_firmware.sh airwatch        # just one
BOARDS=s3 tools/build_firmware.sh       # one board only (c6 or s3)
```

This needs `arduino-cli` with the esp32 core 3.x plus the `lvgl` (9.x) and `Adafruit NeoPixel` libraries. The script uses each sketch's own `lv_conf.h` and writes the binaries and `manifest.json` that the flasher page uses.

**Shared code:** `common/SdLogger.*` (microSD logging) and the app sources used by MultiWatch are copied into the sketch folders, because the Arduino IDE only compiles files inside a sketch's folder. Edit the originals, then run `tools/sync_shared.sh`. The build script runs it for you.

## Getting Started

Each project folder (`multiwatch`, `airwatch`, `blewatch` and `bandwatch`) contains its own source code and references a local `README.md` for specific operating instructions.

### 1. Prerequisites (Arduino IDE)

To build and flash these projects, you need the Arduino IDE with the ESP32 board definitions.

#### A. Install ESP32 Board Support
1. Open **Arduino IDE**.
2. Go to **File > Preferences**.
3. In "Additional Boards Manager URLs", add:
   ```
   https://espressif.github.io/arduino-esp32/package_esp32_index.json
   ```
4. Go to **Tools > Board > Boards Manager**.
5. Search for **esp32** (by Espressif Systems) and install the latest version (3.0.0 or newer recommended).

#### B. Select the Board
1. Go to **Tools > Board > ESP32 Arduino**.
2. Select the module for your board:
   - **ESP32-C6-LCD-1.47**: **ESP32C6 Dev Module**.
   - **ESP32-S3-LCD-1.47**: **ESP32S3 Dev Module**, then **Flash Size → 16MB**, **PSRAM → OPI PSRAM**, **Partition Scheme → 16M Flash (3MB APP/9.9MB FATFS)** and **USB CDC On Boot → Enabled**.


### 2. Install Required Libraries

Use the **Library Manager** (*Tools > Manage Libraries...*) to install:

| Library | Version Note |
| :--- | :--- |
| **lvgl** | Install version **9.x** (Source code uses `lv_display_t`, which is LVGL v9+ syntax). |
| **Adafruit NeoPixel** | Latest version. |

> **Note on LVGL Config**: The projects include a local `lv_conf.h`. The source code uses `#define LV_CONF_INCLUDE_SIMPLE` to try and include this local configuration automatically. If you encounter errors about `lv_conf.h` not being found, ensure the library is installed and that the compiler is picking up the local header.

### 3. Build and Flash
1. Open the `.ino` file from the project folder (e.g., `bandwatch/bandwatch.ino`).
2. Connect your board via USB.
3. Select the correct **Port** in Tools.
4. Click **Upload**.
