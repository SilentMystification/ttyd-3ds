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

dockerfile="$here/docker/Dockerfile"
tag="ttyd3ds-luma-wd:$(sha256sum "$dockerfile" | cut -c1-12)"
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

cp "$src/boot.firm" "$out/boot.firm"
cp "$src/boot.firm" "$out/start_${PAYLOAD_BUTTON}.firm"

# Leave the checkout clean again so the next run starts from the tag.
git -C "$src" checkout -q -f --detach "$LUMA_TAG"
git -C "$src" clean -q -fdx

ls -l "$out/boot.firm" "$out/start_${PAYLOAD_BUTTON}.firm"
sha256sum "$out/boot.firm"
