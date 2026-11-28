#!/bin/sh
# Host test of the retained-state delta (port3ds/game/gx/gx_ret_delta.h, switch nmap).
# Run: tools/port3ds/gx_ret_test/build.sh && build/gx_ret_test/gx_ret_test
set -e
cd "$(dirname "$0")/../../.."
mkdir -p build/gx_ret_test
gcc -std=gnu11 -O1 -Wall -Wextra -Iport3ds/game/gx tools/port3ds/gx_ret_test/gx_ret_test.c -o build/gx_ret_test/gx_ret_test
