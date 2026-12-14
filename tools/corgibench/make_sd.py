#!/usr/bin/env python3
"""Build the FAT32 SD image for the Corgi3DS bench (see docs/archive/ARM9_CORGI_BENCH.md).

Layout written (nothing else, no installed titles, no Nintendo 3DS directory: HOME only):
    /boot.firm                          the Luma firmware (owner's Luma or our fork build)
    /luma/config.ini                    owner's file (--luma-config) or a minimal generated one
    /luma/payloads/<name>               the ARM9 payload, default x_ctrdk.firm (button X)
    /luma/watchdog_probe                flag text (dry / arm / "arm wd30"), "" = no flag file
    /luma/ctrdk/modules/*.ctrdkmod      module files for the ctrdk loader (--ctrdk-file, repeatable)
    /luma/ctrdk/<name>                  module flag files (--ctrdk-flag NAME=TEXT)

The image has an MBR with one FAT32 partition (what B9S and Luma expect on a real SD card).
Needs mkfs.fat (dosfstools) only; no root, no mtools. Files are written by tools/corgibench/fat32.py.
The image holds no game data and none of the owner's console files.
"""
import argparse
import os
import subprocess
import sys

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, here)
from fat32 import Fat32  # noqa: E402

repo = os.path.abspath(os.path.join(here, "..", ".."))

# CONFIG_VERSIONMAJOR/MINOR of Luma3DS v13.5 (arm9/source/config.h). A config.ini with other
# numbers is discarded by Luma and the config menu appears (it waits for START).
MINIMAL_CONFIG = """[meta]
config_version_major = 3
config_version_minor = 16

[boot]
autoboot_emunand = 0
enable_external_firm_and_modules = 0
enable_game_patching = 0
app_syscore_threads_on_core_2 = 0
show_system_settings_string = 0
show_gba_boot_screen = 0
default_emunand_number = 1
brightness_level = 2
splash_position = off
splash_duration_ms = 0
pin_lock_num_digits = 0
app_launch_new_3ds_cpu = off
autoboot_mode = off

[rosalina]
hbldr_3dsx_titleid = 000401300000000d
rosalina_menu_combo = L+Start+Select
plugin_loader_enabled = 0
ntp_tz_offset_min = 0

[autoboot]
autoboot_dsi_titleid = 0004800542383841
autoboot_3ds_app_mem_type = 0
autoboot_3ds_use_ns = 0

[misc]
use_dev_unitinfo = 0
enable_dsi_external_filter = 0
disable_arm11_exception_handlers = 0
enable_safe_firm_rosalina = 0
"""


