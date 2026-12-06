#pragma once
// Shared micro-SD logging for the Waveshare ESP32-C6 / ESP32-S3 1.47" LCD.
//
// On the C6 the TF slot sits on the LCD's SPI bus (pins in Board.h). The
// display driver toggles its own chip-select per transfer, so the bus can be
// shared, but all file I/O must happen on the task that drives the LCD (the
// Arduino loop / LVGL timers). Never write from BLE or Wi-Fi callbacks. The S3
// gives the slot its own bus; the same rule keeps the code the same for both.
//
// Canonical copy lives in common/; tools/sync_shared.sh copies it into each sketch.

#include <Arduino.h>
#include <FS.h>

namespace sdlog {

// Mounts the card once; later calls return the cached result.
bool mount();
bool mounted();

class Writer {
 public:
  // Opens /<dir>/<prefix>NNNN.<ext> with the next free number and writes
  // `header` (if given). Returns false when there is no card.
  bool open(const char* dir, const char* prefix, const char* ext, const char* header = nullptr);
  size_t write(const void* data, size_t len);
  size_t printf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
  void flushIfDue(uint32_t nowMs, uint32_t everyMs = 2000);
  void flush();
  void close();

  bool active() const { return active_; }
  const char* path() const { return path_; }
  const char* name() const;  // file name without the directory
  uint32_t bytes() const { return bytes_; }

 private:
  File file_;
  char path_[48] = {0};
  uint32_t bytes_ = 0;
  uint32_t lastFlushMs_ = 0;
  bool active_ = false;
  bool dirty_ = false;
};

// Flushes every open writer (call before a restart).
void flushAll();

// Path of the first open writer, or nullptr.
const char* firstActivePath();

}  // namespace sdlog
