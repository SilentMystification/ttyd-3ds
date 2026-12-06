#!/usr/bin/env bash
# Build Corgi3DS (GPLv3, https://github.com/PSI-Rockin/Corgi3DS) for the ARM9 bench.
#
# The source is cloned OUTSIDE the repo history, into build/corgi3ds (git-ignored via build/), at a pinned
# commit, and our patches (tools/corgibench/patches/*.patch, GPLv3 as derived work of Corgi3DS) are applied
# to that checkout. Nothing of Corgi3DS is committed here.
#
# Needs: git, cmake, a C++ compiler, Qt5 (Core Gui Widgets) and GMP dev packages. No root needed if they are
# installed (Debian/Ubuntu: qtbase5-dev libgmp-dev libgmpxx4ldbl... or libgmp-dev). Qt5Multimedia is NOT needed
# (patch 0001 removes the unused dependency).
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
src="${CORGI_SRC:-$repo/build/corgi3ds}"
pin=38d3d3809bf57922aa40034e28fdf1d6e6856ad0     # master, 2020 (last commit)

if [ ! -d "$src/.git" ]; then
    git clone https://github.com/PSI-Rockin/Corgi3DS "$src"
fi
cd "$src"
git checkout -q "$pin"
if ! git diff --quiet; then
    echo "patches seem to be applied already (working tree is modified); skipping apply"
else
    for p in "$here"/patches/*.patch; do
        git apply "$p"
        echo "applied $(basename "$p")"
    done
fi

# -include cstdint: the 2020 sources miss that include and fail with GCC 13+.
# CMAKE_POLICY_VERSION_MINIMUM: the old CMakeLists fails with CMake 4.
cmake -S . -B b -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 "-DCMAKE_CXX_FLAGS=-include cstdint -w"
cmake --build b -j"$(nproc)"
echo "built: $src/b/Corgi3DS"
