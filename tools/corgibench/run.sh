#!/usr/bin/env bash
# Run the ARM9 payload bench: Corgi3DS + owner files + SD image, headless, N seconds.
#
#   tools/corgibench/run.sh [options]
#     -s SECONDS   wall-clock run time (default 120; the emulator is slower than the console)
#     -f FRAMES    stop after this many emulated frames instead (0 = off)
#     -b BUTTON    button held at boot for the Luma payload: x (default), a, b, y, l, r, start, select, none
#     -r FRAME     release the button at this frame (default 0 = keep it held)
#     -i SDIMAGE   SD image from make_sd.py (default build/corgibench/sd.img)
#     -o OUTDIR    output directory (default build/corgibench/out/<time>)
#     -n NAND      NAND dump (default $CORGI_DATA/nand.bin)
#
# Owner files (NEVER in the repo, never uploaded) live in $CORGI_DATA (default ~/3ds-private):
#     boot9.bin   boot11.bin   nand.bin  (encrypted SysNAND dump with essential.exefs, from GodMode9)
# The NAND is copied to $CORGI_DATA/work/ for every run, so the dump itself is never written.
#
# Output: emu.log (emulator stdout; huge, IRQ lines are summarised in summary.txt), summary.txt,
#   sd_after.img, and the files copied back out of the SD image: watchdog_probe.log, ctrdk/loader.log,
#   luma/dumps/*.
# Exit: 0 = ran to the limit, 3 = emulation error (fatal), 4 = boot ROM / NAND / SD could not be opened,
#   2 = a required file is missing.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
data="${CORGI_DATA:-$HOME/3ds-private}"
exe="${CORGI_EXE:-$repo/build/corgi3ds/b/Corgi3DS}"

secs=120; frames=0; button=x; release=0
sd="$repo/build/corgibench/sd.img"; out=""; nand="$data/nand.bin"
while getopts "s:f:b:r:i:o:n:h" o; do
    case $o in
        s) secs=$OPTARG ;; f) frames=$OPTARG ;; b) button=$OPTARG ;; r) release=$OPTARG ;;
        i) sd=$OPTARG ;; o) out=$OPTARG ;; n) nand=$OPTARG ;;
        *) sed -n '2,22p' "$0"; exit 1 ;;
    esac
done

# Pad bit masks (HID bit order of Corgi3DS): A 1, B 2, Select 4, Start 8, Right 10, Left 20, Up 40, Down 80, R 100, L 200, X 400, Y 800
case $button in
    a) pad=1 ;; b) pad=2 ;; select) pad=4 ;; start) pad=8 ;; r) pad=100 ;; l) pad=200 ;;
    x) pad=400 ;; y) pad=800 ;; none) pad=0 ;;
    *) echo "unknown button: $button" >&2; exit 1 ;;
esac

missing=0
chk() { [ -f "$1" ] || { echo "MISSING: $1 ($2)" >&2; missing=1; }; }
chk "$exe" "build Corgi3DS: tools/corgibench/build_corgi.sh"
chk "$data/boot9.bin" "GodMode9 M:/boot9.bin, see docs/archive/ARM9_CORGI_BENCH.md"
chk "$data/boot11.bin" "GodMode9 M:/boot11.bin"
chk "$nand" "GodMode9 SysNAND backup (NAND.bin with essential.exefs)"
chk "$sd" "tools/corgibench/make_sd.py"
if [ "$missing" = 1 ]; then
    echo "Stopping: see the owner checklist in docs/archive/ARM9_CORGI_BENCH.md (section 4)." >&2
    exit 2
fi
[ -n "$out" ] || out="$repo/build/corgibench/out/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$out" "$data/work"

# Work copies: the emulator opens NAND and SD read/write.
echo "copying NAND to the work folder (reflink if the file system supports it) ..."
cp --reflink=auto "$nand" "$data/work/nand.run.$$"
cp "$sd" "$out/sd_after.img"

# Settings are written to XDG_CONFIG_HOME (paths only); keep them out of the home folder.
export XDG_CONFIG_HOME="$out/cfg"
export QT_QPA_PLATFORM=offscreen
export CORGI_HEADLESS=1 CORGI_PAD=$pad CORGI_PAD_RELEASE=$release CORGI_MAX_SECONDS=$secs CORGI_MAX_FRAMES=$frames
export CORGI_LOG_EVERY="${CORGI_LOG_EVERY:-300}"
export CORGI_SHOT_DIR="${CORGI_SHOT_DIR:-$out}"   # PPM of both screens at every log tick and at the end (stay in build/, may show console info)
export CORGI_MCU_FREE="${CORGI_MCU_FREE:-$repo/build/corgibench/mcu_free.bin}"   # MCU free RAM (Luma config lives there); first run primes it (Luma shows its config menu once)

echo "running: ${secs}s (or ${frames} frames), button=$button, out=$out"
set +e
timeout $((secs + 120)) "$exe" --boot9 "$data/boot9.bin" --boot11 "$data/boot11.bin" \
    --nand "$data/work/nand.run.$$" --sd "$out/sd_after.img" --autoload-nocart > "$out/emu.log" 2>&1
rc=$?
set -e
rm -f "$data/work/nand.run.$$"
rm -rf "$out/cfg"

{
    echo "exit code: $rc (0 = ran to the limit, 3 = emulation error, 4 = open error, 124 = killed by timeout, no flush)"
    echo "emulator lines: $(wc -l < "$out/emu.log")"
    grep -m3 "Running as" "$out/emu.log" || true
    echo "--- [CORGI] lines (last 12) ---"
    grep "^\[CORGI\]" "$out/emu.log" | tail -12 || true
    echo "--- ARM9 IRQ ids seen at the end ---"
    grep "^\[CORGI\] ARM9 IRQ" "$out/emu.log" | tail -32 || true
    echo "--- frames ---"
    grep -c "^FRAME" "$out/emu.log" || true
} > "$out/summary.txt"

# Files written by the payload / loader / Luma.
py="python3 -I $here/fat32.py"
for f in /luma/watchdog_probe.log /luma/ctrdk/loader.log; do
    if $py get "$out/sd_after.img" "$f" "$out/$(basename "$f")" 2>/dev/null; then
        echo "copied back: $f"
    else
        echo "not present in the SD image: $f"
    fi
done
for f in $($py ls "$out/sd_after.img" /luma/dumps 2>/dev/null | cut -f1); do
    $py get "$out/sd_after.img" "/luma/dumps/$f" "$out/dump_$f" 2>/dev/null && echo "copied back: /luma/dumps/$f"
done

cat "$out/summary.txt"
echo "log: $out/emu.log"
exit $rc
