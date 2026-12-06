#pragma once
#include <Arduino.h>
#include <SPI.h>
#include "Board.h"   // pins of the C6 or S3 board
#define LCD_WIDTH   172 //LCD width
#define LCD_HEIGHT  320 //LCD height

#define SPIFreq                        BOARD_LCD_SPI_HZ
#define EXAMPLE_PIN_NUM_MISO           BOARD_LCD_MISO
#define EXAMPLE_PIN_NUM_MOSI           BOARD_LCD_MOSI
#define EXAMPLE_PIN_NUM_SCLK           BOARD_LCD_SCLK
#define EXAMPLE_PIN_NUM_LCD_CS         BOARD_LCD_CS
#define EXAMPLE_PIN_NUM_LCD_DC         BOARD_LCD_DC
#define EXAMPLE_PIN_NUM_LCD_RST        BOARD_LCD_RST
#define EXAMPLE_PIN_NUM_BK_LIGHT       BOARD_LCD_BL
#define Frequency       1000     
#define Resolution      10       

#define VERTICAL   0
#define HORIZONTAL 1

#define Offset_X 34
#define Offset_Y 0


void LCD_SetCursor(uint16_t x1, uint16_t y1, uint16_t x2,uint16_t y2);

void LCD_Init(void);
void LCD_SetCursor(uint16_t Xstart, uint16_t Ystart, uint16_t Xend, uint16_t  Yend);
void LCD_addWindow(uint16_t Xstart, uint16_t Ystart, uint16_t Xend, uint16_t Yend,uint16_t* color);

void Backlight_Init(void);
void Set_Backlight(uint8_t Light);
