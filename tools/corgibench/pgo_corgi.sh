#!/usr/bin/env bash
# Optional: profile-guided rebuild of Corgi3DS (about 1.3x faster than the plain LTO/-O3 build from build_corgi.sh).
# Needs the owner files and an SD image (see run.sh). Result: build/corgi3ds/bgen/Corgi3DS ; use it with CORGI_EXE=...
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/../.." && pwd)
src="${CORGI_SRC:-$repo/build/corgi3ds}"; prof="$repo/build/corgipgo"
rm -rf "$prof" "$src/bgen"; mkdir -p "$prof"
common=(-S "$src" -B "$src/bgen" -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
cmake "${common[@]}" "-DCMAKE_CXX_FLAGS=-include cstdint -w -fprofile-generate -fprofile-update=single -fprofile-dir=$prof" -DCMAKE_EXE_LINKER_FLAGS=-fprofile-generate >/dev/null
cmake --build "$src/bgen" -j"$(nproc)"
CORGI_EXIT_CLEAN=1 CORGI_EXE="$src/bgen/Corgi3DS" "$here/run.sh" -s 900 -f 200 -b none -o "$repo/build/corgibench/out/pgo_train" >/dev/null
cmake "${common[@]}" "-DCMAKE_CXX_FLAGS=-include cstdint -w -fprofile-use -fprofile-correction -fprofile-dir=$prof" -DCMAKE_EXE_LINKER_FLAGS= >/dev/null
cmake --build "$src/bgen" -j"$(nproc)"
echo "PGO binary: $src/bgen/Corgi3DS"
