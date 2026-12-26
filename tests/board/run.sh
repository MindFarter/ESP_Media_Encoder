#!/bin/sh
# Plays films on a simulated ESP32-S3. Needs ESP-IDF 5.4 (export.sh already run), Espressif's QEMU, LVGL_DIR set to an LVGL 9 folder,
# the encoder running with at least one 240-wide film in its Library,
# and a virtual network cable (as root): ip tuntap add dev esp0 mode tap; ip addr add 10.0.2.2/24 dev esp0; ip link set esp0 up
set -e
cd "$(dirname "$0")"
out=${1:-/tmp/film_test}
curl -s --fail-with-body "localhost:8565/api/pack/my_animations.cpp?panel=FilmPanel" -o main/my_animations.cpp || { cat main/my_animations.cpp; exit 1; }
# The board talks to the test, which passes everything on and can make the network slow or bad.
sed -i 's/, 8566, /, 8567, /' main/my_animations.cpp
cmake -G Ninja -B "$out" -DSDKCONFIG="$out/sdkconfig" -DIDF_TARGET=esp32s3 -DPYTHON_DEPS_CHECKED=1 -DESP_PLATFORM=1 -DCCACHE_ENABLE=0 . > "$out.cmake.log"
ninja -C "$out" > "$out.build.log" || { grep -A6 "error" "$out.build.log"; exit 1; }
# An SD card with two good films and two bad ones. The simulator has no card slot, so it is a FAT disk in flash, at the same address.
rm -rf "$out/card" && mkdir -p "$out/card/films"
python3 test.py --films "$out/card/films"
python "$IDF_PATH/components/fatfs/wl_fatfsgen.py" "$out/card" --output_file "$out/card.bin" --partition_size 0xdf0000 --sector_size 4096 --long_name_support > /dev/null
(cd "$out" && python -m esptool --chip esp32s3 merge_bin --fill-flash-size 16MB -o flash.bin @flash_args 0x210000 card.bin > /dev/null)
python3 test.py qemu-system-xtensa "$out/flash.bin"
