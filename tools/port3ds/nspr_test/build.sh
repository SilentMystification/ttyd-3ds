#!/bin/sh
# Builds the sprite-run host test (see nspr_test.c) into build/nspr_test/.
set -eu
repo=$(cd "$(dirname "$0")/../../.." && pwd)
mkdir -p "$repo/build/nspr_test"
${CC:-cc} -std=c11 -O2 -Wall -Wextra -Werror -I "$repo/port3ds/game/gx" \
    "$repo/tools/port3ds/nspr_test/nspr_test.c" -o "$repo/build/nspr_test/nspr_test"
echo "built build/nspr_test/nspr_test"
