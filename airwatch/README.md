# Waveshare ESP32-C6 / S3 1.47" LCD — AirWatch

AirWatch is a **tracker-tag detector** for the Waveshare ESP32-C6 or ESP32-S3 1.47" LCD. It works like [BleWatch](../blewatch) (proximity bar plus an LED that pulses faster as you get closer), but it ignores every BLE device except **location trackers**: AirTags and other Apple Find My accessories, Samsung SmartTags, Tile, Chipolo, Google Find Hub tags and Pebblebee.

It was built for a specific problem. Thieves hide tracker tags on cars, often AirTags with the speaker removed so the owner never hears the anti-stalking chirp, and then follow the car home to strip it for parts. Removing the speaker does not stop the tag from advertising over Bluetooth, and that advertising is what AirWatch listens for.

## Two ways to use it

### 1. Sweep a parked car (hunt mode)
Walk slowly around the car with the board. When a tracker is heard, the focus panel shows its type and status. The bar fills and the LED pulses faster and brighter as you get closer, and the LED stays solid at VERY CLOSE. Check the usual hiding spots: wheel arches, bumpers, the underside, the tow hook cover, the OBD port, the spare-wheel well, under the seats and behind the licence plate.

If several trackers are around (for example in a parking lot), press **BOOT** to lock onto one so the display stops switching between them.

### 2. Drive mode (FOLLOWING alert)
Power the board from USB in the car. Tags in passing traffic come and go. A tag that stays with the car for **10 minutes** without its owner nearby raises **FOLLOWING**: the banner flashes red and the LED double-flashes red.

> Presence time only means something while you are **moving**. When parked, tags in neighbouring cars and houses stay in range as well.

## What it detects

| Tracker | How it is recognised | Status info |
|---|---|---|
| **Apple AirTag** | Apple manufacturer data (`0x004C`), Find My frame `0x12`, status type bits = 1 | SEPARATED / OWNER NEARBY |
| **Find My accessories** (Chipolo ONE Spot / CARD Spot, Pebblebee Clip/Card for Apple, eufy SmartTrack, Find My clones) | Find My frame, type bits = 2 | SEPARATED / OWNER NEARBY |
| **Find My devices** (iPhone/Mac, many cheap AirTag clones) | Find My frame, type bits = 0, **only when separated**. Shown in yellow and **never raises FOLLOWING**, because offline or sleeping iPhones and Macs send this frame too | — |
| **AirPods** | Find My frame, type bits = 3, **only when separated** | SEPARATED |
| **Samsung Galaxy SmartTag / SmartTag+ / SmartTag2** | Service data / UUID `0xFD5A` | from the state bits |
| **Tile** | Service UUID `0xFEED` / `0xFEEC` | none |
| **Chipolo** (Chipolo app tags: ONE, CARD) | Service UUID `0xFE33` | none |
| **Google Find Hub tags** (Find My Device network: Pebblebee for Android, Chipolo POINT, Moto Tag, …) | Service data `0xFEAA` with frame type `0x40` / `0x41` (ordinary Eddystone beacons are ignored) | `0x41` = SEPARATED |
| **Pebblebee** (Pebblebee app) | Service UUID `0xFA25` | none |

