#include "Display_ST7789.h"
#include "LVGL_Driver.h"

void setup() {
  Serial.begin(115200);  // tracker events are logged here (115200 baud)
  LCD_Init();
  Lvgl_Init();
}

void loop() {
  Timer_Loop();
  delay(5);
}
