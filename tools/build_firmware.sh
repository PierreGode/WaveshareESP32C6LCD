#!/usr/bin/env bash
# Builds the sketches for both boards and refreshes the web-flasher files:
#   firmware/<project>/esp32c6/   Waveshare ESP32-C6-LCD-1.47
#   firmware/<project>/esp32s3/   Waveshare ESP32-S3-LCD-1.47
#   firmware/<project>/manifest.json lists both builds; ESP Web Tools picks the
#   one that matches the chip it finds.
#
#   tools/build_firmware.sh                 # all projects, both boards
#   tools/build_firmware.sh airwatch        # just one
#   BOARDS=s3 tools/build_firmware.sh       # one board only (c6 or s3)
#
# Needs arduino-cli with the esp32 core (3.x) and the libraries "lvgl" (9.x)
# and "Adafruit NeoPixel". Each sketch's own lv_conf.h is used, so nothing has
# to be copied into the Arduino libraries folder.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PROJECTS=("$@")
[ ${#PROJECTS[@]} -eq 0 ] && PROJECTS=(multiwatch airwatch blewatch bandwatch)
read -r -a BUILD_BOARDS <<< "${BOARDS:-c6 s3}"

# USB CDC On Boot: Serial goes to the USB port, so the installer's console shows logs.
# DIO flash mode works on every flash chip (QIO does not).
declare -A FQBN=(
  [c6]="esp32:esp32:esp32c6:CDCOnBoot=cdc,FlashMode=dio"
  [s3]="esp32:esp32:esp32s3:CDCOnBoot=cdc,USBMode=hwcdc,FlashMode=dio,FlashSize=16M,PSRAM=opi"
)
declare -A CHIP_DIR=([c6]="esp32c6" [s3]="esp32s3")
declare -A CHIP_FAMILY=([c6]="ESP32-C6" [s3]="ESP32-S3")
# Partition scheme. On the C6 (4 MB flash) MultiWatch holds all three apps and
# needs the 2 MB app partition; the S3 has 16 MB, so every build gets 3 MB.
partition_opts() {
  case "$1:$2" in
    c6:multiwatch) echo ",PartitionScheme=no_fs" ;;
    c6:*)          echo "" ;;
    s3:*)          echo ",PartitionScheme=app3M_fat9M_16MB" ;;
  esac
}

for b in "${BUILD_BOARDS[@]}"; do
  [ -n "${FQBN[$b]:-}" ] || { echo "unknown board: $b (use c6 or s3)" >&2; exit 1; }
done

"$ROOT/tools/sync_shared.sh"

VERSION="$(date -u +%Y.%m.%d)-$(git -C "$ROOT" rev-parse --short HEAD)"
if [ -n "$(git -C "$ROOT" status --porcelain -- "${PROJECTS[@]/#/$ROOT/}" "$ROOT/common")" ]; then
  VERSION="$VERSION-dirty"
fi

CORE_DIR="$(arduino-cli config get directories.data)/packages/esp32/hardware/esp32"
BOOT_APP0="$(find "$CORE_DIR" -path '*tools/partitions/boot_app0.bin' | sort -V | tail -1)"
[ -f "$BOOT_APP0" ] || { echo "boot_app0.bin not found under $CORE_DIR" >&2; exit 1; }

declare -A NAMES=([multiwatch]="MultiWatch" [airwatch]="AirWatch" [blewatch]="BleWatch" [bandwatch]="Bandwatch")

# Offset (decimal) of a partition in the build's partitions.csv.
part_offset() {
  local hex
  hex="$(awk -F, -v n="$2" '{ gsub(/[ \t]/, "") } $1 == n { print $4; exit }' "$1")"
  [ -n "$hex" ] && echo "$((hex))"
}

for p in "${PROJECTS[@]}"; do
  [ -f "$ROOT/$p/$p.ino" ] || { echo "unknown project: $p" >&2; exit 1; }
  out="$ROOT/firmware/$p"
  for b in "${BUILD_BOARDS[@]}"; do
    chip="${CHIP_DIR[$b]}"
    echo "=== $p for $chip ($VERSION)"
    build="$(mktemp -d)"
    extra="-DLV_CONF_INCLUDE_SIMPLE -I$ROOT/$p"
    arduino-cli compile --fqbn "${FQBN[$b]}$(partition_opts "$b" "$p")" --build-path "$build" \
      --build-property "compiler.c.extra_flags=$extra" \
      --build-property "compiler.cpp.extra_flags=$extra" \
      "$ROOT/$p" | tail -2

    dir="$out/$chip"
    mkdir -p "$dir"
    cp "$build/$p.ino.bootloader.bin" "$dir/bootloader.bin"
    cp "$build/$p.ino.partitions.bin" "$dir/partitions.bin"
    cp "$BOOT_APP0" "$dir/boot_app0.bin"
    cp "$build/$p.ino.bin" "$dir/$p.bin"
    # Bootloader at 0x0 on both chips; the rest from the partition table.
    otadata="$(part_offset "$build/partitions.csv" otadata)"
    app0="$(part_offset "$build/partitions.csv" app0)"
    [ -n "$otadata" ] && [ -n "$app0" ] || { echo "no otadata/app0 in $build/partitions.csv" >&2; exit 1; }
    printf '%s %s\n' "$otadata" "$app0" > "$dir/offsets"
    rm -rf "$build"
    echo "    -> firmware/$p/$chip/ ($(du -k "$dir/$p.bin" | cut -f1) KB app)"
  done

  # One manifest with every board that has a build.
  builds=""
  for b in c6 s3; do
    dir="$out/${CHIP_DIR[$b]}"
    [ -f "$dir/$p.bin" ] && [ -f "$dir/offsets" ] || continue
    read -r otadata app0 < "$dir/offsets"
    [ -n "$builds" ] && builds="$builds,"
    builds="$builds
    {
      \"chipFamily\": \"${CHIP_FAMILY[$b]}\",
      \"parts\": [
        { \"path\": \"${CHIP_DIR[$b]}/bootloader.bin\", \"offset\": 0 },
        { \"path\": \"${CHIP_DIR[$b]}/partitions.bin\", \"offset\": 32768 },
        { \"path\": \"${CHIP_DIR[$b]}/boot_app0.bin\", \"offset\": $otadata },
        { \"path\": \"${CHIP_DIR[$b]}/$p.bin\", \"offset\": $app0 }
      ]
    }"
  done
  cat > "$out/manifest.json" <<EOF
{
  "name": "${NAMES[$p]:-$p}",
  "version": "$VERSION",
  "new_install_prompt_erase": true,
  "builds": [$builds
  ]
}
EOF
done
