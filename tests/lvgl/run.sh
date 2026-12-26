#!/bin/sh
# Tests the exported file in real LVGL. Usage: tests/lvgl/run.sh <lvgl folder> <worker.lva 50x50> <bell.lva> <scene.lva 240x320>
set -e
cd "$(dirname "$0")"
lvgl=$1; app=../../target/release/esp32-media-encoder; out=$(mktemp -d)
trap 'rm -rf "$out" project/my_animations.cpp' EXIT
$app export "Worker=$2" "Bell=$3" "Panel=$4" -o project/my_animations.cpp
san="-fsanitize=address,undefined -fno-sanitize-recover=undefined"
find "$lvgl/src" -name '*.c' | xargs -P "$(nproc)" -n 20 sh -c 'cd "$0" && gcc -c -O1 -w -DLV_CONF_INCLUDE_SIMPLE -I"$1" -I"$2" $(shift 2; printf "%s " "$@")' "$out" "$PWD" "$lvgl"
flags="-O1 -g -Wall -Wextra -DLV_CONF_INCLUDE_SIMPLE -I. -isystem $lvgl $san"
g++ $flags -Werror -c project/my_animations.cpp -Iproject -o "$out/exported.obj"
gcc $flags -Werror -x c -c project/my_animations.cpp -Iproject -o "$out/as_c.obj"   # ESP-IDF builds it as C
g++ $flags -c test.cpp -o "$out/test.obj"
g++ $san -o "$out/test" "$out/test.obj" "$out/exported.obj" "$out"/*.o -lm
"$out/test" "$2" "$3" "$4"
