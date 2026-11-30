#!/bin/sh
# ARM11 (devkitARM, the port's flags) build of port3ds/gcmath for size and instruction counts.
# Run from the repo root:  tools/port3ds/sinstudy/arm_build.sh [workdir]   (default build/sinarm)
# Writes <workdir>/gc_sincosf.dis (gc_sinf, gc_cosf, gc_sincosf) and prints section sizes.
set -e
W=${1:-build/sinarm}
mkdir -p "$W"
B=/opt/devkitpro/devkitARM/bin/arm-none-eabi-
F="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -O2 -ffunction-sections -fdata-sections -ffp-contract=off -Iport3ds/gcmath"
${B}gcc $F -c port3ds/gcmath/gc_sincosf.c -o "$W/gc_sincosf.o"
${B}gcc $F -c port3ds/gcmath/gc_fdlibm.c -o "$W/gc_fdlibm.o"
${B}objdump -d --no-show-raw-insn "$W/gc_sincosf.o" > "$W/gc_sincosf.dis"
${B}objdump -d --no-show-raw-insn "$W/gc_fdlibm.o" > "$W/gc_fdlibm.dis"
${B}size -A "$W/gc_sincosf.o" "$W/gc_fdlibm.o"
