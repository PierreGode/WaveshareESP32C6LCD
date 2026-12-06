// AirWatch: BLE tracker-tag detector for the Waveshare ESP32-C6 / ESP32-S3 1.47" LCD.
//
// Listens passively for location-tracker advertisements (Apple Find My / AirTag,
// Samsung SmartTag, Tile, Chipolo, Google Find Hub network tags, Pebblebee) and
// ignores every other BLE device. Works like BleWatch: a proximity bar + LED
// "geiger" pulse for hunting a hidden tag, plus a FOLLOWING alert for trackers
// that stay with you for a long time (e.g. a tag planted on a car).

#include "airwatch.h"
#include <Arduino.h>
#include <math.h>
#include <string.h>
#include <lvgl.h>
#include <Adafruit_NeoPixel.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include "Board.h"
#include "SdLogger.h"

// Built as part of MultiWatch (all apps in one firmware)? There, a short BOOT
// press switches apps, so tag locking moves to a long press.
#if __has_include("multiwatch.h")
#define AIRWATCH_IN_MULTIWATCH 1
#else
#define AIRWATCH_IN_MULTIWATCH 0
#endif

namespace {

// ---------------------------------------------------------------------------
// Tuning
// ---------------------------------------------------------------------------

constexpr uint32_t kUiIntervalMs = 40;

// A tracker counts as "nearby" while it has been heard within this window.
// Most trackers advertise about every 2 s; the window tolerates missed packets.
constexpr uint32_t kActiveMs = 12000;

// After this much silence a tracker is forgotten and its presence timer resets.
constexpr uint32_t kForgetMs = 90000;

// Continuous presence that raises the FOLLOWING alert (useful while driving).
constexpr uint32_t kFollowAlertMs = 10UL * 60UL * 1000UL;

// MAC-rotation handover: some trackers change their BLE address periodically.
// When a tracker has been quiet for kRotationQuietMs and a new tracker of the
// same type and state with similar RSSI showed up around that moment, the new
// address inherits the old one's presence timer. Find My tags all change
// address together on the quarter hour, so this is a best guess: if the old
// address is heard again within kForgetMs the handover is undone, and a timer
// that was only just inherited cannot raise a new FOLLOWING alert until that
// window has passed.
constexpr uint32_t kRotationQuietMs = 8000;
constexpr uint32_t kRotationWindowMs = 20000;
constexpr int kRotationRssiDb = 10;
constexpr int kMaxRetired = 16;  // old addresses remembered for undoing a handover

// BLE scan: passive (we never transmit), 100% duty cycle. Passive scanning also
// matters for correctness: with active scanning the core only hands the scan
// response to the callback for scannable advertisers, and the tracker data is
// in the advertisement itself.
constexpr uint32_t kBleScanDurationS = 3;
constexpr uint16_t kBleScanInterval = 16;
constexpr uint16_t kBleScanWindow = 16;
constexpr uint32_t kBleScanLoopDelayMs = 5;

// LED (WS2812), same wiring as BleWatch.
constexpr int kRgbPin = BOARD_RGB_PIN;
constexpr int kRgbCount = 1;
constexpr uint16_t kNeoPixelType = NEO_RGB + NEO_KHZ800;

// BOOT button. Standalone: short press = lock / next tracker, long press = AUTO.
// In MultiWatch: hold = lock / next tracker / back to AUTO.
constexpr int kBootPin = BOARD_BOOT_PIN;
constexpr uint32_t kLongPressMs = 800;

// Proximity heuristics (same thresholds as BleWatch; RSSI is not distance).
constexpr int kNearRssiDbm = -67;
constexpr int kCloseRssiDbm = -50;
constexpr int kVeryCloseRssiDbm = -40;
constexpr int kBarMinRssiDbm = -95;  // bar empty / slowest pulse

// LED pulse speed range for the proximity "geiger" pulse.
constexpr float kMinPulseHz = 0.35f;
constexpr float kMaxPulseHz = 3.0f;

// In AUTO mode the focus only moves to another tracker of the same risk class
// when that one is this much stronger (stops the display from flickering).
constexpr int kStickyRssiMarginDb = 6;

// SD card: every active tracker also gets a "seen" line this often (timeline).
constexpr uint32_t kSeenLogEveryMs = 60000;

constexpr int kMaxTrackers = 64;
constexpr int kListRows = 4;
constexpr int kMaxEvents = 24;
constexpr int kMaxAdvLen = 31;  // legacy advertisement payload

constexpr float kPi = 3.14159265358979323846f;

// ---------------------------------------------------------------------------
// Tracker model
// ---------------------------------------------------------------------------

enum TrackerType : uint8_t {
  kAirTag,        // Apple AirTag (Find My status type 1)
  kFindMyTag,     // Third-party Find My accessory: Chipolo Spot, eufy, Pebblebee Clip, clones...
  kFindMyDevice,  // Find My device type 0 (iPhone/Mac, many clones) - only when separated.
                  // Offline or sleeping iPhones/Macs send this too, so it never alarms.
  kAirPods,       // Find My type 3 - only when separated
  kSmartTag,      // Samsung SmartTag / SmartTag+ / SmartTag2
  kTile,
  kChipolo,       // Chipolo app tags (ONE / CARD)
  kGoogleTag,     // Google Find Hub (Find My Device network) tags
  kPebblebee,     // Pebblebee app tags
  kTypeCount
};

const char* const kTypeName[kTypeCount] = {
  "AirTag", "FindMy tag", "FindMy dev", "AirPods", "SmartTag",
  "Tile", "Chipolo", "Google tag", "Pebblebee",
};

const char* const kTypeShort[kTypeCount] = {
  "AirTag", "FindMy", "FM dev", "AirPods", "SmartTag",
  "Tile", "Chipolo", "Google", "Pebble",
};

enum TagState : uint8_t {
  kStateUnknown,      // tracker does not advertise its state (Tile, Chipolo...)
  kStateOwnerNearby,  // advertises that its owner's phone is connected / nearby
  kStateSeparated,    // advertises that it is away from its owner
};

struct TrackerSlot {
  uint8_t mac[6];
  uint32_t firstSeenMs;  // start of continuous presence (survives MAC handover)
  uint32_t lastSeenMs;
  int16_t rssiAvg;       // lightly smoothed RSSI
  uint8_t type;
  uint8_t state;
  bool used;
  bool logged;           // "new tracker" already printed
  bool alerted;          // FOLLOWING already printed
  bool rotationChecked;  // handover already evaluated for the current quiet period
  bool following;        // computed by maintenance pass
  bool restored;         // its address came back after a handover: log "back", not "new"
  uint32_t lastLoggedMs; // last SD "seen" line
  uint32_t inheritedMs;  // when it took over another address's timer (0: its own timer)
  uint32_t ownFirstSeenMs;  // its own start and alert flag, given back if the
  bool ownAlerted;          // handover is undone
  uint8_t advLen;
  uint8_t adv[kMaxAdvLen];  // latest raw advertisement (logged to SD)
};

// An address that handed its timer to a new one. If it is heard again soon,
// it never rotated: the handover was a wrong guess and is undone.
struct RetiredAddr {
  uint8_t mac[6];
  uint8_t heirMac[6];
  uint32_t firstSeenMs;  // the timer it handed over
  uint32_t retiredMs;
  bool alerted;
  bool used;
};

portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
TrackerSlot g_slots[kMaxTrackers];
RetiredAddr g_retired[kMaxRetired];

// Focus (the tracker shown in the big panel). Only touched from the UI task.
uint8_t g_focusMac[6] = {0};
bool g_locked = false;

// ---------------------------------------------------------------------------
// Advertisement classification (runs in the BLE callback; no heap, no locks)
// ---------------------------------------------------------------------------

// Apple Find My ("Offline Finding") advertisement:
//   manufacturer data 4C 00 | 12 <len> <status> ...
//   len 0x19 = full public key, broadcast while away from the owner
//   len 0x02 = short form, broadcast while the owner's device is nearby
//   status bits 4-5 = device type: 0 Apple device, 1 AirTag, 2 Find My accessory, 3 AirPods
bool classifyApple(const uint8_t* d, size_t dl, uint8_t* type, uint8_t* state) {
  size_t j = 2;  // skip company ID
  while (j + 1 < dl) {
    const uint8_t t = d[j];
    const uint8_t l = d[j + 1];
    if (t == 0x12 && l >= 1 && j + 2 < dl) {
      const uint8_t status = d[j + 2];
      const uint8_t st = (l == 0x19) ? kStateSeparated
                       : (l == 0x02) ? kStateOwnerNearby
                                     : kStateUnknown;
      uint8_t ty;
      switch ((status >> 4) & 0x03) {
        case 1:  ty = kAirTag; break;
        case 2:  ty = kFindMyTag; break;
        case 3:  ty = kAirPods; break;
        default: ty = kFindMyDevice; break;
      }
      // Phones, Macs and AirPods with their owner are everywhere and are not
      // planted trackers. Only report them when they say they are separated.
      if ((ty == kFindMyDevice || ty == kAirPods) && st != kStateSeparated) return false;
      *type = ty;
      *state = st;
      return true;
    }
    j += 2 + static_cast<size_t>(l);
  }
  return false;
}

bool classifyServiceData(uint16_t uuid, const uint8_t* sd, size_t sdl, uint8_t* type, uint8_t* state) {
  switch (uuid) {
    case 0xFEAA:
      // Google Find Hub network reuses the Eddystone UUID with frame type
      // 0x40 (normal) or 0x41 (unwanted-tracking-protection: away from owner
      // for a long time). Ordinary Eddystone beacons use 0x00-0x30: ignored.
      if (sdl >= 1 && (sd[0] & 0xFE) == 0x40) {
        *type = kGoogleTag;
        *state = (sd[0] & 0x01) ? kStateSeparated : kStateUnknown;
        return true;
      }
      return false;

    case 0xFD5A:
      // Samsung SmartTag: low 3 bits of the first byte carry the state.
      // 3 = overmature offline, 2 = offline, 5 = connected to owner.
      *type = kSmartTag;
      *state = kStateUnknown;
      if (sdl >= 1) {
        const uint8_t s = sd[0] & 0x07;
        if (s == 0x03 || s == 0x02) *state = kStateSeparated;
        else if (s == 0x05) *state = kStateOwnerNearby;
      }
      return true;

    case 0xFEED:
    case 0xFEEC:
      *type = kTile;
      *state = kStateUnknown;
      return true;

    case 0xFE33:
      *type = kChipolo;
      *state = kStateUnknown;
      return true;

    case 0xFA25:
      *type = kPebblebee;
      *state = kStateUnknown;
      return true;

    default:
      return false;
  }
}

bool classifyServiceUuid(uint16_t uuid, uint8_t* type) {
  switch (uuid) {
    case 0xFD5A: *type = kSmartTag; return true;
    case 0xFEED:
    case 0xFEEC: *type = kTile; return true;
    case 0xFE33: *type = kChipolo; return true;
    case 0xFA25: *type = kPebblebee; return true;
    default: return false;
  }
}

// Walks the AD structures of a raw advertisement. Returns true for trackers.
bool classifyAdvertisement(const uint8_t* p, size_t n, uint8_t* type, uint8_t* state) {
  bool haveSvcData = false;
  uint8_t svcType = 0, svcState = kStateUnknown;
  bool haveSvcUuid = false;
  uint8_t uuidType = 0;

  size_t i = 0;
  while (i + 1 < n) {
    const uint8_t len = p[i];
    if (len == 0) break;               // padding / end of data
    if (i + 1 + len > n) break;        // malformed
    const uint8_t adType = p[i + 1];
    const uint8_t* d = &p[i + 2];
    const size_t dl = static_cast<size_t>(len) - 1;

    if (adType == 0xFF) {
      // Manufacturer specific data. Apple Find My takes precedence.
      if (dl >= 5 && d[0] == 0x4C && d[1] == 0x00) {
        if (classifyApple(d, dl, type, state)) return true;
      }
    } else if (adType == 0x16) {
      // Service data, 16-bit UUID (little endian).
      if (dl >= 2 && !haveSvcData) {
        const uint16_t uuid = static_cast<uint16_t>(d[0] | (d[1] << 8));
        if (classifyServiceData(uuid, d + 2, dl - 2, &svcType, &svcState)) haveSvcData = true;
      }
    } else if (adType == 0x02 || adType == 0x03) {
      // Incomplete / complete list of 16-bit service UUIDs.
      for (size_t k = 0; k + 1 < dl && !haveSvcUuid; k += 2) {
        const uint16_t uuid = static_cast<uint16_t>(d[k] | (d[k + 1] << 8));
        if (classifyServiceUuid(uuid, &uuidType)) haveSvcUuid = true;
      }
    }
    i += 1 + static_cast<size_t>(len);
  }

  if (haveSvcData) {
    *type = svcType;
    *state = svcState;
    return true;
  }
  if (haveSvcUuid) {
    *type = uuidType;
    *state = kStateUnknown;
    return true;
  }
  return false;
}

bool parseMac(const String& s, uint8_t mac[6]) {
  unsigned int b[6];
  if (sscanf(s.c_str(), "%02x:%02x:%02x:%02x:%02x:%02x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
    return false;
  }
  for (int i = 0; i < 6; i++) mac[i] = static_cast<uint8_t>(b[i]);
  return true;
}

// A new slot for an address that recently handed its timer to another one:
// the address never rotated. It gets its timer back, and the heir returns to
// its own. Called with g_mux held.
void undoHandoverIfRetired(TrackerSlot& s, uint32_t now) {
  for (RetiredAddr& r : g_retired) {
    if (!r.used || memcmp(r.mac, s.mac, 6) != 0) continue;
    r.used = false;
    if ((now - r.retiredMs) > kForgetMs) return;
    s.firstSeenMs = r.firstSeenMs;
    s.alerted = r.alerted;
    s.restored = true;
    for (TrackerSlot& h : g_slots) {
      if (h.used && h.inheritedMs && memcmp(h.mac, r.heirMac, 6) == 0 && h.firstSeenMs == r.firstSeenMs) {
        h.firstSeenMs = h.ownFirstSeenMs;
        h.alerted = h.ownAlerted;
        h.inheritedMs = 0;
        break;
      }
    }
    return;
  }
}

void rememberRetired(const TrackerSlot& old, const TrackerSlot& heir, uint32_t now) {
  RetiredAddr* slot = nullptr;
  for (RetiredAddr& r : g_retired) {
    if (r.used && memcmp(r.mac, old.mac, 6) == 0) {
      slot = &r;  // one record per address
      break;
    }
  }
  if (!slot) {
    slot = &g_retired[0];
    for (RetiredAddr& r : g_retired) {
      if (!r.used) {
        slot = &r;
        break;
      }
      if (r.retiredMs < slot->retiredMs) slot = &r;  // full: reuse the oldest
    }
  }
  memcpy(slot->mac, old.mac, 6);
  memcpy(slot->heirMac, heir.mac, 6);
  slot->firstSeenMs = old.firstSeenMs;
  slot->retiredMs = now;
  slot->alerted = old.alerted;
  slot->used = true;
}

void noteTrackerSeen(const uint8_t mac[6], int rssi, uint8_t type, uint8_t state,
                     const uint8_t* adv, size_t advLen) {
  portENTER_CRITICAL(&g_mux);
  const uint32_t now = millis();

  int match = -1, freeIdx = -1, oldestIdx = -1;
  uint32_t oldestQuiet = 0;
  for (int i = 0; i < kMaxTrackers; i++) {
    const TrackerSlot& s = g_slots[i];
    if (!s.used) {
      if (freeIdx < 0) freeIdx = i;
      continue;
    }
    if (memcmp(s.mac, mac, 6) == 0) {
      match = i;
      break;
    }
    const uint32_t quiet = now - s.lastSeenMs;
    if (quiet > oldestQuiet) {
      oldestQuiet = quiet;
      oldestIdx = i;
    }
  }

  int idx = match;
  if (idx < 0) {
    if (freeIdx >= 0) idx = freeIdx;
    else if (oldestIdx >= 0 && oldestQuiet > kActiveMs) idx = oldestIdx;  // table full: evict a quiet one
  }

  if (idx >= 0) {
    TrackerSlot& s = g_slots[idx];
    if (idx != match) {
      memset(&s, 0, sizeof(s));
      memcpy(s.mac, mac, 6);
      s.firstSeenMs = now;
      s.rssiAvg = static_cast<int16_t>(rssi);
      s.used = true;
      undoHandoverIfRetired(s, now);
    } else {
      s.rssiAvg = static_cast<int16_t>((s.rssiAvg + rssi) / 2);
    }
    s.lastSeenMs = now;
    s.type = type;
    s.state = state;
    s.rotationChecked = false;
    s.advLen = static_cast<uint8_t>(advLen > kMaxAdvLen ? kMaxAdvLen : advLen);
    memcpy(s.adv, adv, s.advLen);
  }

  portEXIT_CRITICAL(&g_mux);
}

class AdvCallbacks : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override {
    const uint8_t* payload = dev.getPayload();
    const size_t len = dev.getPayloadLength();
    if (!payload || len < 3) return;

    uint8_t type, state;
    if (!classifyAdvertisement(payload, len, &type, &state)) return;  // not a tracker

    uint8_t mac[6];
    if (!parseMac(dev.getAddress().toString(), mac)) return;
    noteTrackerSeen(mac, dev.getRSSI(), type, state, payload, len);
  }
};

AdvCallbacks g_advCb;

void bleTask(void* param) {
  (void)param;

  BLEDevice::init("");
  BLEScan* scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(&g_advCb, true /* want duplicates */, true /* parse */);
  scan->setActiveScan(false);
  scan->setInterval(kBleScanInterval);
  scan->setWindow(kBleScanWindow);

  while (true) {
    scan->start(kBleScanDurationS, false);
    scan->clearResults();
    vTaskDelay(pdMS_TO_TICKS(kBleScanLoopDelayMs));
  }
}

// ---------------------------------------------------------------------------
// Table maintenance (UI task, called with g_mux held)
// ---------------------------------------------------------------------------

struct LogEvent {
  char kind;  // '+' new, '~' address rotated, '=' back (handover undone), '!' following, '-' gone, '.' periodic seen
  uint8_t type;
  uint8_t state;
  uint8_t mac[6];
  int16_t rssi;
  uint32_t presentMs;
  uint8_t advLen;
  uint8_t adv[kMaxAdvLen];
};

bool pushEvent(LogEvent* ev, int* nev, char kind, const TrackerSlot& s, uint32_t now) {
  if (*nev >= kMaxEvents) return false;
  LogEvent& e = ev[(*nev)++];
  e.kind = kind;
  e.type = s.type;
  e.state = s.state;
  memcpy(e.mac, s.mac, 6);
  e.rssi = s.rssiAvg;
  e.presentMs = now - s.firstSeenMs;
  e.advLen = s.advLen;
  memcpy(e.adv, s.adv, s.advLen);
  return true;
}

int findRotationHeir(int oldIdx, uint32_t now) {
  const TrackerSlot& o = g_slots[oldIdx];
  int best = -1;
  int bestDiff = 1000;
  for (int j = 0; j < kMaxTrackers; j++) {
    if (j == oldIdx || !g_slots[j].used) continue;
    const TrackerSlot& c = g_slots[j];
    if (c.type != o.type) continue;
    if (c.state != o.state) continue;                 // owner-nearby never hands over to separated
    if ((now - c.lastSeenMs) > kActiveMs) continue;   // heir must be alive
    if (c.firstSeenMs <= o.firstSeenMs) continue;     // and younger
    // Heir must have appeared around the moment the old address went quiet.
    const int32_t dt = static_cast<int32_t>(c.firstSeenMs - o.lastSeenMs);
    if (dt < -3000 || dt > static_cast<int32_t>(kRotationWindowMs)) continue;
    int diff = c.rssiAvg - o.rssiAvg;
    if (diff < 0) diff = -diff;
    if (diff > kRotationRssiDb) continue;
    if (diff < bestDiff) {
      bestDiff = diff;
      best = j;
    }
  }
  return best;
}

void maintainLocked(uint32_t now, LogEvent* ev, int* nev) {
  for (int i = 0; i < kMaxTrackers; i++) {
    TrackerSlot& s = g_slots[i];
    if (!s.used) continue;
    const uint32_t quiet = now - s.lastSeenMs;

    if (quiet > kForgetMs) {
      pushEvent(ev, nev, '-', s, now);
      s.used = false;
      continue;
    }

    if (!s.rotationChecked && quiet > kRotationQuietMs) {
      s.rotationChecked = true;
      const int heir = findRotationHeir(i, now);
      if (heir >= 0) {
        TrackerSlot& h = g_slots[heir];
        rememberRetired(s, h, now);
        h.ownFirstSeenMs = h.firstSeenMs;
        h.ownAlerted = h.alerted;
        h.inheritedMs = now;
        h.firstSeenMs = s.firstSeenMs;
        h.alerted = h.alerted || s.alerted;
        if (memcmp(g_focusMac, s.mac, 6) == 0) memcpy(g_focusMac, h.mac, 6);
        pushEvent(ev, nev, '~', h, now);
        s.used = false;
        continue;
      }
    }

    if (!s.logged) {
      if (pushEvent(ev, nev, s.restored ? '=' : '+', s, now)) {
        s.logged = true;
        s.lastLoggedMs = now;
      }
    }

    const bool active = quiet <= kActiveMs;
    if (active && s.logged && (now - s.lastLoggedMs) >= kSeenLogEveryMs) {
      if (pushEvent(ev, nev, '.', s, now)) s.lastLoggedMs = now;
    }
    // Find My "devices" (type 0) are often the user's own offline iPhone or Mac: listed, never alarmed.
    // A timer inherited moments ago may be a wrong guess (see kRotationQuietMs):
    // it keeps an alert it inherited but cannot raise a new one until then.
    if (s.inheritedMs && (now - s.inheritedMs) > kForgetMs) s.inheritedMs = 0;
    const bool settling = s.inheritedMs != 0 && !s.alerted;
    s.following = active && !settling && s.state != kStateOwnerNearby && s.type != kFindMyDevice &&
                  (now - s.firstSeenMs) >= kFollowAlertMs;
    if (s.following && !s.alerted) {
      s.alerted = true;
      if (!pushEvent(ev, nev, '!', s, now)) s.alerted = false;  // retry next tick
    }
  }
}

// ---------------------------------------------------------------------------
// Formatting helpers
// ---------------------------------------------------------------------------

const char* stateText(uint8_t st) {
  switch (st) {
    case kStateSeparated:   return "separated";
    case kStateOwnerNearby: return "owner-nearby";
    default:                return "unknown";
  }
}

void formatMac(const uint8_t mac[6], char* out, size_t len) {
  snprintf(out, len, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void formatDuration(uint32_t ms, char* out, size_t len) {
  const uint32_t s = ms / 1000;
  if (s < 3600) {
    snprintf(out, len, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
  } else {
    snprintf(out, len, "%luh%02lum", (unsigned long)(s / 3600), (unsigned long)((s / 60) % 60));
  }
}

void formatAgeShort(uint32_t ms, char* out, size_t len) {
  const uint32_t s = ms / 1000;
  if (s < 60) snprintf(out, len, "%lus", (unsigned long)s);
  else if (s < 3600) snprintf(out, len, "%lum", (unsigned long)(s / 60));
  else snprintf(out, len, "%luh", (unsigned long)(s / 3600));
}

void printEvents(const LogEvent* ev, int nev) {
  for (int i = 0; i < nev; i++) {
    const LogEvent& e = ev[i];
    if (e.kind == '.') continue;  // periodic lines go to the SD card only
    char mac[18], dur[16];
    formatMac(e.mac, mac, sizeof(mac));
    formatDuration(e.presentMs, dur, sizeof(dur));
    const char* what = "";
    switch (e.kind) {
      case '+': what = "new      "; break;
      case '~': what = "rotated  "; break;
      case '=': what = "back     "; break;
      case '!': what = "FOLLOWING"; break;
      case '-': what = "gone     "; break;
    }
    Serial.printf("[airwatch] %s %-10s %-12s %s %4d dBm  present %s\n",
                  what, kTypeName[e.type], stateText(e.state), mac, e.rssi, dur);
  }
}

// SD card log: one CSV per boot in /airwatch/. Times are seconds since boot
// (the board has no clock).
sdlog::Writer g_log;

void logEvents(const LogEvent* ev, int nev, uint32_t now) {
  if (!g_log.active()) return;
  for (int i = 0; i < nev; i++) {
    const LogEvent& e = ev[i];
    const char* what = "seen";
    switch (e.kind) {
      case '+': what = "new"; break;
      case '~': what = "rotated"; break;
      case '=': what = "back"; break;
      case '!': what = "following"; break;
      case '-': what = "gone"; break;
    }
    char mac[18], hex[kMaxAdvLen * 2 + 1];
    formatMac(e.mac, mac, sizeof(mac));
    for (int k = 0; k < e.advLen; k++) snprintf(&hex[k * 2], 3, "%02X", e.adv[k]);
    hex[e.advLen * 2] = '\0';
    g_log.printf("%lu.%03lu,%s,%s,%s,%s,%d,%lu,%s\n",
                 (unsigned long)(now / 1000), (unsigned long)(now % 1000), what,
                 kTypeName[e.type], stateText(e.state), mac, e.rssi,
                 (unsigned long)(e.presentMs / 1000), hex);
  }
  g_log.flushIfDue(now);
}

// ---------------------------------------------------------------------------
// Risk / ranking
// ---------------------------------------------------------------------------

int riskClass(const TrackerSlot& s) {
  if (s.following) return 3;
  if (s.type == kFindMyDevice) return 1;  // may be an offline iPhone / Mac
  if (s.state == kStateSeparated) return 2;
  if (s.state == kStateUnknown) return 1;
  return 0;  // owner nearby
}

int rankScore(const TrackerSlot& s) {
  return riskClass(s) * 1000 + (s.rssiAvg + 200);
}

constexpr uint32_t kColRed = 0xFF3B30;
constexpr uint32_t kColOrange = 0xFF8C1A;
constexpr uint32_t kColYellow = 0xFFD000;
constexpr uint32_t kColGreen = 0x5FD38D;
constexpr uint32_t kColText = 0xFFFFFF;
constexpr uint32_t kColDim = 0x8A99A8;
constexpr uint32_t kColCyan = 0x8BE9FD;
constexpr uint32_t kColPanel = 0x0A2238;

uint32_t classColor(int cls) {
  switch (cls) {
    case 3:  return kColRed;
    case 2:  return kColOrange;
    case 1:  return kColYellow;
    default: return kColGreen;
  }
}

const char* classText(int cls) {
  switch (cls) {
    case 3:  return "FOLLOWING";
    case 2:  return "SEPARATED";
    case 1:  return "UNKNOWN STATE";
    default: return "OWNER NEARBY";
  }
}

const char* proximityText(int rssi) {
  if (rssi >= kVeryCloseRssiDbm) return "VERY CLOSE";
  if (rssi >= kCloseRssiDbm) return "CLOSE";
  if (rssi >= kNearRssiDbm) return "NEAR";
  return "FAR";
}

inline float clamp01(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 1.0f) return 1.0f;
  return v;
}

float rssiToT(int rssi) {
  return clamp01(static_cast<float>(rssi - kBarMinRssiDbm) /
                 static_cast<float>(kVeryCloseRssiDbm - kBarMinRssiDbm));
}

// ---------------------------------------------------------------------------
// LED
// ---------------------------------------------------------------------------

Adafruit_NeoPixel g_rgb(kRgbCount, kRgbPin, kNeoPixelType);

struct RgbColor { uint8_t r; uint8_t g; uint8_t b; };
constexpr RgbColor LED_OFF    = {0, 0, 0};
constexpr RgbColor LED_RED    = {255, 0, 0};
constexpr RgbColor LED_ORANGE = {255, 90, 0};
constexpr RgbColor LED_YELLOW = {255, 170, 0};
constexpr RgbColor LED_GREEN  = {0, 180, 40};

uint32_t g_ledLast = 0xFFFFFFFF;

void setLedColor(const RgbColor& c, uint8_t brightnessPercent) {
  const uint16_t scale = static_cast<uint16_t>(brightnessPercent) * 255 / 100;
  const uint8_t r = static_cast<uint8_t>((static_cast<uint16_t>(c.r) * scale) / 255);
  const uint8_t g = static_cast<uint8_t>((static_cast<uint16_t>(c.g) * scale) / 255);
  const uint8_t b = static_cast<uint8_t>((static_cast<uint16_t>(c.b) * scale) / 255);
  const uint32_t packed = g_rgb.Color(r, g, b);
  if (packed == g_ledLast) return;
  g_ledLast = packed;
  g_rgb.setPixelColor(0, packed);
  g_rgb.show();
}

const RgbColor& classLed(int cls) {
  switch (cls) {
    case 3:  return LED_RED;
    case 2:  return LED_ORANGE;
    case 1:  return LED_YELLOW;
    default: return LED_GREEN;
  }
}

// ---------------------------------------------------------------------------
// UI
// ---------------------------------------------------------------------------

lv_obj_t* g_modeLabel = nullptr;
lv_obj_t* g_countLabel = nullptr;
lv_obj_t* g_sepLabel = nullptr;
lv_obj_t* g_typeLabel = nullptr;
lv_obj_t* g_stateLabel = nullptr;
lv_obj_t* g_rssiLabel = nullptr;
lv_obj_t* g_seenLabel = nullptr;
lv_obj_t* g_bar = nullptr;
lv_obj_t* g_rowName[kListRows] = {nullptr};
lv_obj_t* g_rowRssi[kListRows] = {nullptr};
lv_obj_t* g_rowAge[kListRows] = {nullptr};
lv_obj_t* g_banner = nullptr;
lv_obj_t* g_bannerLabel = nullptr;
lv_obj_t* g_sdIcon = nullptr;

// Only touch LVGL when something changed, so idle frames cost nothing.
void setText(lv_obj_t* lbl, const char* txt) {
  const char* cur = lv_label_get_text(lbl);
  if (!cur || strcmp(cur, txt) != 0) lv_label_set_text(lbl, txt);
}

void setTextColor(lv_obj_t* obj, uint32_t hex) {
  const uintptr_t tag = static_cast<uintptr_t>(hex) + 1;
  if (reinterpret_cast<uintptr_t>(lv_obj_get_user_data(obj)) == tag) return;
  lv_obj_set_user_data(obj, reinterpret_cast<void*>(tag));
  lv_obj_set_style_text_color(obj, lv_color_hex(hex), 0);
}

uint32_t g_barColor = 0xFFFFFFFF;
uint32_t g_bannerColor = 0xFFFFFFFF;

void setBarColor(uint32_t hex) {
  if (hex == g_barColor) return;
  g_barColor = hex;
  lv_obj_set_style_bg_color(g_bar, lv_color_hex(hex), LV_PART_INDICATOR);
}

void setBannerColor(uint32_t hex) {
  if (hex == g_bannerColor) return;
  g_bannerColor = hex;
  lv_obj_set_style_bg_color(g_banner, lv_color_hex(hex), 0);
}

lv_obj_t* makeLabel(lv_obj_t* parent, const char* txt, uint32_t color, const lv_font_t* font) {
  lv_obj_t* lbl = lv_label_create(parent);
  lv_label_set_text(lbl, txt);
  setTextColor(lbl, color);
  lv_obj_set_style_text_font(lbl, font, 0);
  return lbl;
}

lv_obj_t* makePanel(lv_obj_t* parent, int y, int h) {
  lv_obj_t* p = lv_obj_create(parent);
  lv_obj_set_size(p, LV_PCT(100), h);
  lv_obj_align(p, LV_ALIGN_TOP_MID, 0, y);
  lv_obj_set_style_bg_color(p, lv_color_hex(kColPanel), 0);
  lv_obj_set_style_border_width(p, 0, 0);
  lv_obj_set_style_radius(p, 8, 0);
  lv_obj_set_style_pad_all(p, 5, 0);
  lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
  return p;
}

void buildUi() {
  lv_obj_t* root = lv_obj_create(lv_screen_active());
  lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
  lv_obj_set_style_bg_color(root, lv_color_hex(0x061322), 0);
  lv_obj_set_style_border_width(root, 0, 0);
  lv_obj_set_style_radius(root, 0, 0);
  lv_obj_set_style_pad_all(root, 6, 0);
  lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);

  // Header
  lv_obj_t* header = makePanel(root, 0, 28);
  lv_obj_t* title = makeLabel(header, "AirWatch", kColText, &lv_font_montserrat_14);
  lv_obj_align(title, LV_ALIGN_LEFT_MID, 2, 0);
  g_modeLabel = makeLabel(header, "AUTO", kColCyan, &lv_font_montserrat_14);
  lv_obj_align(g_modeLabel, LV_ALIGN_RIGHT_MID, -2, 0);

  // Summary: trackers nearby / separated
  lv_obj_t* summary = makePanel(root, 34, 50);
  lv_obj_t* l1 = makeLabel(summary, "Trackers", kColYellow, &lv_font_montserrat_14);
  lv_obj_align(l1, LV_ALIGN_TOP_LEFT, 0, 0);
  g_countLabel = makeLabel(summary, "0", kColText, &lv_font_montserrat_20);
  lv_obj_align(g_countLabel, LV_ALIGN_BOTTOM_LEFT, 0, 2);
  lv_obj_t* l2 = makeLabel(summary, "Separated", kColYellow, &lv_font_montserrat_14);
  lv_obj_align(l2, LV_ALIGN_TOP_RIGHT, 0, 0);
  g_sepLabel = makeLabel(summary, "0", kColText, &lv_font_montserrat_20);
  lv_obj_align(g_sepLabel, LV_ALIGN_BOTTOM_RIGHT, 0, 2);

  // Focus: the tracker being "hunted"
  lv_obj_t* focus = makePanel(root, 90, 112);
  lv_obj_set_style_pad_all(focus, 6, 0);
  g_typeLabel = makeLabel(focus, "No trackers", kColText, &lv_font_montserrat_20);
  lv_obj_set_pos(g_typeLabel, 0, 0);
  g_stateLabel = makeLabel(focus, "scanning", kColDim, &lv_font_montserrat_14);
  lv_obj_set_pos(g_stateLabel, 0, 24);
  g_rssiLabel = makeLabel(focus, "-- dBm", kColCyan, &lv_font_montserrat_14);
  lv_obj_set_pos(g_rssiLabel, 0, 42);

  g_bar = lv_bar_create(focus);
  lv_bar_set_range(g_bar, 0, 100);
  lv_obj_set_size(g_bar, LV_PCT(100), 12);
  lv_obj_set_pos(g_bar, 0, 62);
  lv_obj_set_style_bg_color(g_bar, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(g_bar, LV_OPA_40, 0);
  lv_obj_set_style_radius(g_bar, 4, 0);
  lv_obj_set_style_radius(g_bar, 4, LV_PART_INDICATOR);
  setBarColor(kColGreen);

  g_seenLabel = makeLabel(focus, "", kColDim, &lv_font_montserrat_14);
  lv_obj_set_pos(g_seenLabel, 0, 80);

  // List of the top trackers
  for (int r = 0; r < kListRows; r++) {
    const int y = 208 + r * 18;
    g_rowName[r] = makeLabel(root, "", kColDim, &lv_font_montserrat_14);
    lv_obj_set_pos(g_rowName[r], 2, y);
    lv_obj_set_width(g_rowName[r], 80);

    g_rowRssi[r] = makeLabel(root, "", kColDim, &lv_font_montserrat_14);
    lv_obj_set_pos(g_rowRssi[r], 82, y);
    lv_obj_set_width(g_rowRssi[r], 38);
    lv_obj_set_style_text_align(g_rowRssi[r], LV_TEXT_ALIGN_RIGHT, 0);

    g_rowAge[r] = makeLabel(root, "", kColDim, &lv_font_montserrat_14);
    lv_obj_set_pos(g_rowAge[r], 122, y);
    lv_obj_set_width(g_rowAge[r], 36);
    lv_obj_set_style_text_align(g_rowAge[r], LV_TEXT_ALIGN_RIGHT, 0);
  }

  // Status / alert banner
  g_banner = makePanel(root, 282, 26);
  lv_obj_set_style_pad_all(g_banner, 2, 0);
  lv_obj_set_style_radius(g_banner, 6, 0);
  g_bannerLabel = makeLabel(g_banner, "scanning", kColDim, &lv_font_montserrat_14);
  lv_obj_align(g_bannerLabel, LV_ALIGN_CENTER, 6, 0);
  g_sdIcon = makeLabel(g_banner, LV_SYMBOL_SD_CARD, kColRed, &lv_font_montserrat_14);
  lv_obj_align(g_sdIcon, LV_ALIGN_LEFT_MID, 4, 0);
  lv_obj_add_flag(g_sdIcon, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------------------
// BOOT button
// ---------------------------------------------------------------------------

enum ButtonEvent { kBtnNone, kBtnShort, kBtnLong };

ButtonEvent pollButton(uint32_t now) {
  static bool prevDown = false;
  static bool longFired = false;
  static uint32_t downAt = 0;

  const bool down = digitalRead(kBootPin) == LOW;
  ButtonEvent ev = kBtnNone;
  if (down && !prevDown) {
    downAt = now;
    longFired = false;
  }
  if (down && !longFired && (now - downAt) >= kLongPressMs) {
    longFired = true;
    ev = kBtnLong;
  }
  if (!down && prevDown && !longFired && (now - downAt) >= 30) {
    ev = kBtnShort;
  }
  prevDown = down;
  return ev;
}

// ---------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------

TrackerSlot g_snap[kMaxTrackers];
int g_order[kMaxTrackers];

int findInOrder(int m, const uint8_t mac[6]) {
  for (int k = 0; k < m; k++) {
    if (memcmp(g_snap[g_order[k]].mac, mac, 6) == 0) return k;
  }
  return -1;
}

void uiTick() {
  // 1) Maintain the table and take a snapshot.
  LogEvent ev[kMaxEvents];
  int nev = 0;
  int n = 0;
  uint32_t now;

  portENTER_CRITICAL(&g_mux);
  now = millis();
  maintainLocked(now, ev, &nev);
  for (int i = 0; i < kMaxTrackers; i++) {
    if (g_slots[i].used) g_snap[n++] = g_slots[i];
  }
  portEXIT_CRITICAL(&g_mux);

  printEvents(ev, nev);
  logEvents(ev, nev, now);

  // 2) Active trackers, ranked: following > separated > unknown > owner nearby, then RSSI.
  int m = 0, sepCount = 0, followCount = 0;
  for (int i = 0; i < n; i++) {
    if ((now - g_snap[i].lastSeenMs) > kActiveMs) continue;
    g_order[m++] = i;
    if (g_snap[i].state == kStateSeparated && g_snap[i].type != kFindMyDevice) sepCount++;
    if (g_snap[i].following) followCount++;
  }
  for (int a = 1; a < m; a++) {
    const int v = g_order[a];
    const int score = rankScore(g_snap[v]);
    int b = a - 1;
    while (b >= 0 && rankScore(g_snap[g_order[b]]) < score) {
      g_order[b + 1] = g_order[b];
      b--;
    }
    g_order[b + 1] = v;
  }

  // 3) Focus selection.
  int focusPos = -1;
  if (g_locked) {
    focusPos = findInOrder(m, g_focusMac);
    if (focusPos < 0) g_locked = false;  // locked tracker went away
  }
  if (!g_locked && m > 0) {
    focusPos = 0;
    const int cur = findInOrder(m, g_focusMac);
    if (cur > 0) {
      const TrackerSlot& best = g_snap[g_order[0]];
      const TrackerSlot& c = g_snap[g_order[cur]];
      if (riskClass(c) == riskClass(best) && (best.rssiAvg - c.rssiAvg) <= kStickyRssiMarginDb) {
        focusPos = cur;
      }
    }
  }

  const ButtonEvent btn = pollButton(now);
#if AIRWATCH_IN_MULTIWATCH
  // Short press belongs to MultiWatch (next app). Hold: lock -> next -> ... -> AUTO.
  if (btn == kBtnLong && m > 0) {
    if (!g_locked) g_locked = true;
    else if (focusPos + 1 < m) focusPos++;
    else g_locked = false;
  }
#else
  if (btn == kBtnLong) {
    g_locked = false;
  } else if (btn == kBtnShort && m > 0) {
    if (!g_locked) {
      g_locked = true;  // freeze on what is shown
    } else {
      focusPos = (focusPos + 1) % m;  // next tracker
    }
  }
#endif

  if (focusPos >= 0) memcpy(g_focusMac, g_snap[g_order[focusPos]].mac, 6);
  else memset(g_focusMac, 0, 6);

  // 4) Draw.
  char buf[48];
  snprintf(buf, sizeof(buf), "%d", m);
  setText(g_countLabel, buf);
  snprintf(buf, sizeof(buf), "%d", sepCount);
  setText(g_sepLabel, buf);
  setTextColor(g_sepLabel, sepCount > 0 ? kColOrange : kColText);

  if (g_locked) snprintf(buf, sizeof(buf), "LOCK %d/%d", focusPos + 1, m);
  else snprintf(buf, sizeof(buf), "AUTO");
  setText(g_modeLabel, buf);
  setTextColor(g_modeLabel, g_locked ? kColYellow : kColCyan);

  if (focusPos < 0) {
    setText(g_typeLabel, "No trackers");
    setTextColor(g_typeLabel, kColText);
    setText(g_stateLabel, "listening...");
    setTextColor(g_stateLabel, kColDim);
    setText(g_rssiLabel, "-- dBm");
    setText(g_seenLabel, "");
    lv_bar_set_value(g_bar, 0, LV_ANIM_OFF);
  } else {
    const TrackerSlot& f = g_snap[g_order[focusPos]];
    const int cls = riskClass(f);
    const uint32_t col = classColor(cls);

    setText(g_typeLabel, kTypeName[f.type]);
    setTextColor(g_typeLabel, col);
    setText(g_stateLabel, classText(cls));
    setTextColor(g_stateLabel, col);
    snprintf(buf, sizeof(buf), "%d dBm  %s", f.rssiAvg, proximityText(f.rssiAvg));
    setText(g_rssiLabel, buf);

    char dur[16];
    formatDuration(now - f.firstSeenMs, dur, sizeof(dur));
    snprintf(buf, sizeof(buf), "seen %s  ..%02X%02X", dur, f.mac[4], f.mac[5]);
    setText(g_seenLabel, buf);

    lv_bar_set_value(g_bar, static_cast<int>(rssiToT(f.rssiAvg) * 100.0f + 0.5f), LV_ANIM_OFF);
    setBarColor(col);
  }

  for (int r = 0; r < kListRows; r++) {
    if (r >= m) {
      setText(g_rowName[r], "");
      setText(g_rowRssi[r], "");
      setText(g_rowAge[r], "");
      continue;
    }
    const TrackerSlot& s = g_snap[g_order[r]];
    const uint32_t col = classColor(riskClass(s));
    snprintf(buf, sizeof(buf), "%s%s", (r == focusPos) ? ">" : " ", kTypeShort[s.type]);
    setText(g_rowName[r], buf);
    snprintf(buf, sizeof(buf), "%d", s.rssiAvg);
    setText(g_rowRssi[r], buf);
    formatAgeShort(now - s.firstSeenMs, buf, sizeof(buf));
    setText(g_rowAge[r], buf);
    setTextColor(g_rowName[r], col);
    setTextColor(g_rowRssi[r], col);
    setTextColor(g_rowAge[r], col);
  }

  // Banner
  if (followCount > 0) {
    snprintf(buf, sizeof(buf), "! FOLLOWING: %d !", followCount);
    setText(g_bannerLabel, buf);
    const bool flash = ((now / 500) % 2) == 0;
    setBannerColor(flash ? 0xB00020 : 0x4A0010);
    setTextColor(g_bannerLabel, kColText);
  } else if (g_locked) {
    setText(g_bannerLabel, AIRWATCH_IN_MULTIWATCH ? "hold BOOT = next" : "hold BOOT = auto");
    setBannerColor(kColPanel);
    setTextColor(g_bannerLabel, kColYellow);
  } else if (m == 0) {
    static const char* const kDots[] = {"scanning", "scanning.", "scanning..", "scanning..."};
    setText(g_bannerLabel, kDots[(now / 400) % 4]);
    setBannerColor(kColPanel);
    setTextColor(g_bannerLabel, kColDim);
  } else {
    setText(g_bannerLabel, AIRWATCH_IN_MULTIWATCH ? "hold BOOT = lock" : "BOOT = lock / next");
    setBannerColor(kColPanel);
    setTextColor(g_bannerLabel, kColDim);
  }

  if (g_log.active()) {
    lv_obj_remove_flag(g_sdIcon, LV_OBJ_FLAG_HIDDEN);
    setTextColor(g_sdIcon, followCount > 0 ? kColText : kColRed);  // stay visible on the red alert banner
  } else {
    lv_obj_add_flag(g_sdIcon, LV_OBJ_FLAG_HIDDEN);
  }

  // 5) LED.
  if (focusPos < 0) {
    setLedColor(LED_OFF, 0);
    return;
  }

  if (followCount > 0 && !g_locked) {
    // Attention pattern: red double flash every second.
    const uint32_t ph = now % 1000;
    const bool on = (ph < 80) || (ph >= 200 && ph < 280);
    setLedColor(on ? LED_RED : LED_OFF, on ? 100 : 0);
    return;
  }

  const TrackerSlot& f = g_snap[g_order[focusPos]];
  const int cls = riskClass(f);
  if (cls == 0 && !g_locked) {
    // Only owner-nearby trackers around: dim steady green, no pulsing.
    setLedColor(LED_GREEN, 8);
    return;
  }

  // Proximity "geiger" pulse: faster and brighter the closer the tag.
  if (f.rssiAvg >= kVeryCloseRssiDbm) {
    setLedColor(classLed(cls), 100);
    return;
  }
  const float t = rssiToT(f.rssiAvg);
  const float hz = kMinPulseHz + (kMaxPulseHz - kMinPulseHz) * t;
  const float phase = (static_cast<float>(now) / 1000.0f) * (2.0f * kPi * hz);
  const float s = 0.5f * (1.0f + sinf(phase));
  const uint8_t peak = static_cast<uint8_t>(30.0f + 70.0f * t);
  const uint8_t trough = 4;
  setLedColor(classLed(cls), static_cast<uint8_t>(trough + (peak - trough) * s));
}

void uiTimerCb(lv_timer_t* t) {
  (void)t;
  uiTick();
}

}  // namespace

void Airwatch_Init(void) {
  pinMode(kBootPin, INPUT_PULLUP);

  g_rgb.begin();
  g_rgb.setBrightness(255);
  g_rgb.clear();
  g_rgb.show();

  buildUi();

  g_log.open("airwatch", "trk_", "csv", "uptime_s,event,type,state,mac,rssi_dbm,present_s,adv_hex\n");

  xTaskCreatePinnedToCore(bleTask, "ble_scan", 4096, nullptr, 1, nullptr, 0);

  lv_timer_create(uiTimerCb, kUiIntervalMs, nullptr);
  uiTick();
}
