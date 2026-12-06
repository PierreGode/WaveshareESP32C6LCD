# Waveshare ESP32-C6 / S3 1.47" LCD — MultiWatch

**AirWatch, BleWatch and Bandwatch in one firmware.** Flash it once and switch between the apps with the board's two buttons.

<img src="../assets/multiwatch.png" width="172" alt="MultiWatch start screen">

| App | What it does |
|---|---|
| [AirWatch](../airwatch) | Finds tracker tags (AirTag, SmartTag, Tile, …) and warns when one follows you |
| [BleWatch](../blewatch) | BLE proximity meter with a vendor vulnerability hint |
| [Bandwatch](../bandwatch) | Wi-Fi channel activity meter, plus packet captures to the SD card |

## Buttons

The board has two buttons, **BOOT** and **RESET**.

| Action | What happens |
|---|---|
| **BOOT** (short press) | Next app: AirWatch → BleWatch → Bandwatch → AirWatch |
| **RESET**, then **RESET** again while the screen is still starting (within ~1.5 s) | Previous app |
| **RESET** once | Restarts the current app |
| Power on | Starts the app you used last |
| **Hold BOOT** (AirWatch only) | Lock onto a tag. Keep holding again to step through tags, then back to AUTO |

Each switch restarts the board, so only one radio stack (Bluetooth or Wi-Fi) is ever running and each app behaves exactly like its standalone firmware. For about 2.5 s after start a box shows the app name, its position (`1/3`) and the SD file it writes to.

**Why a double-tap on RESET?** The RESET button cuts power to the chip, so the firmware cannot tell a single press from plugging the cable in. If a single press switched apps, every power cut (for example starting the car) would switch apps. A second press while the app is still starting is what MultiWatch detects. Brown-out resets are ignored, so a dip in the car's USB power does not count.

## microSD card

Insert a FAT32 microSD card before powering on. A red SD-card icon on screen means the app is writing to it. Every boot starts a new numbered file, and times are seconds since power-on because the board has no clock.

| App | File | Contents |
|---|---|---|
| AirWatch | `/airwatch/trk_NNNN.csv` | Every tracker event (new, rotated, following, gone), a "seen" line per active tag every minute, and the raw advertisement |
| BleWatch | `/blewatch/ble_NNNN.csv` | First sighting of every BLE device and the VERY CLOSE vendor checks |
| Bandwatch | `/bandwatch/capNNNN.pcap` | 802.11 frames with radiotap channel + RSSI (first 256 bytes of each frame). Opens in Wireshark |

If the card is full or removed, logging stops and the icon disappears. The app keeps running.

## Build (Arduino IDE)

1. ESP32-C6-LCD-1.47: select **ESP32C6 Dev Module**, then **Tools → Partition Scheme → "No FS 4MB (2MB APP x2)"**. The three apps together are about 1.6 MB and do not fit the default 1.2 MB app partition. ESP32-S3-LCD-1.47: select **ESP32S3 Dev Module** with the settings in the [top-level README](../README.md); its 3 MB app partition has room to spare.
2. Optional: **Tools → USB CDC On Boot → Enabled** to see the serial log over USB.
3. Install **lvgl 9.x** and **Adafruit NeoPixel**, open `multiwatch.ino` and upload.

Or use the [web flasher](https://pierregode.github.io/WaveshareESP32C6LCD/), which needs no setup.

## Source layout

The app sources in this folder (`airwatch.*`, `blewatch.*`, `bandwatch.*`, `SdLogger.*` and the display drivers) are **copies**. The Arduino IDE only compiles files inside the sketch folder, so they cannot be shared directly. Edit the originals in `airwatch/`, `blewatch/`, `bandwatch/` and `common/`, then run `tools/sync_shared.sh`. `tools/build_firmware.sh` runs the sync automatically.

Only `multiwatch.ino`, `multiwatch.cpp/.h` and `LVGL_Driver.cpp` (which starts the selected app) are specific to this folder.
