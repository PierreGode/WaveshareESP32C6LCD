#include "Display_ST7789.h"
#include "LVGL_Driver.h"

void setup() {
  Serial.begin(115200);  // tracker events are logged here (115200 baud)
#if ARDUINO_USB_MODE && ARDUINO_USB_CDC_ON_BOOT
  // Logging over native USB: never stall the UI when a PC is attached but no
  // terminal is reading (on car USB power there is no host and writes are dropped).
  // 1 ms, not 0: with 0 the core's retry counter (HWCDC::write, core 3.3.0)
  // wraps around and the first write that finds the buffer full waits until a
  // terminal opens the port - the screen froze while plugged into a PC.
  Serial.setTxTimeoutMs(1);
#endif
  LCD_Init();
  Lvgl_Init();
}

void loop() {
  Timer_Loop();
  delay(5);
}
