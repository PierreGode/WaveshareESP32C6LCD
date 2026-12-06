#!/usr/bin/env bash
# Copies shared sources into the sketch folders. The Arduino IDE only compiles
# files that sit inside a sketch's own folder, so shared code is duplicated.
#
#   common/Board.h, common/SdLogger.*      -> every sketch
#   airwatch/Display_ST7789.*              -> blewatch/, bandwatch/
#   airwatch/, blewatch/, bandwatch/ app sources + drivers -> multiwatch/
#
# Edit the originals, never the copies. tools/build_firmware.sh runs this first.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

for p in airwatch blewatch bandwatch multiwatch; do
  cp common/Board.h common/SdLogger.h common/SdLogger.cpp "$p/"
done

for p in blewatch bandwatch; do
  cp airwatch/Display_ST7789.h airwatch/Display_ST7789.cpp "$p/"
done

cp airwatch/airwatch.h airwatch/airwatch.cpp \
   blewatch/blewatch.h blewatch/blewatch.cpp \
   bandwatch/bandwatch.h bandwatch/bandwatch.cpp \
   airwatch/Display_ST7789.h airwatch/Display_ST7789.cpp \
   airwatch/LVGL_Driver.h airwatch/lv_conf.h \
   multiwatch/

echo "shared sources synced"
