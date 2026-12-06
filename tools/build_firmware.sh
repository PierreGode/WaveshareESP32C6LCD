#!/usr/bin/env bash
# Builds the sketches and refreshes the web-flasher files in firmware/<project>/.
#
#   tools/build_firmware.sh                 # all projects (incl. multiwatch)
#   tools/build_firmware.sh airwatch        # just one
#
# Needs arduino-cli with the esp32 core (3.x) and the libraries "lvgl" (9.x)
# and "Adafruit NeoPixel". Each sketch's own lv_conf.h is used, so nothing has
# to be copied into the Arduino libraries folder.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# USB CDC On Boot: Serial goes to the USB port, so the installer's console shows logs.
# DIO flash mode works on every flash chip (QIO does not).
FQBN="${FQBN:-esp32:esp32:esp32c6:CDCOnBoot=cdc,FlashMode=dio}"
PROJECTS=("$@")
[ ${#PROJECTS[@]} -eq 0 ] && PROJECTS=(multiwatch airwatch blewatch bandwatch)

"$ROOT/tools/sync_shared.sh"

VERSION="$(date -u +%Y.%m.%d)-$(git -C "$ROOT" rev-parse --short HEAD)"
if [ -n "$(git -C "$ROOT" status --porcelain -- "${PROJECTS[@]/#/$ROOT/}")" ]; then
  VERSION="$VERSION-dirty"
fi

CORE_DIR="$(arduino-cli config get directories.data)/packages/esp32/hardware/esp32"
BOOT_APP0="$(find "$CORE_DIR" -path '*tools/partitions/boot_app0.bin' | sort -V | tail -1)"
[ -f "$BOOT_APP0" ] || { echo "boot_app0.bin not found under $CORE_DIR" >&2; exit 1; }

declare -A NAMES=([multiwatch]="MultiWatch" [airwatch]="AirWatch" [blewatch]="BleWatch" [bandwatch]="Bandwatch")
# MultiWatch holds all three apps and needs the 2 MB app partition.
declare -A EXTRA_OPTS=([multiwatch]=",PartitionScheme=no_fs")

for p in "${PROJECTS[@]}"; do
  [ -f "$ROOT/$p/$p.ino" ] || { echo "unknown project: $p" >&2; exit 1; }
  echo "=== $p ($VERSION)"
  build="$(mktemp -d)"
  extra="-DLV_CONF_INCLUDE_SIMPLE -I$ROOT/$p"
  arduino-cli compile --fqbn "$FQBN${EXTRA_OPTS[$p]:-}" --build-path "$build" \
    --build-property "compiler.c.extra_flags=$extra" \
    --build-property "compiler.cpp.extra_flags=$extra" \
    "$ROOT/$p" | tail -2

  out="$ROOT/firmware/$p"
  mkdir -p "$out"
  cp "$build/$p.ino.bootloader.bin" "$out/bootloader.bin"
  cp "$build/$p.ino.partitions.bin" "$out/partitions.bin"
  cp "$BOOT_APP0" "$out/boot_app0.bin"
  cp "$build/$p.ino.bin" "$out/$p.bin"
  rm -rf "$build"

  # ESP32-C6 flash layout: bootloader 0x0, partition table 0x8000,
  # otadata (boot_app0) 0xE000, app 0x10000.
  cat > "$out/manifest.json" <<EOF
{
  "name": "${NAMES[$p]:-$p}",
  "version": "$VERSION",
  "new_install_prompt_erase": true,
  "builds": [
    {
      "chipFamily": "ESP32-C6",
      "parts": [
        { "path": "bootloader.bin", "offset": 0 },
        { "path": "partitions.bin", "offset": 32768 },
        { "path": "boot_app0.bin", "offset": 57344 },
        { "path": "$p.bin", "offset": 65536 }
      ]
    }
  ]
}
EOF
  echo "    -> firmware/$p/ ($(du -k "$out/$p.bin" | cut -f1) KB app)"
done