Everything else (phones, watches, headphones, beacons, sensors) is ignored. iPhones, Macs and AirPods that are with their owner are ignored too, because they are everywhere and are not planted trackers. The signatures follow the open-source [AirGuard](https://github.com/seemoo-lab/AirGuard) tracker detector (SEEMOO Lab, TU Darmstadt).

AirWatch scans **passively**: it only listens and never transmits, so a tag or its owner cannot tell it is being scanned.

## Status colours

| Status | Colour | Meaning |
|---|---|---|
| **FOLLOWING** | Red | Heard continuously for ≥ 10 min and not with its owner |
| **SEPARATED** | Orange | The tag reports that it is away from its owner, which is the state a planted tag is in |
| **UNKNOWN STATE** | Yellow | The tag does not broadcast its state (Tile, Chipolo, Pebblebee, Google tags in their first hours, …) |
| **OWNER NEARBY** | Green | The owner's phone is connected or nearby. This status never raises the alert |

## On-screen layout

- **Header**: `AirWatch` and the mode (`AUTO`, or `LOCK n/m` when locked).
- **Trackers**: number of trackers heard in the last 12 s. **Separated**: how many of them report being away from their owner (shown in orange when > 0).
- **Focus panel**: tracker type, status, RSSI and proximity word, proximity bar, `seen m:ss` (how long it has been with you) and the last 4 hex digits of its address.
- **List**: the top 4 trackers, ranked by status (following > separated > unknown > owner nearby) and then by signal. `>` marks the one in the focus panel. Columns: type, RSSI, presence time.
- **Banner**: `scanning`, button hints, or a flashing `! FOLLOWING: n !`.

## LED

| Situation | LED |
|---|---|
| No trackers | Off |
| Only OWNER NEARBY trackers | Dim steady green |
| Focused tracker | Pulses in its status colour, faster and brighter as RSSI rises (geiger style), steady at VERY CLOSE |
| FOLLOWING alert (AUTO mode) | Red double flash every second |

In **LOCK** mode the LED always shows the locked tracker's proximity pulse, even during an alert, so you can hunt for that tag.

## BOOT button

| Press | Action |
|---|---|
| Short | Lock onto the tracker shown. While locked, a short press steps to the next tracker |
| Long (0.8 s) | Back to AUTO (the strongest, most suspicious tracker) |

The lock is released automatically when the locked tracker disappears.

In [MultiWatch](../multiwatch) a short BOOT press switches apps, so there you **hold** BOOT instead: the first hold locks, each further hold steps to the next tracker, and after the last one it returns to AUTO.

## Proximity

| State | RSSI |
|---|---|
| FAR | < −67 dBm |
| NEAR | −67 to −50 dBm |
| CLOSE | −50 to −40 dBm |
| VERY CLOSE | ≥ −40 dBm |

The bar maps −95 … −40 dBm to 0 … 100 %. Car body panels absorb a lot of signal, so a tag inside a bumper or under the car can read −80 dBm even at arm's length. Move slowly and watch for the peak.

## How the FOLLOWING alert works

- Each tracker gets a presence timer the first time it is heard. The timer resets after **90 s** of silence.
- Trackers in **OWNER NEARBY** state never raise the alert.
- **Address rotation**: trackers change their Bluetooth address from time to time. Apple Find My tags that are away from their owner keep the same address for many hours, which makes them easy to follow. Samsung and Google tags rotate more often. To bridge a rotation, AirWatch hands the timer over when a tracker goes quiet and a new tracker of the **same type**, with a **similar signal** (±10 dB), appears within 20 s. This is a heuristic.

## microSD card log

With a FAT32 microSD card inserted, AirWatch writes `/airwatch/trk_NNNN.csv` (a new file every boot) and shows a red SD-card icon in the bottom banner. The log is a record of which tags were with you and for how long, which helps if you need to report a tag to the police.

```
uptime_s,event,type,state,mac,rssi_dbm,present_s,adv_hex
2.000,new,AirTag,separated,D4:3A:2C:91:0F:7E,-71,0,1EFF4C0012191045…
62.000,seen,AirTag,separated,D4:3A:2C:91:0F:7E,-69,60,1EFF4C0012191045…
602.000,following,AirTag,separated,D4:3A:2C:91:0F:7E,-69,600,1EFF4C0012191045…
```

- `event`: `new`, `rotated` (address changed, timer carried over), `following`, `gone`, plus a `seen` line per active tag every minute.
- `uptime_s` counts from power-on, because the board has no clock. Note the time when you power it on.
- `adv_hex` is the tag's raw advertisement, which is useful if a tag is misidentified.

If the card is full or removed, logging stops and the icon disappears. Detection keeps running.

## Serial log

The sketch logs tracker events at **115200 baud**. To see the log over the board's USB port, set **Tools → USB CDC On Boot → Enabled**.

```
[airwatch] new       AirTag     separated    D4:3A:2C:91:0F:7E  -71 dBm  present 0:00
[airwatch] rotated   SmartTag   separated    F1:22:9B:40:AA:13  -78 dBm  present 4:12
[airwatch] FOLLOWING AirTag     separated    D4:3A:2C:91:0F:7E  -69 dBm  present 10:00
[airwatch] gone      Tile       unknown      E8:1C:44:07:B2:90  -88 dBm  present 1:46
```

## Configuration (in `airwatch.cpp`)

| Constant | Default | Description |
|---|---|---|
| `kFollowAlertMs` | 10 min | Continuous presence before FOLLOWING |
| `kActiveMs` | 12000 | Tracker counts as "nearby" if heard within this window (ms) |
| `kForgetMs` | 90000 | Silence that resets the presence timer (ms) |
| `kRotationQuietMs` / `kRotationWindowMs` / `kRotationRssiDb` | 8000 / 20000 / 10 | Address-rotation handover tuning |
| `kNearRssiDbm` / `kCloseRssiDbm` / `kVeryCloseRssiDbm` | −67 / −50 / −40 | Proximity thresholds |
| `kStickyRssiMarginDb` | 6 | How much stronger another tracker must be before AUTO switches focus |
| `kRgbPin` | 8 | WS2812 RGB LED pin |
| `kBootPin` | 9 | BOOT button pin |

## If you find a tag

- Do not confront anyone. Photograph the tag where it is, and note the time and place.
- Consider contacting the police **before** removing it, because they may want to use it in an investigation.
- **AirTag**: hold an NFC phone (iPhone or Android) against the white side to see its serial number and part of the owner's phone number. Apple can give the owner's details to police.
- To stop it, remove the battery (AirTag: press down on the steel cover and twist).

## Limitations

- **GPS trackers with a SIM card (4G/GSM) do not use Bluetooth and are invisible to AirWatch.** Only Bluetooth tags that use a crowd-sourced finding network are detected.
- Trackers that are not in the table above, tags with a flat battery, and tags heavily shielded by metal are not detected.
- **RSSI ≠ distance.** Signal strength depends on obstacles, orientation and the car body.
- AirWatch cannot tell your own separated tag from a planted one. If your own AirTag is in the car while your phone is not, it shows as SEPARATED. Know which tags are yours.
- OWNER NEARBY can, in rare cases, be a thief's tag whose owner's phone is within range (for example when following closely).
- Address-rotation handover is a best-effort heuristic. A rotation can be missed, or two different tags can be merged.
- AirWatch complements phone-based alerts (iPhone "Item Found Moving With You", Android "Unknown tracker alerts", the AirGuard app). It does not replace them, but it works without a phone, sees all brands at once and can sweep a parked car.

## Flash from the browser

Open the [web flasher](https://pierregode.github.io/WaveshareESP32C6LCD/) in Chrome or Edge, plug the board in and click **Install** on AirWatch. Afterwards, **Logs & Console** in the installer shows the serial log.

![AirWatch screens: separated tag, FOLLOWING alert, locked onto a tag](../assets/airwatch-screens.png)

## Build / Flash (Arduino IDE)

Same setup as the other projects (see the [top-level README](../README.md)):

1. Select the board as in the [top-level README](../README.md) (ESP32C6 or ESP32S3 Dev Module, ESP32 core **3.x**).
2. Install **lvgl 9.x** and **Adafruit NeoPixel**. AirWatch uses the BLE library built into the ESP32 core. The NimBLE-Arduino library is **not** needed.
3. Open `airwatch.ino`, select the port and upload. Scanning starts at boot.

Validation so far: the sketch compiles with ESP32 core 3.3.0 + LVGL 9.2.2, and the advertisement classifier and presence logic pass unit tests with sample payloads on the host. It has not yet been tested on hardware against every tracker brand. If a tag is missed, the serial log and the tag's raw advertisement (for example from nRF Connect) are the place to start.
