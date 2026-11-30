#!/usr/bin/env python3
"""Find the disc image for a game version by its header, whatever the file is called.

    discfind.py [--version G8ME01] [--dir DIR ...] [--prefer NAME] [--any-format] [--list]

Same rules as the game (port3ds/plat/discfmt.c, plat/disc.c): the game ID at offset 0 and the revision byte at 7
decide, the file name and extension do not. Plain .iso/.gcm (also .nkit.iso), CISO and GCZ are read; RVZ and WIA
are named as unsupported. Several matches: the name given with --prefer (or the first line of DIR/disc.txt), else
the newest file. Every candidate and the reason it was refused go to stderr with --list.

By default only plain images are returned, because the tools parse the file system themselves. --any-format also
returns CISO/GCZ (for tools that pass the file to an emulator).

As a module: identify(path), find(version, dirs, ...), default_iso(version), ensure_in_dir(dest, version, ...).
No game data is read beyond the first 0x440 bytes of each file (a GCZ: its first block)."""

import argparse
import os
import struct
import subprocess
import sys
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
HEAD = 0x440
GC_MAGIC = 0xC2339F3D
WII_MAGIC = 0x5D1C9EA3
VERSIONS = {"G8ME01": "US", "G8MJ01": "JP", "G8MP01": "PAL"}


class Disc:
    def __init__(self, path):
        self.path = Path(path)
        self.fmt = "unknown"  # iso, ciso, gcz, rvz, wia
        self.game_id = None
        self.revision = None
        self.nkit = False
        self.error = None  # why it is not a usable disc

    @property
    def plain(self):
        return self.fmt == "iso"

    def __repr__(self):
        if self.error:
            return f"{self.path.name}: refused, {self.error}"
        return f"{self.path.name}: {self.fmt} {self.game_id} rev {self.revision}" + (" (NKit)" if self.nkit else "")


def _read_head(f, size):
    """The first 0x440 bytes of the disc, or (None, reason)."""
    first = f.read(32)
    if len(first) < 32:
        return None, "file is shorter than a disc header", "unknown"
    if first[:4] == b"CISO":
        bs = struct.unpack_from("<I", first, 4)[0]
        if bs < 0x800 or bs > 64 << 20 or bs & 0x7FF:
            return None, "CISO block size is not valid", "ciso"
        f.seek(8)
        cmap = f.read(0x7FF8)
        if len(cmap) < 0x7FF8 or not any(cmap):
            return None, "CISO block map is cut off or empty", "ciso"
        present = sum(1 for b in cmap if b)
        if 0x8000 + (present - 1) * bs >= size:
            return None, "CISO image is cut short", "ciso"
        if not cmap[0]:
            return None, "first block is a hole", "ciso"
        f.seek(0x8000)
        return f.read(HEAD), None, "ciso"
    if struct.unpack_from("<I", first, 0)[0] == 0xB10BC001:
        comp, data, bs, nb = struct.unpack_from("<QQII", first, 8)
        if bs < 0x800 or bs > 1 << 20 or nb == 0 or nb > 1 << 20:
            return None, "GCZ header is not valid", "gcz"
        if data == 0 or data > nb * bs or data + bs <= nb * bs:
            return None, "GCZ block count does not match its size", "gcz"
        data_off = 32 + nb * 12
        if data_off > size or comp > size - data_off:
            return None, "GCZ image is cut short", "gcz"
        f.seek(32)
        p0, p1 = struct.unpack("<QQ", f.read(16)) if nb > 1 else (struct.unpack("<Q", f.read(8))[0], comp)
        start, end = p0 & ~(1 << 63), p1 & ~(1 << 63)
        if start > end or end > comp or end - start > bs + 64 or end == start:
            return None, "GCZ block table is damaged", "gcz"
        f.seek(data_off + start)
        blk = f.read(end - start)
        if p0 >> 63:
            return blk[:HEAD], None, "gcz"
        try:
            return zlib.decompressobj().decompress(blk, bs)[:HEAD], None, "gcz"
        except zlib.error:
            return None, "first block is damaged", "gcz"
    if first[:4] in (b"RVZ\x01", b"WIA\x01"):
        return None, "unsupported format", first[:3].decode().lower()
    f.seek(0)
    return f.read(HEAD), None, "iso"


def identify(path):
    """Disc for one file; .error is set when it is not a usable GameCube disc."""
    d = Disc(path)
    try:
        size = os.stat(path).st_size
        if size < HEAD:
            d.error = "file is shorter than a disc header"
            return d
        with open(path, "rb") as f:
            head, err, d.fmt = _read_head(f, size)
    except OSError as e:
        d.error = f"cannot read ({e.strerror})"
        return d
    if err:
        d.error = f"{err} ({d.fmt.upper()})" if d.fmt not in ("unknown", "iso") else err
        return d
    if head is None or len(head) < HEAD:
        d.error = "cannot read the header"
        return d
    d.game_id = "".join(chr(c) if 0x20 <= c < 0x7F else "?" for c in head[:6])
    d.revision = head[7]
    d.nkit = head[0x200:0x204] == b"NKIT"
    if struct.unpack_from(">I", head, 0x18)[0] == WII_MAGIC:
        d.error = "Wii disc, not GameCube"
    elif struct.unpack_from(">I", head, 0x1C)[0] != GC_MAGIC:
        d.error = "not a GameCube disc (no disc magic)"
    return d


