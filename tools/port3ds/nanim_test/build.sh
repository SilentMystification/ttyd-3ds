#!/bin/sh
# Builds the nanim bake host test (see nanim_test.c) into build/nanim_test/.
set -eu
repo=$(cd "$(dirname "$0")/../../.." && pwd)
mkdir -p "$repo/build/nanim_test"
${CC:-cc} -std=c11 -O2 -Wall -Wextra -Werror -I "$repo/port3ds/game/gx" -I "$repo/port3ds/include" \
    "$repo/tools/port3ds/nanim_test/nanim_test.c" "$repo/port3ds/game/gx/gx_nobj_bake.c" \
    -o "$repo/build/nanim_test/nanim_test"
echo "built build/nanim_test/nanim_test"
