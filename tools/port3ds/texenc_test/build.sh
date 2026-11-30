#!/bin/sh
# Host test of the GameCube texel encoders (port3ds/game/gx/gx_texenc.c, the copy-target read-back).
# Run: tools/port3ds/texenc_test/build.sh && build/texenc_test/texenc_test
set -e
cd "$(dirname "$0")/../../.."
mkdir -p build/texenc_test
gcc -std=gnu11 -O1 -Wall -Wextra -Iport3ds/game/gx tools/port3ds/texenc_test/texenc_test.c port3ds/game/gx/gx_texenc.c \
    -o build/texenc_test/texenc_test
