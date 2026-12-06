// MultiWatch: AirWatch, BleWatch and Bandwatch in one firmware.
// BOOT = next app, double-tap RESET = previous app. See README.md.
//
// Arduino IDE: Tools -> Partition Scheme -> "No FS 4MB (2MB APP x2)"
// (the three apps together do not fit the default 1.2 MB app partition).
//
// The app sources in this folder are copies; edit them in airwatch/, blewatch/,
// bandwatch/ and common/, then run tools/sync_shared.sh.

#include "Display_ST7789.h"
#include "LVGL_Driver.h"
#include "multiwatch.h"

void setup() {
  Serial.begin(115200);
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0);  // never stall when a PC is attached but not reading
#endif
  Multiwatch_Setup();  // picks the app
  LCD_Init();
  Lvgl_Init();         // runs the selected app's init
  Multiwatch_ShowSplash();
}

void loop() {
  Timer_Loop();
  Multiwatch_Loop();
  delay(5);
}
