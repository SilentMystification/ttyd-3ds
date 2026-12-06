#!/usr/bin/env python3
"""Minimal FAT32 reader/writer for the corgibench SD image (MIT, part of this repo).

Why: this host has no mtools and no root (no loop mount). mkfs.fat formats the image
(`--mbr=y` writes the MBR and one partition); this module then writes and reads files in
the partition. It handles only what the bench needs: 512-byte sectors, FAT32, long file
names (always written, with a generated 8.3 alias), nested directories, no deletion.

CLI (reading back files after an emulator run):
    fat32.py ls  IMAGE [DIR]
    fat32.py get IMAGE PATH [OUT]      # PATH like /luma/watchdog_probe.log
"""
import struct
import sys

ATTR_DIR = 0x10
ATTR_LFN = 0x0F
EOC = 0x0FFFFFF8
FIXED_DATE = ((2026 - 1980) << 9) | (12 << 5) | 6   # 2026-12-06
FIXED_TIME = 12 << 11


def _lfn_checksum(short11: bytes) -> int:
    s = 0
    for b in short11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def _is_short_ok(name: str) -> bool:
    return False  # always use an LFN entry set: simple and always valid


class Fat32:
    def __init__(self, path, writable=False, offset=None):
        self.f = open(path, "r+b" if writable else "rb")
        self.writable = writable
        if offset is None:
            self.f.seek(0)
            mbr = self.f.read(512)
            if mbr[510:512] != b"\x55\xaa":
                raise ValueError("no MBR signature")
            ent = mbr[446:462]
            offset = struct.unpack_from("<I", ent, 8)[0] * 512
        self.base = offset
        self.f.seek(self.base)
        bs = self.f.read(512)
        if bs[510:512] != b"\x55\xaa":
            raise ValueError("no FAT boot sector at partition start")
        (self.bps, self.spc, self.rsv, self.nfats) = struct.unpack_from("<HBHB", bs, 11)
        self.fatsz = struct.unpack_from("<I", bs, 36)[0]
        self.root = struct.unpack_from("<I", bs, 44)[0]
        self.fsinfo = struct.unpack_from("<H", bs, 48)[0]
        self.total = struct.unpack_from("<I", bs, 32)[0]
        if self.bps != 512 or self.fatsz == 0:
            raise ValueError("not FAT32 with 512-byte sectors")
        self.fat_start = self.rsv
        self.data_start = self.rsv + self.nfats * self.fatsz
        self.nclusters = (self.total - self.data_start) // self.spc
        self.csize = self.spc * 512
        self.f.seek(self.base + self.fat_start * 512)
        self.fat = list(struct.unpack("<%dI" % (self.fatsz * 128), self.f.read(self.fatsz * 512)))
        self.next_free = 3
        self.dirty = False

    # --- low level ---------------------------------------------------------------
    def _coff(self, cl):
        return self.base + (self.data_start + (cl - 2) * self.spc) * 512

    def _chain(self, cl):
        out = []
        while 2 <= cl < 0x0FFFFFF8:
            out.append(cl)
            cl = self.fat[cl] & 0x0FFFFFFF
            if len(out) > self.nclusters:
                raise ValueError("FAT loop")
        return out

    def _read_chain(self, cl):
        data = bytearray()
        for c in self._chain(cl):
            self.f.seek(self._coff(c))
            data += self.f.read(self.csize)
        return data

    def _alloc(self):
        n = self.nclusters + 2
        c = self.next_free
        for _ in range(n):
            if c >= n:
                c = 3
            if self.fat[c] == 0:
                self.fat[c] = 0x0FFFFFFF
                self.next_free = c + 1
                self.dirty = True
                self.f.seek(self._coff(c))
                self.f.write(b"\x00" * self.csize)
                return c
            c += 1
        raise OSError("SD image full")

    def _write_chain(self, data, first=None):
        """Write data into a new chain; return first cluster (0 for empty)."""
        if not data:
            return 0
        prev = None
        first = None
        for i in range(0, len(data), self.csize):
            c = self._alloc()
            if prev is None:
                first = c
            else:
                self.fat[prev] = c
            prev = c
            chunk = data[i:i + self.csize]
            self.f.seek(self._coff(c))
            self.f.write(chunk)
        return first

    def flush(self):
        if not self.writable or not self.dirty:
            return
        raw = struct.pack("<%dI" % len(self.fat), *self.fat)
        for i in range(self.nfats):
            self.f.seek(self.base + (self.fat_start + i * self.fatsz) * 512)
            self.f.write(raw)
        if self.fsinfo:
            self.f.seek(self.base + self.fsinfo * 512 + 488)
            self.f.write(struct.pack("<II", 0xFFFFFFFF, 0xFFFFFFFF))  # "unknown"
        self.f.flush()
        self.dirty = False

    def close(self):
        self.flush()
        self.f.close()

    # --- directories -------------------------------------------------------------
    def _parse_dir(self, cl):
        """Return list of (name, attr, first_cluster, size, entry_offset_in_dir_data)."""
        data = self._read_chain(cl)
        out = []
        lfn = []
        for off in range(0, len(data), 32):
            e = data[off:off + 32]
            if e[0] == 0x00:
                break
            if e[0] == 0xE5:
                lfn = []
                continue
            attr = e[11]
            if attr == ATTR_LFN:
                part = (e[1:11] + e[14:26] + e[28:32])
                chars = ""
                for i in range(0, 26, 2):
                    u = part[i] | (part[i + 1] << 8)
                    if u in (0, 0xFFFF):
                        break
                    chars += chr(u)
                lfn.insert(0, chars)
                continue
            if attr & 0x08:  # volume label
                lfn = []
                continue
            name = "".join(lfn) if lfn else (
                e[0:8].decode("cp437").rstrip() + ("." + e[8:11].decode("cp437").rstrip() if e[8:11].strip() else ""))
            lfn = []
            fc = (struct.unpack_from("<H", e, 20)[0] << 16) | struct.unpack_from("<H", e, 26)[0]
            size = struct.unpack_from("<I", e, 28)[0]
            out.append((name, attr, fc, size, off))
        return out

    def _find(self, dircl, name):
        for ent in self._parse_dir(dircl):
            if ent[0].lower() == name.lower():
                return ent
        return None

    def _short_alias(self, dircl, name):
        taken = set()
        for ent in self._parse_dir(dircl):
            pass
        base, _, ext = name.upper().rpartition(".") if "." in name else (name.upper(), "", "")
        clean = lambda s: "".join(ch for ch in s if ch.isalnum() or ch in "_-$")
        base, ext = clean(base), clean(ext)[:3]
        # collect existing short names
        data = self._read_chain(dircl)
        for off in range(0, len(data), 32):
            if data[off] == 0:
                break
            if data[off] != 0xE5 and data[off + 11] != ATTR_LFN:
                taken.add(bytes(data[off:off + 11]))
        n = 1
        while True:
            tail = "~%d" % n
            short = (base[:8 - len(tail)] + tail).ljust(8) + ext.ljust(3)
            sb = short.encode("cp437")
            if sb not in taken:
                return sb
            n += 1

    def _add_entry(self, dircl, name, attr, first, size):
        sb = self._short_alias(dircl, name)
        cks = _lfn_checksum(sb)
        units = [ord(c) for c in name]
        nlfn = (len(units) + 12) // 13
        entries = []
        padded = units + ([0] if len(units) % 13 else []) + [0xFFFF] * (nlfn * 13 - len(units) - (1 if len(units) % 13 else 0))
        for i in range(nlfn, 0, -1):
            chunk = padded[(i - 1) * 13:i * 13]
            seq = i | (0x40 if i == nlfn else 0)
            e = bytearray(32)
            e[0] = seq
            e[11] = ATTR_LFN
            e[13] = cks
            for j, idx in enumerate(range(1, 11, 2)):
                struct.pack_into("<H", e, idx, chunk[j])
            for j, idx in enumerate(range(14, 26, 2)):
                struct.pack_into("<H", e, idx, chunk[5 + j])
            for j, idx in enumerate(range(28, 32, 2)):
                struct.pack_into("<H", e, idx, chunk[11 + j])
            entries.append(bytes(e))
        s = bytearray(32)
        s[0:11] = sb
        s[11] = attr
        struct.pack_into("<HHHHHHHI", s, 14, FIXED_TIME, FIXED_DATE, FIXED_DATE, first >> 16, FIXED_TIME, FIXED_DATE, first & 0xFFFF, size)
        entries.append(bytes(s))
        raw = b"".join(entries)
        # find room (contiguous free run of len(entries)) in the directory chain
        chain = self._chain(dircl)
        data = self._read_chain(dircl)
        need = len(entries) * 32
        pos = None
        for off in range(0, len(data) - need + 1, 32):
            if all(data[o] in (0x00, 0xE5) for o in range(off, off + need, 32)):
                pos = off
                break
        if pos is None:
            c = self._alloc()
            self.fat[chain[-1]] = c
            data += bytearray(self.csize)
            pos = len(data) - self.csize
            chain.append(c)
        data[pos:pos + need] = raw
        # write back only the touched clusters
        for i in range(pos // self.csize, (pos + need - 1) // self.csize + 1):
            self.f.seek(self._coff(chain[i]))
            self.f.write(bytes(data[i * self.csize:(i + 1) * self.csize]))

    # --- public API --------------------------------------------------------------
    def _walk(self, path, create=False):
        cl = self.root
        for part in [p for p in path.split("/") if p]:
            ent = self._find(cl, part)
            if ent is None:
                if not create:
                    return None
                nc = self._alloc()
                dot = bytearray(64)
                dot[0:11] = b".          "
                dot[32:43] = b"..         "
                for k, tgt in ((0, nc), (32, 0 if cl == self.root else cl)):
                    dot[k + 11] = ATTR_DIR
                    struct.pack_into("<HHHHHHHI", dot, k + 14, FIXED_TIME, FIXED_DATE, FIXED_DATE, tgt >> 16, FIXED_TIME, FIXED_DATE, tgt & 0xFFFF, 0)
                self.f.seek(self._coff(nc))
                self.f.write(bytes(dot))
                self._add_entry(cl, part, ATTR_DIR, nc, 0)
                cl = nc
            else:
                if not ent[1] & ATTR_DIR:
                    raise NotADirectoryError(part)
                cl = ent[2]
        return cl

    def mkdir_p(self, path):
        self._walk(path, create=True)

    def write_file(self, path, data):
        d, _, name = path.rstrip("/").rpartition("/")
        cl = self._walk(d, create=True)
        if self._find(cl, name):
            raise FileExistsError(path)
        first = self._write_chain(data)
        self._add_entry(cl, name, 0x20, first, len(data))

    def read_file(self, path):
        d, _, name = path.rstrip("/").rpartition("/")
        cl = self._walk(d)
        if cl is None:
            return None
        ent = self._find(cl, name)
        if ent is None or ent[1] & ATTR_DIR:
            return None
        if ent[3] == 0:
            return b""
        return bytes(self._read_chain(ent[2])[:ent[3]])

    def listdir(self, path):
        cl = self._walk(path)
        if cl is None:
            return None
        return [(n, bool(a & ATTR_DIR), s) for n, a, c, s, o in self._parse_dir(cl) if n not in (".", "..")]


def main(argv):
    if len(argv) < 3 or argv[1] not in ("ls", "get"):
        print(__doc__)
        return 2
    fs = Fat32(argv[2])
    if argv[1] == "ls":
        r = fs.listdir(argv[3] if len(argv) > 3 else "/")
        if r is None:
            print("no such directory")
            return 1
        for n, isd, s in r:
            print("%s%s\t%d" % (n, "/" if isd else "", s))
        return 0
    data = fs.read_file(argv[3])
    if data is None:
        print("not found: " + argv[3], file=sys.stderr)
        return 1
    if len(argv) > 4:
        open(argv[4], "wb").write(data)
    else:
        sys.stdout.buffer.write(data)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
