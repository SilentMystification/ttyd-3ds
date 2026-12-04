#!/usr/bin/env bash
# Build the Luma3DS watchdog payload (GPLv3, see README.md).
#
#   third_party/luma-watchdog/build.sh
#
# 1. Clones LumaTeam/Luma3DS at the pinned tag into build/luma-watchdog/Luma3DS (gitignored) and checks the commit.
# 2. Resets that checkout to the tag and applies patches/*.patch (git apply, no commits).
# 3. Builds boot.firm in the docker image from docker/Dockerfile (devkitARM + firmtool).
# 4. Writes build/luma-watchdog/boot.firm and build/luma-watchdog/start_<button>.firm (copy, name used on the SD card).
#
# Never pushes anywhere and touches no console. Needs docker, git, curl access to github.com.

set -euo pipefail

LUMA_URL=https://github.com/LumaTeam/Luma3DS
LUMA_TAG=v13.5
LUMA_COMMIT=a50bf165f04f91c1bcf8a9384f773d4855cf50e1
PAYLOAD_BUTTON=${PAYLOAD_BUTTON:-x}    # start_<button>.firm; override with PAYLOAD_BUTTON=...

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
out="$repo/build/luma-watchdog"
src="$out/Luma3DS"

mkdir -p "$out"

if [ ! -d "$src/.git" ]; then
    echo "build.sh: cloning Luma3DS $LUMA_TAG"
    git clone -q --branch "$LUMA_TAG" "$LUMA_URL" "$src"
fi

got=$(git -C "$src" rev-parse "$LUMA_TAG^{commit}")
if [ "$got" != "$LUMA_COMMIT" ]; then
    echo "build.sh: tag $LUMA_TAG is $got, expected $LUMA_COMMIT" >&2
    exit 1
fi

git -C "$src" checkout -q -f --detach "$LUMA_TAG"
git -C "$src" clean -q -fdx
for p in "$here"/patches/*.patch; do
    echo "build.sh: applying $(basename "$p")"
    git -C "$src" apply --whitespace=nowarn "$p"
done

# Pure instruction helpers (not part of a patch, so the host self-test compiles the very same file).
cp "$here/src/wdprobe_arm.h" "$src/arm9/source/wdprobe_arm.h"
cp "$here/src/wdprobe_a0.h" "$src/arm9/source/wdprobe_a0.h"   # stage A0 survey helpers (also compiled by the self-test)

# Host self-test of the branch encoder, store decoder, handler finder and trampoline builder on the values of the
# first console crash (site 0x08007B84, word 0xE5A05004, trampoline 0x01FF8DA0). A failure stops the build.
echo "build.sh: host self-test"
cc -Wall -Wextra -Werror -O1 -o "$out/wdprobe_selftest" "$here/selftest/wdprobe_selftest.c"
"$out/wdprobe_selftest" | tee "$out/wdprobe_selftest.log"

dockerfile="$here/docker/Dockerfile"
tag="ctrdk-luma-wd:$(sha256sum "$dockerfile" | cut -c1-12)"
if ! docker image inspect "$tag" >/dev/null 2>&1; then
    echo "build.sh: building image $tag"
    docker build -t "$tag" "$here/docker"
fi

# Luma's Makefile runs "git describe" in the checkout: the tag must be visible and the directory trusted.
docker run --rm \
    --user "$(id -u):$(id -g)" \
    -e HOME=/tmp \
    -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e GIT_CONFIG_VALUE_0='*' \
    -v "$src:/work" \
    -w /work \
    "$tag" \
    sh -c 'make clean >/dev/null 2>&1; make -j"$(nproc)" boot.firm'

# ITCM budget: the ITCM image (code, data, bss) must end below the ITCM stack, 0x01FFA800, and the probe state
# must really live in ITCM (Kernel9 reuses the main-memory copy of Luma).
docker run --rm \
    --user "$(id -u):$(id -g)" \
    -v "$src:/work" \
    -w /work \
    "$tag" \
    sh -c '"$DEVKITARM/bin/arm-none-eabi-nm" arm9/arm9.elf' > "$out/arm9.nm"
itcm_end=$(awk '$3 == "__itcm_end__" {print $1}' "$out/arm9.nm")
if [ -z "$itcm_end" ]; then
    echo "build.sh: __itcm_end__ not found in arm9.elf" >&2
    exit 1
fi
echo "build.sh: __itcm_end__ = 0x$itcm_end (limit 0x01ffa800)"
if [ $((16#$itcm_end)) -ge $((16#01ffa800)) ]; then
    echo "build.sh: ITCM image overlaps the ITCM stack (__itcm_end__ >= 0x01FFA800)" >&2
    exit 1
fi
for sym in wdprobeIrqC wdprobeIrqStub wdprobeTramp ledPattern armed gaveUp ledState idlePolls ticksSinceWrite; do
    a=$(awk -v s="$sym" '$3 == s {print $1}' "$out/arm9.nm")
    if [ -z "$a" ] || [ $((16#$a)) -lt $((16#01ff8000)) ] || [ $((16#$a)) -ge $((16#01ffa800)) ]; then
        echo "build.sh: symbol $sym is not in ITCM (address: ${a:-missing})" >&2
        exit 1
    fi
done

# The ITCM IRQ code must not call anything outside ITCM (no memset, no division helper, no non-inlined helper).
docker run --rm \
    --user "$(id -u):$(id -g)" \
    -v "$src:/work" \
    -w /work \
    "$tag" \
    sh -c '"$DEVKITARM/bin/arm-none-eabi-objdump" -d --disassemble=wdprobeIrqC arm9/arm9.elf' > "$out/wdprobeIrqC.dis"
if ! grep -q 'wdprobeIrqC' "$out/wdprobeIrqC.dis"; then
    echo "build.sh: wdprobeIrqC not disassembled" >&2
    exit 1
fi
if grep -Eq '[[:space:]]bl(x)?(eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le)?[[:space:]]' "$out/wdprobeIrqC.dis"; then
    echo "build.sh: wdprobeIrqC contains a call (bl/blx); it must be self-contained in ITCM" >&2
    exit 1
fi

cp "$src/boot.firm" "$out/boot.firm"
cp "$src/boot.firm" "$out/start_${PAYLOAD_BUTTON}.firm"

# Leave the checkout clean again so the next run starts from the tag.
git -C "$src" checkout -q -f --detach "$LUMA_TAG"
git -C "$src" clean -q -fdx

ls -l "$out/boot.firm" "$out/start_${PAYLOAD_BUTTON}.firm"
sha256sum "$out/boot.firm"
