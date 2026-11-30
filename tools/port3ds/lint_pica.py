#!/usr/bin/env python3
"""Source lint for PICA200 hardware pitfalls that a command list dump cannot show (the dump has no GX queue).

    lint_pica.py [ROOT ...]        lint the .c / .h / .cpp files under each ROOT (default: port3ds and libs)
    lint_pica.py --self-test

Rule (docs/PORT_3DS_60FPS_PATH.md item 1.5): no depth-only memory fill. A fill that clears the depth buffer without
the colour buffer hangs the GPU. The lint finds
  - C3D_RenderTargetClear / C3D_FrameBufClear whose clear mask has C3D_CLEAR_DEPTH but not C3D_CLEAR_COLOR or
    C3D_CLEAR_ALL;
  - GX_MemoryFill / C3D_SyncMemoryFill with one buffer only whose name looks like a depth buffer (dep, zbuf, db);
  - the same two calls with one buffer only, any name: printed as "note" (the lint cannot tell which buffer it is;
    check by hand); notes do not fail the run.
Exit status 1 when a hit (not a note) is found. The GX call wrappers in plat/gpudump.c pass their arguments through
and are skipped.
"""
import os
import re
import sys

CLEAR_CALLS = ("C3D_RenderTargetClear", "C3D_FrameBufClear")
FILL_CALLS = ("GX_MemoryFill", "C3D_SyncMemoryFill")
SKIP_FILES = ("gpudump.c",)
DEPTH_NAME = re.compile(r"dep|zbuf|(^|[^a-z])db($|[^a-z])|zb\b", re.I)


def strip_comments(text):
    """Blank out comments and string literals, keeping the length and the newlines (so line numbers stay)."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == "\\" else 1
            j = min(j + 1, n)
            out.append(c + " " * (j - i - 2) + c if j - i >= 2 else c)
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def split_args(s):
    args, depth, cur = [], 0, []
    for c in s:
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        if c == "," and depth == 0:
            args.append("".join(cur).strip())
            cur = []
        else:
            cur.append(c)
    args.append("".join(cur).strip())
    return args


def calls(text, names):
    """[(line, name, [args])] of the calls to `names` (a definition or a prototype has a type before the name and is
    skipped: the call must not follow a type word on its line)."""
    clean = strip_comments(text)
    out = []
    for m in re.finditer(r"\b(%s)\s*\(" % "|".join(names), clean):
        start = m.end()
        depth, j = 1, start
        while j < len(clean) and depth:
            depth += {"(": 1, ")": -1}.get(clean[j], 0)
            j += 1
        line_start = clean.rfind("\n", 0, m.start()) + 1
        before = clean[line_start:m.start()].strip()
        if re.search(r"\b(Result|void|int|static|extern|u32|bool)\s*\**$", before):
            continue
        out.append((clean.count("\n", 0, m.start()) + 1, m.group(1), split_args(clean[start:j - 1])))
    return out


def is_null(a):
    return re.fullmatch(r"\(?\s*(\([a-zA-Z0-9_ \*]+\)\s*)?(NULL|0|0x0+|0u|nullptr)\s*\)?", a.strip()) is not None


def lint_text(text):
    """[(line, "hit" or "note", message)]"""
    out = []
    for line, name, a in calls(text, CLEAR_CALLS):
        mask = a[1] if len(a) > 1 else ""
        if "C3D_CLEAR_DEPTH" in mask and not re.search(r"C3D_CLEAR_(COLOR|ALL)", mask):
            out.append((line, "hit", "%s clears the depth buffer only (mask %s): a depth-only fill hangs the GPU" % (name, mask)))
    for line, name, a in calls(text, FILL_CALLS):
        if len(a) < 8:
            continue
        b0, b1 = a[0], a[4]
        one = is_null(b0) != is_null(b1)
        if not one:
            continue
        buf = b1 if is_null(b0) else b0
        if DEPTH_NAME.search(buf):
            out.append((line, "hit", "%s fills only %s (a depth buffer): a depth-only fill hangs the GPU" % (name, buf)))
        else:
            out.append((line, "note", "%s fills one buffer only (%s): check it is not a depth buffer" % (name, buf)))
    return out


def lint_tree(roots):
    res = []
    for root in roots:
        for dp, dn, fn in os.walk(root):
            dn[:] = [d for d in dn if d not in (".git", "build", "node_modules")]
            for f in sorted(fn):
                if f.endswith((".c", ".h", ".cpp")) and f not in SKIP_FILES:
                    p = os.path.join(dp, f)
                    try:
                        text = open(p, errors="replace").read()
                    except OSError:
                        continue
                    for line, kind, msg in lint_text(text):
                        res.append((p, line, kind, msg))
    return res


def self_test():
    n_fail = 0

    def expect(name, src, kinds):
        nonlocal n_fail
        got = sorted(k for _, k, _ in lint_text(src))
        ok = got == sorted(kinds)
        print("  %-34s %s%s" % (name, "ok" if ok else "FAIL", "" if ok else "  got %r" % got))
        n_fail += not ok

    expect("clear colour (good)", "C3D_RenderTargetClear(t, C3D_CLEAR_COLOR, 0, 0);", [])
    expect("clear all (good)", "C3D_RenderTargetClear(t, C3D_CLEAR_ALL, 0, 0);", [])
    expect("clear depth only", "C3D_RenderTargetClear(t, C3D_CLEAR_DEPTH, 0, 0);", ["hit"])
    expect("framebuf clear depth only", "C3D_FrameBufClear(&fb, C3D_CLEAR_DEPTH, 0, 0);", ["hit"])
    expect("clear colour|depth (good)", "C3D_RenderTargetClear(t, (C3D_ClearBits)(C3D_CLEAR_COLOR | C3D_CLEAR_DEPTH), 0, 0);", [])
    expect("fill colour + depth (good)", "GX_MemoryFill(c, 0, ce, 0x201, d, 0, de, 0x201);", [])
    expect("fill depth buffer only", "GX_MemoryFill(depth_buf, 0, de, 0x201, NULL, 0, NULL, 0);", ["hit"])
    expect("sync fill, second buffer is depth", "C3D_SyncMemoryFill(NULL, 0, NULL, 0, (u32*)db, 0, (u32*)(db + n), 0x201);", ["hit"])
    expect("fill one buffer, unknown name", "GX_MemoryFill(buf, 0, e, 0x201, 0, 0, 0, 0);", ["note"])
    expect("call in a comment (ignored)", "/* C3D_RenderTargetClear(t, C3D_CLEAR_DEPTH, 0, 0); */", [])
    expect("prototype (ignored)", "Result GX_MemoryFill(u32* buf0a, u32 buf0v, u32* buf0e, u16 control0, u32* buf1a, u32 buf1v, u32* buf1e, u16 control1);", [])
    print("lint_pica self-test: %s" % ("FAILED (%d)" % n_fail if n_fail else "ok"))
    return 1 if n_fail else 0


def main():
    args = sys.argv[1:]
    if args == ["--self-test"]:
        return self_test()
    roots = args or [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", d) for d in ("port3ds", "libs")]
    hits = 0
    for p, line, kind, msg in lint_tree(roots):
        print("%s:%d: %s: %s" % (os.path.relpath(p), line, kind, msg))
        hits += kind == "hit"
    print("lint_pica: %d hit(s)" % hits)
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main())
