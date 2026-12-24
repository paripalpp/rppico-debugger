#!/bin/sh
# ホストテスト (pico-sdk 不要)
set -e
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for req in 0 1; do
gcc -DGNDDET_REQUIRED=$req -std=c11 -g -Wall -Wextra -fsanitize=address,undefined -Isrc \
    tests/test_dap.c src/dap.c src/swd.c src/target_sense.c src/led.c -o "$out/test_dap"
"$out/test_dap"
done
gcc -std=c11 -g -Wall -Wextra -fsanitize=address,undefined -Isrc \
    tests/test_flash.c src/flasher.c src/stm32g4.c src/target_swd.c src/vfat.c src/image_store.c -o "$out/test_flash"
"$out/test_flash"
