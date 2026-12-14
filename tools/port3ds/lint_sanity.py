#!/usr/bin/env python3
"""Source lint for crash and hang classes that Azahar does not show (docs/archive/PORT_3DS_SANITY.md).

    lint_sanity.py                     lint port3ds/plat, port3ds/game and the ctr-devkit modules the game links
    lint_sanity.py --all               print every hit, the accepted ones too
    lint_sanity.py --update-baseline   accept the hits of this run (review them first)
    lint_sanity.py --self-test

Rules (a hit is "rule file function detail"; line numbers are printed but are not part of the identity):
  wait        a wait with no time limit (LightEvent_Wait, threadJoin(.., U64_MAX), gspWaitFor*, C3D_Sync*,
              svcWaitSynchronization with U64_MAX or -1, plat_event_wait). A hang if the other side never answers.
              An idle worker that waits for work is correct: accept it in the baseline.
  gspexit     a function that calls gfxExit or gspExit and does not call plat_vblank_stop before it (the exit-to-HOME
              crash: the vblank thread read GSP shared memory after gspExit unmapped it).
  quitorder   plat_quit (plat/boot.c) must stop the console printing before the GPU goes down and the vblank thread
              before exit(), and must not call a GSP, gfx or console function after the GPU shutdown.
  vramwrite   memset / memcpy / memmove into a VRAM pointer (colorBuf, depthBuf, a vramAlloc result). The CIA maps
              VRAM read-only for the CPU: a data abort at 0x1F000000 on the console, nothing in Azahar.
  rawalloc    a call of __real_linear* / __real_vram* outside plat/heaplock.c and plat/port_linstat.c. libctru's
              linear and VRAM allocators have no lock; plat/heaplock.c gives them one through the linker's --wrap.
  wraplist    port3ds/CMakeLists.txt must wrap every allocator function that plat/heaplock.c locks.
  stack       a local array of 2048 bytes or more (not static). Check it against the stack of the thread that runs
              it. tools/port3ds/stack_frames.py gives the real frame sizes from the ELF.
  smallstack  threadCreate / plat_thread_create with a stack below 16 KiB.
  exitprim    a process-ending or system-transition primitive outside the exit controller (docs/archive/PORT_3DS_EXIT_ROOTCAUSE.md,
              "ALL EXITS GO THROUGH THE ONE CONTROLLER"): svcExitProcess, exit(), _exit(), abort(), aptExit,
              svcTerminateProcess, PMAPP_TerminateTitle, NS_RebootToTitle, APT_HardwareResetAsync, PTMSYSM_RebootAsync,
              PTMSYSM_ShutdownAsync, svcKernelSetState, aptSetChainloader*, APT_(Prepare)DoApplicationJump,
              GSPGPU_ResetGpuCore, gpureset_core, and gspExit, C3D_Fini, gfxExit. Allowed only in EXIT_ALLOW_FILES (the
              controller, and the two ctr-devkit libraries' exitprims.c, which hold the library fallbacks and the
              controller's last-state calls), in the functions named exitgpu_* of port3ds/plat/gpu.c (the controller's
              GPU steps), and in EXIT_ALLOW_FUNCS. A new exit path calls plat_exit_request; it does not end the process.

The baseline (tools/port3ds/lint_sanity_baseline.txt) holds the hits that were reviewed and accepted. Exit status 1
when a hit is not in the baseline.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
BASELINE = os.path.join(HERE, "lint_sanity_baseline.txt")
DEFAULT_DIRS = ("port3ds/plat", "port3ds/game", "libs/ctr-devkit/crash", "libs/ctr-devkit/devupdate",
                "libs/ctr-devkit/gpureset", "libs/ctr-devkit/perf", "libs/ctr-devkit/supervisor/client.c",
                "libs/ctr-devkit/supervisor/hb.c")
# exitprim: the files that may call a process-ending or system-transition primitive. The ctr-devkit supervisor module
# (libs/ctr-devkit/supervisor/ except client.c and hb.c) is a separate process and is not linted here.
EXIT_ALLOW_FILES = ("port3ds/plat/exitctl.c", "libs/ctr-devkit/crash/exitprims.c", "libs/ctr-devkit/devupdate/exitprims.c",
                   "libs/ctr-devkit/gpureset/gpureset.c")  # gpureset.c provides the reset primitive; its callers are linted
EXIT_ALLOW_FUNCS = {
    # ends the supervisor MODULE (another process) through PM; never this process
    ("libs/ctr-devkit/supervisor/client.c", "pm_end"),
}
EXIT_GPU_FILE = "port3ds/plat/gpu.c"
EXIT_GPU_PREFIX = "exitgpu_"
EXIT_PRIMS = re.compile(r"(?<![\w.>])(svcExitProcess|_exit|exit|abort|aptExit|svcTerminateProcess|PMAPP_TerminateTitle|"
                        r"NS_RebootToTitle|APT_HardwareResetAsync|PTMSYSM_RebootAsync|PTMSYSM_ShutdownAsync|svcKernelSetState|"
                        r"aptSetChainloader\w*|APT_DoApplicationJump|APT_PrepareToDoApplicationJump|GSPGPU_ResetGpuCore|"
                        r"gpureset_core|gspExit|C3D_Fini|gfxExit)\s*\(")
# Tool modes that run instead of the game (dev builds): their waits and arrays are not the game's.
SKIP_FILES = ("gpuprobe_mode.c", "calib_mode.c", "test_")

WAIT_CALLS = re.compile(r"\b(LightEvent_Wait|plat_event_wait|gspWaitForVBlank|gspWaitForVBlank1|gspWaitForPPF|gspWaitForPSC0|"
                        r"gspWaitForPSC1|gspWaitForP3D|gspWaitForDMA|gspWaitForEvent|gspWaitForAnyEvent|C3D_SyncDisplayTransfer|"
                        r"C3D_SyncTextureCopy|C3D_SyncMemoryFill|LightSemaphore_Acquire|CondVar_Wait)\s*\(")
WAIT_ARG = re.compile(r"\b(threadJoin|svcWaitSynchronization|svcWaitSynchronizationN|gxCmdQueueWait)\s*\(([^;]*)\)\s*;")
VRAM_NAME = re.compile(r"colorBuf|depthBuf|\bvram|VRAM|s_scratch_mem|efb_color|efb_depth|s_vt_right|s_vt_dtarget")
ALLOC_FUNCS = ("linearAlloc", "linearMemAlign", "linearRealloc", "linearGetSize", "linearFree", "linearSpaceFree",
               "vramAlloc", "vramAllocAt", "vramMemAlign", "vramMemAlignAt", "vramRealloc", "vramGetSize", "vramFree",
               "vramSpaceFree")
TYPE_BYTES = {"char": 1, "u8": 1, "s8": 1, "uint8_t": 1, "int8_t": 1, "bool": 1, "u16": 2, "s16": 2, "uint16_t": 2,
              "int16_t": 2, "short": 2, "u64": 8, "s64": 8, "uint64_t": 8, "int64_t": 8, "double": 8}
ARRAY = re.compile(r"^\s+(?:const\s+|volatile\s+)*(?:unsigned\s+|signed\s+|struct\s+)?(\w+)\s*\**\s*(\w+)((?:\[[^\]]+\])+)\s*(?:=[^=]|;)")
NOT_DECL = ("return", "static", "extern", "typedef", "case", "goto", "sizeof", "else", "delete")
STACK_MIN = 2048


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
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            j = min(j + 1, n)
            out.append(c + " " * (j - i - 2) + c if j - i >= 2 else c)
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def functions(text):
    """Yields (name, first_line_number, [(line_number, line)]) for each function body of comment-stripped text."""
    depth = 0
    name, start, body = None, 0, []
    buf = ""
    for no, line in enumerate(text.split("\n"), 1):
        if depth == 0 and name is None:
            if line.lstrip().startswith("#"):
                buf = ""
                continue
            if "{" in line:
                head = (buf + " " + line.split("{")[0]).strip()
                buf = ""
                before = head.split("(")[0]
                m = re.search(r"(\w+)\s*$", before) if "(" in head else None
                if m and "=" not in before and not re.match(r"(typedef|struct|enum|union)\b", head) and \
                        m.group(1) not in ("if", "while", "for", "switch", "__attribute__"):
                    name, start, body = m.group(1), no, []
            elif line.rstrip().endswith((";", "}")) or not line.strip():
                buf = ""
            else:
                buf += " " + line.strip()
        if name is not None:
            body.append((no, line))
        depth += line.count("{") - line.count("}")
        if depth <= 0:
            depth = 0
            if name is not None:
                yield name, start, body
                name = None


def eval_dim(expr, defines, depth=0):
    expr = expr.strip()
    if depth > 6:
        return None
    def sub(m):
        v = defines.get(m.group(0))
        if v is None:
            raise KeyError(m.group(0))
        r = eval_dim(v, defines, depth + 1)
        if r is None:
            raise KeyError(m.group(0))
        return str(r)
    try:
        e = re.sub(r"\b[A-Za-z_]\w*\b", lambda m: m.group(0) if re.fullmatch(r"0[xX][0-9a-fA-F]+[uUlL]*|\d+[uUlL]*", m.group(0)) else sub(m), expr)
        e = re.sub(r"(\b0[xX][0-9a-fA-F]+|\b\d+)[uUlL]+", r"\1", e)
        if not re.fullmatch(r"[\s\d\+\-\*/\(\)<>xXa-fA-F]+", e):
            return None
        return int(eval(e.replace("/", "//"), {"__builtins__": {}}, {}))
    except Exception:
        return None


def lint_file(rel, raw, defines, hits):
    text = strip_comments(raw)
    base = os.path.basename(rel)
    for fname, _start, body in functions(text):
        joined = "\n".join(l for _, l in body)
        # wait
        for no, line in body:
            for m in WAIT_CALLS.finditer(line):
                if m.group(1) == "plat_event_wait" and fname == "plat_event_wait":
                    continue
                hits.append(("wait", rel, fname, m.group(1), no))
        for m in WAIT_ARG.finditer(joined):
            if re.search(r"U64_MAX|,\s*-1\s*$", m.group(2).strip()):
                no = body[0][0] + joined[:m.start()].count("\n")
                hits.append(("wait", rel, fname, m.group(1) + " without limit", no))
        # gspexit
        stop_seen = False
        for no, line in body:
            if "plat_vblank_stop(" in line:
                stop_seen = True
            m = re.search(r"\b(gfxExit|gspExit)\s*\(", line)
            if m and not stop_seen and fname not in ("gfxExit", "gspExit"):
                hits.append(("gspexit", rel, fname, m.group(1) + " before plat_vblank_stop", no))
        # quitorder
        if fname == "plat_quit" and base == "boot.c":
            order = {}
            for no, line in body:
                for key in ("plat_console_halt(", "plat_vblank_stop(", "s_gpu_shutdown()", "exit("):
                    if key in line and key not in order:
                        order[key] = no
            down = order.get("s_gpu_shutdown()", 0)
            for key in ("plat_console_halt(",):
                if key not in order or order[key] > down:
                    hits.append(("quitorder", rel, fname, key.rstrip("(") + " must come before the GPU shutdown", order.get(key, body[0][0])))
            if "plat_vblank_stop(" not in order or order["plat_vblank_stop("] > order.get("exit(", 1 << 30):
                hits.append(("quitorder", rel, fname, "plat_vblank_stop must come before exit", body[0][0]))
            for no, line in body:
                if no > down and re.search(r"\b(gfx\w+|GSPGPU_\w+|gsp[A-Z]\w+|printf|consoleInit|C3D_\w+)\s*\(", line):
                    hits.append(("quitorder", rel, fname, "GSP, gfx or console call after the GPU shutdown", no))
        # exitprim
        norm = rel.replace(os.sep, "/")
        if norm not in EXIT_ALLOW_FILES and (norm, fname) not in EXIT_ALLOW_FUNCS and \
                not (norm == EXIT_GPU_FILE and fname.startswith(EXIT_GPU_PREFIX)):
            for no, line in body:
                for m in EXIT_PRIMS.finditer(line):
                    if m.group(1) == fname:
                        continue  # the definition of a function of that name
                    hits.append(("exitprim", rel, fname, m.group(1), no))
        # vramwrite
        for no, line in body:
            m = re.search(r"\b(memset|memcpy|memmove)\s*\(([^,]+),", line)
            if m and VRAM_NAME.search(m.group(2)) and "__wrap_" not in fname:
                hits.append(("vramwrite", rel, fname, m.group(1) + " to " + " ".join(m.group(2).split()), no))
        # rawalloc
        if base not in ("heaplock.c", "port_linstat.c"):
            for no, line in body:
                m = re.search(r"\b__real_(linear\w+|vram\w+)\s*\(", line)
                if m:
                    hits.append(("rawalloc", rel, fname, "__real_" + m.group(1), no))
        # stack
        for no, line in body:
            m = ARRAY.match(line)
            if not m or m.group(1) in NOT_DECL or line.lstrip().startswith(NOT_DECL):
                continue
            dims = re.findall(r"\[([^\]]+)\]", m.group(3))
            total, known = TYPE_BYTES.get(m.group(1), 4), m.group(1) in TYPE_BYTES or m.group(1) in ("int", "u32", "s32", "float", "uint32_t", "int32_t", "long", "unsigned", "size_t")
            ok = True
            for d in dims:
                v = eval_dim(d, defines)
                if v is None:
                    ok = False
                    break
                total *= v
            if ok and total >= STACK_MIN:
                hits.append(("stack", rel, fname, f"{m.group(2)}: {'' if known else 'at least '}{total} bytes", no))
        # smallstack
        for m in re.finditer(r"\b(threadCreate|plat_thread_create)\s*\(([^;]*)\)\s*;", joined):
            args = [a.strip() for a in m.group(2).split(",")]
            if len(args) >= 3 and "__real_" not in joined[max(0, m.start() - 8):m.start()]:
                v = eval_dim(args[2], defines)
                if v is not None and v < 16 * 1024:
                    no = body[0][0] + joined[:m.start()].count("\n")
                    hits.append(("smallstack", rel, fname, f"{args[0]}: {v} bytes", no))


def check_wraplist(hits):
    lock = os.path.join(ROOT, "port3ds/plat/heaplock.c")
    cm = os.path.join(ROOT, "port3ds/CMakeLists.txt")
    if not os.path.exists(lock) or not os.path.exists(cm):
        hits.append(("wraplist", "port3ds/plat/heaplock.c", "-", "file missing: the linear and VRAM allocators have no lock", 0))
        return
    src, cmake = open(lock).read(), open(cm).read()
    for f in ALLOC_FUNCS:
        if "__wrap_" + f not in src:
            hits.append(("wraplist", "port3ds/plat/heaplock.c", "-", f"no __wrap_{f}", 0))
        if not re.search(r"\b" + f + r"\b", re.sub(r"#[^\n]*", "", cmake)):
            hits.append(("wraplist", "port3ds/CMakeLists.txt", "-", f"no --wrap={f}", 0))


def collect(paths):
    files = []
    for p in paths:
        full = p if os.path.isabs(p) else os.path.join(ROOT, p)
        if os.path.isfile(full):
            files.append(full)
            continue
        for dp, _dn, fn in os.walk(full):
            for f in sorted(fn):
                if f.endswith((".c", ".h", ".cpp")):
                    files.append(os.path.join(dp, f))
    return sorted(f for f in files if not any(s in os.path.basename(f) for s in SKIP_FILES))


def key(h):
    return f"{h[0]} {h[1]} {h[2]} {h[3]}"


def run(paths, with_wraplist=True):
    files = collect(paths)
    defines, texts = {}, {}
    for f in files:
        raw = open(f, errors="replace").read()
        texts[f] = raw
        for m in re.finditer(r"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+([^\n/]+)", raw, re.M):
            defines.setdefault(m.group(1), m.group(2).strip())
    hits = []
    for f in files:
        lint_file(os.path.relpath(f, ROOT), texts[f], defines, hits)
    if with_wraplist:
        check_wraplist(hits)
    return hits


def self_test():
    import tempfile
    src = r'''
#define BIG 4096
static void worker(void* a) {
    for (;;) {
        LightEvent_Wait(&s_ev); /* idle */
    }
}
void bad_exit(void) {
    C3D_Fini();
    gfxExit();
}
void sneaky(void) {
    exit(0);
    svcExitProcess();
    obj.exit(1);
    my_exit(2);
}
void good_exit(void) {
    plat_vblank_stop();
    gfxExit();
}
void clear(C3D_RenderTarget* t) {
    memset(t->frameBuf.colorBuf, 0, 16);
    u8 raw[BIG + 8];
    static u8 fine[BIG];
    char small[64];
    threadJoin(t, U64_MAX);
    threadJoin(t, 1000000ULL);
    Thread x = threadCreate(worker, NULL, 4 * 1024, 0x30, 1, false);
    void* p = __real_linearAlloc(16);
}
'''
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "t.c")
        open(p, "w").write(src)
        got = sorted((h[0], h[2]) for h in run([p], with_wraplist=False))
    want = sorted([("wait", "worker"), ("gspexit", "bad_exit"), ("exitprim", "bad_exit"), ("exitprim", "bad_exit"),
                   ("exitprim", "sneaky"), ("exitprim", "sneaky"), ("exitprim", "good_exit"), ("vramwrite", "clear"), ("stack", "clear"),
                   ("wait", "clear"), ("smallstack", "clear"), ("rawalloc", "clear")])
    if got != want:
        print("self-test FAILED:\n got ", got, "\n want", want)
        return 1
    print("self-test ok")
    return 0


def main():
    args = sys.argv[1:]
    if "--self-test" in args:
        return self_test()
    show_all = "--all" in args
    update = "--update-baseline" in args
    paths = [a for a in args if not a.startswith("--")] or list(DEFAULT_DIRS)
    hits = run(paths)
    base = set()
    if os.path.exists(BASELINE):
        base = {l.strip() for l in open(BASELINE) if l.strip() and not l.startswith("#")}
    if update:
        with open(BASELINE, "w") as f:
            f.write("# Accepted hits of tools/port3ds/lint_sanity.py: rule file function detail. Each was reviewed\n"
                    "# (docs/archive/PORT_3DS_SANITY.md). Regenerate with --update-baseline only after a review of the new hits.\n")
            for k in sorted({key(h) for h in hits}):
                f.write(k + "\n")
        print(f"baseline written: {len({key(h) for h in hits})} entries")
        return 0
    new = [h for h in hits if key(h) not in base]
    for h in (hits if show_all else new):
        mark = "" if key(h) not in base else " (accepted)"
        print(f"{h[1]}:{h[4]}: {h[0]}: {h[2]}: {h[3]}{mark}")
    stale = base - {key(h) for h in hits}
    print(f"lint_sanity: {len(hits)} hits, {len(new)} not in the baseline, {len(stale)} baseline entries no longer found",
          file=sys.stderr)
    return 1 if new else 0


if __name__ == "__main__":
    sys.exit(main())
