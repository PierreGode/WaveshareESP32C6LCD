#include "SdLogger.h"
#include <SD.h>
#include <SPI.h>
#include "Board.h"
#include <stdarg.h>
#include <string.h>

namespace sdlog {
namespace {

constexpr int kSdCsPin = BOARD_SD_CS;
constexpr uint32_t kSdFreqHz = 20000000;  // C6: the LCD runs at 80 MHz on the same bus
constexpr int kMaxWriters = 4;

int8_t g_state = -1;  // -1 not tried, 0 no card, 1 mounted
Writer* g_writers[kMaxWriters] = {nullptr};

void track(Writer* w) {
  for (auto& slot : g_writers) {
    if (slot == w) return;
  }
  for (auto& slot : g_writers) {
    if (!slot) {
      slot = w;
      return;
    }
  }
}

void untrack(Writer* w) {
  for (auto& slot : g_writers) {
    if (slot == w) slot = nullptr;
  }
}

}  // namespace

bool mount() {
  if (g_state >= 0) return g_state == 1;
  pinMode(kSdCsPin, OUTPUT);
  digitalWrite(kSdCsPin, HIGH);
#if BOARD_SD_OWN_BUS
  // S3: the TF slot has its own pins, driven by the second SPI controller.
  static SPIClass sdSpi(HSPI);
  sdSpi.begin(BOARD_SD_SCLK, BOARD_SD_MISO, BOARD_SD_MOSI, kSdCsPin);
  const bool ok = SD.begin(kSdCsPin, sdSpi, kSdFreqHz, "/sd", 4, false) && SD.cardType() != CARD_NONE;
#else
  // C6: SPI is already started by LCD_Init() with the board's pins; SD reuses it.
  const bool ok = SD.begin(kSdCsPin, SPI, kSdFreqHz, "/sd", 4, false) && SD.cardType() != CARD_NONE;
#endif
  g_state = ok ? 1 : 0;
  if (ok) {
    Serial.printf("[sd] card mounted (%llu MB)\n", SD.cardSize() / (1024ULL * 1024ULL));
  } else {
    Serial.printf("[sd] no card - logging disabled\n");
  }
  return ok;
}

bool mounted() { return g_state == 1; }

bool Writer::open(const char* dir, const char* prefix, const char* ext, const char* header) {
  close();
  if (!mount()) return false;

  char d[24];
  snprintf(d, sizeof(d), "/%s", dir);
  if (!SD.exists(d)) SD.mkdir(d);

  for (int n = 1; n <= 9999; n++) {
    snprintf(path_, sizeof(path_), "%s/%s%04d.%s", d, prefix, n, ext);
    if (!SD.exists(path_)) {
      file_ = SD.open(path_, FILE_WRITE);
      break;
    }
  }
  if (!file_) {
    Serial.printf("[sd] could not create a file in %s\n", d);
    path_[0] = '\0';
    return false;
  }

  active_ = true;
  dirty_ = false;
  bytes_ = 0;
  lastFlushMs_ = millis();
  track(this);
  Serial.printf("[sd] writing %s\n", path_);
  if (header) write(header, strlen(header));
  return active_;
}

size_t Writer::write(const void* data, size_t len) {
  if (!active_ || len == 0) return 0;
  const size_t n = file_.write(static_cast<const uint8_t*>(data), len);
  if (n != len) {
    Serial.printf("[sd] write failed on %s (card full or removed) - logging stopped\n", path_);
    file_.close();
    active_ = false;
    untrack(this);
    return n;
  }
  bytes_ += n;
  dirty_ = true;
  return n;
}

size_t Writer::printf(const char* fmt, ...) {
  if (!active_) return 0;
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n <= 0) return 0;
  if (n >= static_cast<int>(sizeof(buf))) n = sizeof(buf) - 1;
  return write(buf, static_cast<size_t>(n));
}

void Writer::flushIfDue(uint32_t nowMs, uint32_t everyMs) {
  if (active_ && dirty_ && (nowMs - lastFlushMs_) >= everyMs) flush();
}

void Writer::flush() {
  if (!active_) return;
  file_.flush();
  dirty_ = false;
  lastFlushMs_ = millis();
}

void Writer::close() {
  if (active_) {
    file_.flush();
    file_.close();
  }
  active_ = false;
  dirty_ = false;
  untrack(this);
}

const char* Writer::name() const {
  const char* slash = strrchr(path_, '/');
  return slash ? slash + 1 : path_;
}

void flushAll() {
  for (auto* w : g_writers) {
    if (w) w->flush();
  }
}

const char* firstActivePath() {
  for (auto* w : g_writers) {
    if (w && w->active()) return w->path();
  }
  return nullptr;
}

}  // namespace sdlog
