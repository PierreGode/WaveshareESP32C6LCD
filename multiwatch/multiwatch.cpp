#include "multiwatch.h"
#include <Arduino.h>
#include <Preferences.h>
#include <esp_system.h>
#include <lvgl.h>
#include "Board.h"
#include "SdLogger.h"
#include "airwatch.h"
#include "blewatch.h"
#include "bandwatch.h"

namespace {

constexpr int kBootPin = BOARD_BOOT_PIN;

// Presses shorter than this switch app; longer holds belong to the app
// (AirWatch uses a hold to lock onto a tag).
constexpr uint32_t kShortPressMaxMs = 600;

// The RESET button cuts power to the chip, so a single press looks exactly like
// plugging the board in. A second press while the app is still starting (this
// window after setup() begins) is what selects the previous app.
constexpr uint32_t kDoubleResetWindowMs = 1500;

struct App {
  const char* name;
  void (*init)(void);
};

const App kApps[] = {
  {"AirWatch", Airwatch_Init},
  {"BleWatch", Blewatch_Init},
  {"Bandwatch", Bandwatch_Init},
};
constexpr uint8_t kAppCount = sizeof(kApps) / sizeof(kApps[0]);

Preferences g_prefs;
uint8_t g_app = 0;
bool g_resetArmed = false;
bool g_prevByReset = false;
uint32_t g_setupMs = 0;

lv_obj_t* showToast(const char* text) {
  lv_obj_t* box = lv_obj_create(lv_layer_top());
  lv_obj_set_width(box, 156);
  lv_obj_set_height(box, LV_SIZE_CONTENT);
  lv_obj_align(box, LV_ALIGN_BOTTOM_MID, 0, -8);
  lv_obj_set_style_bg_color(box, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(box, lv_color_hex(0x8BE9FD), 0);
  lv_obj_set_style_border_width(box, 1, 0);
  lv_obj_set_style_radius(box, 8, 0);
  lv_obj_set_style_pad_all(box, 6, 0);
  lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);

  lv_obj_t* lbl = lv_label_create(box);
  lv_label_set_text(lbl, text);
  lv_obj_set_width(lbl, LV_PCT(100));
  lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
  return box;
}

void deleteToastCb(lv_timer_t* t) {
  lv_obj_delete(static_cast<lv_obj_t*>(lv_timer_get_user_data(t)));
}

void switchTo(uint8_t app) {
  char text[48];
  snprintf(text, sizeof(text), LV_SYMBOL_RIGHT " %s", kApps[app].name);
  showToast(text);
  lv_refr_now(nullptr);

  sdlog::flushAll();
  g_prefs.putUChar("app", app);
  g_prefs.putBool("armed", false);  // a deliberate switch is not a double reset
  g_prefs.end();
  Serial.printf("[multiwatch] switching to %s\n", kApps[app].name);
  delay(200);
  esp_restart();
}

}  // namespace

void Multiwatch_Setup(void) {
  pinMode(kBootPin, INPUT_PULLUP);
  g_setupMs = millis();
  g_prefs.begin("multiwatch", false);

  const uint8_t stored = g_prefs.getUChar("app", 0);
  uint8_t app = (stored < kAppCount) ? stored : 0;

  // "armed" is set at every boot and cleared kDoubleResetWindowMs later. If it
  // is still set, the previous boot was cut short by RESET: go to the previous
  // app. Brown-outs (e.g. a car starting) are ignored.
  if (g_prefs.getBool("armed", false) && esp_reset_reason() != ESP_RST_BROWNOUT) {
    app = (app + kAppCount - 1) % kAppCount;
    g_prevByReset = true;
  }
  if (app != stored) g_prefs.putUChar("app", app);
  g_prefs.putBool("armed", true);
  g_resetArmed = true;
  g_app = app;

  Serial.printf("[multiwatch] %s (%u/%u)%s\n", kApps[app].name, app + 1, kAppCount,
                g_prevByReset ? " - selected by double RESET" : "");
}

void Multiwatch_StartApp(void) {
  kApps[g_app].init();
}

void Multiwatch_ShowSplash(void) {
  char sd[40];
  const char* path = sdlog::firstActivePath();
  if (path) {
    const char* slash = strrchr(path, '/');
    snprintf(sd, sizeof(sd), LV_SYMBOL_SD_CARD " %s", slash ? slash + 1 : path);
  } else {
    snprintf(sd, sizeof(sd), "%s", sdlog::mounted() ? "SD write error" : "no SD card");
  }
  char text[112];
  snprintf(text, sizeof(text), "%s  %u/%u\n%s\nBOOT = next app", kApps[g_app].name, g_app + 1, kAppCount, sd);
  lv_obj_t* box = showToast(text);
  lv_timer_t* t = lv_timer_create(deleteToastCb, 2500, box);
  lv_timer_set_repeat_count(t, 1);
}

void Multiwatch_Loop(void) {
  const uint32_t now = millis();

  if (g_resetArmed && (now - g_setupMs) >= kDoubleResetWindowMs) {
    g_prefs.putBool("armed", false);
    g_resetArmed = false;
  }

  static bool down = false;
  static uint32_t downAt = 0;
  const bool isDown = digitalRead(kBootPin) == LOW;
  if (isDown && !down) downAt = now;
  if (!isDown && down) {
    const uint32_t held = now - downAt;
    // Act on release, so BOOT is not held down while the chip restarts
    // (that would enter the ROM download mode).
    if (held >= 30 && held < kShortPressMaxMs) switchTo((g_app + 1) % kAppCount);
  }
  down = isDown;
}
