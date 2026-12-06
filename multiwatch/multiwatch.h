#pragma once
// MultiWatch: AirWatch, BleWatch and Bandwatch in one firmware.
//
//   BOOT (short press)   next app
//   RESET double-tap     previous app
//   power on             last used app
//
// Switching restarts the board, so only one radio stack (BLE or Wi-Fi) runs at a time.

#ifdef __cplusplus
extern "C" {
#endif

void Multiwatch_Setup(void);       // first thing in setup(): picks the app
void Multiwatch_StartApp(void);    // called from Lvgl_Init(): runs the app's init
void Multiwatch_ShowSplash(void);  // after Lvgl_Init(): app name + SD status for 2.5 s
void Multiwatch_Loop(void);        // from loop(): BOOT button, double-reset window

#ifdef __cplusplus
}
#endif