def first_existing(*paths):
    for p in paths:
        if p and os.path.isfile(p):
            return p
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    luma_build = os.environ.get("LUMA_BUILD", os.path.join(repo, "build", "luma-watchdog"))
    ap.add_argument("--out", default=os.path.join(repo, "build", "corgibench", "sd.img"))
    ap.add_argument("--size-mb", type=int, default=256, help="image size, 64..1024 (default 256)")
    ap.add_argument("--boot-firm", help="Luma boot.firm (default: $LUMA_BUILD/boot.firm, build/luma-watchdog/boot.firm)")
    ap.add_argument("--payload", help="ARM9 payload .firm (default: $LUMA_BUILD/x_ctrdk.firm)")
    ap.add_argument("--payload-name", default="x_ctrdk.firm", help="name under luma/payloads/ (default x_ctrdk.firm)")
    ap.add_argument("--only-boot-firm", action="store_true", help="image with /boot.firm only (diagnosis)")
    ap.add_argument("--no-payload", action="store_true", help="do not install a payload (baseline boot)")
    ap.add_argument("--luma-config", help="luma/config.ini to use (e.g. a copy from the console SD card)")
    ap.add_argument("--probe-flag", default="dry",
                    help='text of luma/watchdog_probe: "dry" (default), "arm", "arm wd30"; "none" = no flag file')
    ap.add_argument("--ctrdk-file", action="append", default=[], metavar="FILE",
                    help="copy FILE to luma/ctrdk/modules/ (*.ctrdkmod) or luma/ctrdk/ (anything else); repeatable")
    ap.add_argument("--ctrdk-flag", action="append", default=[], metavar="NAME=TEXT",
                    help="write luma/ctrdk/NAME with TEXT (module flag file, e.g. debug.flag=dry); repeatable")
    a = ap.parse_args()

    boot = a.boot_firm or first_existing(os.path.join(luma_build, "boot.firm"))
    if not boot:
        sys.exit("no boot.firm: pass --boot-firm or build third_party/luma-watchdog/build.sh first")
    payload = None
    if not a.no_payload:
        payload = a.payload or first_existing(os.path.join(luma_build, "x_ctrdk.firm"))
        if not payload:
            sys.exit("no payload: pass --payload, or --no-payload for a baseline image")
    if not 64 <= a.size_mb <= 1024:
        sys.exit("--size-mb must be 64..1024")

    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    if os.path.exists(a.out):
        os.remove(a.out)
    # Partition 1 starts at LBA 2048 (1 MiB), like a card formatted by GodMode9 or a PC.
    part_lba = 2048
    part_sectors = a.size_mb * 2048 - part_lba
    partf = a.out + ".part"
    with open(partf, "wb") as f:
        f.truncate(part_sectors * 512)
    mk = "/usr/sbin/mkfs.fat" if os.path.exists("/usr/sbin/mkfs.fat") else "mkfs.fat"
    subprocess.run([mk, "-F", "32", "-n", "CORGISD", "-s", "4", "-h", str(part_lba), partf],
                   check=True, stdout=subprocess.DEVNULL)
    mbr = bytearray(512)
    mbr[446:462] = bytes([0x00, 0x20, 0x21, 0x00, 0x0C, 0xFE, 0xFF, 0xFF]) + \
        part_lba.to_bytes(4, "little") + part_sectors.to_bytes(4, "little")
    mbr[510:512] = b"\x55\xaa"
    with open(a.out, "wb") as out, open(partf, "rb") as pf:
        out.write(mbr)
        out.write(b"\x00" * (part_lba * 512 - 512))
        while True:
            blk = pf.read(1 << 20)
            if not blk:
                break
            out.write(blk)
    os.remove(partf)

    fs = Fat32(a.out, writable=True)
    rd = lambda p: open(p, "rb").read()
    if a.only_boot_firm:
        fs.write_file("/boot.firm", rd(boot))
        fs.close()
        print("SD image (boot.firm only):", a.out)
        return
    fs.mkdir_p("/luma/payloads")
    fs.mkdir_p("/luma/ctrdk/modules")
    cfg = rd(a.luma_config) if a.luma_config else MINIMAL_CONFIG.encode()
    fs.write_file("/luma/config.ini", cfg)
    if payload:
        fs.write_file("/luma/payloads/" + a.payload_name, rd(payload))
    if a.probe_flag != "none":
        fs.write_file("/luma/watchdog_probe", (a.probe_flag + "\n").encode())
    for p in a.ctrdk_file:
        sub = "/luma/ctrdk/modules/" if p.endswith(".ctrdkmod") else "/luma/ctrdk/"
        fs.write_file(sub + os.path.basename(p), rd(p))
    for nv in a.ctrdk_flag:
        name, _, text = nv.partition("=")
        fs.write_file("/luma/ctrdk/" + name, (text + "\n").encode())
    fs.write_file("/boot.firm", rd(boot))
    fs.close()

    print("SD image: %s (%d MB)" % (a.out, a.size_mb))
    print("  boot.firm        %s" % boot)
    print("  payload          %s" % (("luma/payloads/%s <- %s" % (a.payload_name, payload)) if payload else "none"))
    print("  luma/config.ini  %s" % (a.luma_config or "generated minimal (Luma v13.5 format 3.16)"))
    print("  watchdog_probe   %s" % ("none" if a.probe_flag == "none" else repr(a.probe_flag)))
    for p in a.ctrdk_file:
        print("  luma/ctrdk/ <- %s" % os.path.basename(p))
    for nv in a.ctrdk_flag:
        print("  luma/ctrdk/ flag %s" % nv)
    chk = Fat32(a.out)
    for d in ("/", "/luma", "/luma/payloads", "/luma/ctrdk", "/luma/ctrdk/modules"):
        print("  %s: %s" % (d, ", ".join("%s%s(%d)" % (n, "/" if isd else "", s) for n, isd, s in chk.listdir(d))))
    chk.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
