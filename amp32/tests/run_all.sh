#!/bin/sh
# Builds everything and runs the tests that need no hardware.
# Needs PICO_SDK_PATH and PIOLIB (raspberrypi/utils/piolib), and the tools in the AMP32 VM image amp32-fw.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-/tmp/amp32-build}
mkdir -p "$out"

echo "== Pico firmware"
cmake -S "$here/pico" -B "$out/pico" -G Ninja -DPICO_BOARD=pico2 -DAMP32_PRIVATE="${AMP32_PRIVATE:-}" ${PICOTOOL_SRC:+-DPICOTOOL_FETCH_FROM_GIT_PATH="$out/picotool"} > "$out/pico-cmake.log" 2>&1 || { tail -30 "$out/pico-cmake.log"; exit 1; }
cmake --build "$out/pico" > "$out/pico-build.log" 2>&1 || { grep -E 'error|warning' -A4 "$out/pico-build.log" | head -60; exit 1; }
grep -E 'warning: ' "$out/pico-build.log" | grep -F "$here" || true
arm-none-eabi-size "$out/pico/amp32_pico.elf" "$out/pico/amp32_pico_bench.elf"
pioasm=$(find "$out/pico" -name pioasm -type f | head -1)

echo "== Pi PIO header is up to date"
"$pioasm" -o c-sdk "$here/pi/link_tx.pio" "$out/link_tx.pio.h"
cmp "$out/link_tx.pio.h" "$here/pi/link_tx.pio.h"

echo "== Pi programs for the Pi 5 (64-bit Arm)"
cmake -S "$here/pi" -B "$out/pi-arm" -G Ninja -DPIOLIB="$PIOLIB" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc > "$out/pi-cmake.log"
cmake --build "$out/pi-arm" | grep -E 'warning|error|Linking' || true
test -x "$out/pi-arm/linktest"

echo "== Programs for this PC"
cmake -S "$here/pi" -B "$out/pi-pc" -G Ninja > /dev/null
cmake --build "$out/pi-pc" | grep -E 'warning|error' || true
gcc -D_GNU_SOURCE -std=gnu11 -O2 -Wall -Wextra -I"$here/common" -I"$here/pico" "$here/tests/fake_amp.c" "$here/pico/power.c" -o "$out/fake_amp" -lutil

echo "== Tests"
P="$out/pico/CMakeFiles"; inc=$(dirname "$(find "$out/pico" -name tdm8x4.pio.h | head -1)")
"$pioasm" -o c-sdk "$here/pico/tdm8x4.pio" "$out/tdm8x4.pio.h"
"$pioasm" -o c-sdk "$here/pico/link_rx.pio" "$out/link_rx.pio.h"
CF="-D_GNU_SOURCE -std=gnu11 -O2 -g -Wall -Wextra -DPICO_NO_HARDWARE=1 -I$out -I$here/common -I$here/pico -I$here/pi"
up="$here/../firmware/DSPi"                      # our filters against DSPi's own filter code
mkdir -p "$out/stub/hardware/structs"; : > "$out/stub/hardware/structs/m33.h"; : > "$out/stub/hardware/structs/sio.h"
gcc -std=gnu11 -O2 -w -DPICO_RP2350=1 -I"$out/stub" -I"$up" -ffunction-sections -fdata-sections -c "$up/crossover.c" -o "$out/up_crossover.o"
gcc -std=gnu11 -O2 -w -DPICO_RP2350=1 -I"$out/stub" -I"$up" '-D__noinline=' -ffunction-sections -fdata-sections -c "$up/dsp_pipeline.c" -o "$out/up_pipeline.o"
gcc -std=gnu11 -O2 -Wall -Wextra -DPICO_RP2350=1 -I"$out/stub" -I"$up" -I"$here/common" -I"$here/pi" "$here/tests/test_upstream.c" "$here/pi/dsp.c" "$out/up_crossover.o" "$out/up_pipeline.o" -Wl,--gc-sections -o "$out/test_upstream" -lm
"$out/test_upstream"
gcc $CF "$here/tests/test_pio.c" -o "$out/test_pio" -lm
gcc $CF -fsanitize=address,undefined "$here/tests/test_logic.c" "$here/pico/power.c" "$here/pi/dsp.c" "$here/pi/config.c" "$here/pi/players.c" "$here/pi/autopower.c" -o "$out/test_logic" -lm -lz 2>/dev/null || \
gcc $CF "$here/tests/test_logic.c" "$here/pico/power.c" "$here/pi/dsp.c" "$here/pi/config.c" "$here/pi/players.c" "$here/pi/autopower.c" -o "$out/test_logic" -lm
"$out/test_logic" "$here/pi/example.conf"
"$out/test_pio"
if [ -n "${AMP32_PRIVATE:-}" ]; then gcc $CF "$AMP32_PRIVATE/test_tas6884.c" "$AMP32_PRIVATE/tas6884.c" -o "$out/test_tas" && "$out/test_tas"; fi
python3 "$here/tests/test_api.py" "$out"