def _dirs_default():
    """iso/ of this checkout and of the main checkout (a worktree keeps no discs of its own)."""
    out = [REPO / "iso"]
    r = subprocess.run(["git", "rev-parse", "--git-common-dir"], cwd=REPO, capture_output=True, text=True)
    if r.returncode == 0:
        main = (REPO / r.stdout.strip()).resolve().parent / "iso"
        if main not in out:
            out.append(main)
    return out


def candidates(dirs):
    seen, out = set(), []
    for d in dirs:
        d = Path(d)
        if not d.is_dir():
            continue
        for p in sorted(d.iterdir()):
            if p.name.startswith(".") or not p.is_file():
                continue
            real = p.resolve()
            if real in seen:
                continue
            seen.add(real)
            try:
                if p.stat().st_size < HEAD:
                    continue
            except OSError:
                continue
            out.append(p)
    return out


def find(version="G8ME01", dirs=None, prefer=None, plain_only=True, revision=0, log=None):
    """The best matching disc file (Path) or None. log(line) gets every candidate and its fate."""
    dirs = [Path(d) for d in (dirs or _dirs_default())]
    if prefer is None:
        for d in dirs:
            t = d / "disc.txt"
            if t.is_file():
                lines = t.read_text(errors="replace").splitlines()
                prefer = lines[0].strip() if lines else None
                break
    ok = []
    for p in candidates(dirs):
        d = identify(p)
        why = d.error
        if why is None and d.game_id != version:
            why = f"game ID {d.game_id}, this build needs {version}"
        elif why is None and d.revision != revision:
            why = f"revision {d.revision}, this build needs revision {revision}"
        elif why is None and plain_only and not d.plain:
            why = f"{d.fmt.upper()} image; this tool needs a plain .iso (use --any-format or convert)"
        if why is None:
            ok.append((p, d))
        elif log:
            log(f"discfind: {p.name}: refused, {why}")
    if not ok:
        return None
    pick = None
    if prefer:
        pick = next((x for x in ok if x[0].name.lower() == prefer.lower()), None)
    how = "named in disc.txt"
    if pick is None:
        ok.sort(key=lambda x: (-x[0].stat().st_mtime, x[0].name))
        pick = ok[0]
        how = "only match" if len(ok) == 1 else "newest"
    if log:
        for p, d in ok:
            log(f"discfind: {p.name}: {'chosen (' + how + ')' if p is pick[0] else 'matches, not chosen'}")
    return pick[0]


def default_iso(version="G8ME01", plain_only=True):
    """What a tool's --iso default should be: the disc found for the version, else iso/game.iso (so a missing
    disc gives the tools' usual 'no such file' message)."""
    env = os.environ.get("TTYD_DISC")
    if env:
        return Path(env)
    p = find(version, plain_only=plain_only)
    return p if p is not None else REPO / "iso" / "game.iso"


def disc_in(dest, version="G8ME01"):
    """The matching disc already in dest (an Azahar profile's sdmc/3ds/ttyd), any format, or None."""
    return find(version, [dest], plain_only=False)


def ensure_in_dir(dest, version="G8ME01", prefer=None):
    """Make dest hold a disc for the version: keeps one that is there, else hard-links the best one found under
    its own file name. Returns the path in dest, or None when no disc exists anywhere."""
    dest = Path(dest)
    dest.mkdir(parents=True, exist_ok=True)
    have = disc_in(dest, version)
    if have is not None:
        return have
    src = find(version, prefer=prefer, plain_only=False)
    if src is None:
        return None
    link = dest / src.name
    src = src.resolve()
    try:
        os.link(src, link)
    except OSError:
        os.symlink(src, link)
    return link


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--version", default="G8ME01", choices=sorted(VERSIONS))
    ap.add_argument("--dir", action="append", help="folder to look in (repeatable; default iso/ here and in the main checkout)")
    ap.add_argument("--prefer", help="file name to prefer when several match")
    ap.add_argument("--any-format", action="store_true", help="also return CISO/GCZ images")
    ap.add_argument("--list", action="store_true", help="print every candidate and why it was refused")
    a = ap.parse_args()
    p = find(a.version, a.dir, a.prefer, not a.any_format, log=(lambda s: print(s, file=sys.stderr)) if a.list else None)
    if p is None:
        print(f"discfind: no {a.version} disc image found", file=sys.stderr)
        return 1
    print(p)
    return 0


if __name__ == "__main__":
    sys.exit(main())
