# WIP branch triage (2026-11-30)

Triage of the unmerged `wip/*` branches on origin. The result is local branch `wiptriage`, made from `port3ds` at
`cc2aab3f`. Nothing was pushed.

Method for each branch: `git merge-base --is-ancestor`, `git log port3ds..wip/<b>`, the branch's commit messages and
docs, and a trial merge (`git merge-tree`). No branch had a `HANDOFF.md`, so no file was moved to `docs/handoffs/`.
The reference for "superseded" is docs/archive/PORT_3DS_NATIVE_RENDER.md, "Fallback-only from here (stop optimising)", and
the console facts of 2026-11-30: C3 (`gxthread=2 gxpipeline=1`) hangs the GPU, and the record path is to be deleted.

Verdicts: MERGE (merged into `wiptriage`, default off, compiles), DROP (not merged; the branch stays on origin),
OWNER (needs a decision; not merged).

## Table

| Branch | Verdict | Reason | Merge commit |
|---|---|---|---|
| gxstereo2 | MERGE | Stereo 3D is a release goal. `gxstereo=1`: a record started with 3D off writes no stereo marks (no mark words, no full state resend, no list split). `gxstereo=3`: in stereo, marks before the last are empty and the tail start is written once at the record end; `=4` verifies 3 through the register model. `stereostats` gets a per-eye line. Builds on gxonehop/K, which nmap and nanim also use. Includes gxstereo | `a95adc8f` |
| gxstereo | MERGE (through gxstereo2) | Its one commit `013934e3` is the first commit of gxstereo2 | `a95adc8f` |
| aramlin | MERGE | `aramgen`: ARAM write stamps let a voice start skip the cache-vs-ARAM `memcmp` (about the cost of the copy). Small, audio-only | `705934e5` |
| dlcblob | MERGE | `dlcblob`: compact vertices in display-list cache blobs (108 -> 24-36 bytes a vertex). Heap margin matters on the console; the cache stays under nmap (`gx_dlcache_open_tok`) | `1a3f7ced` |
| dlcjobs | MERGE | `dlcjob`: cache entry builds as ring jobs on worker 0, for the map-load hitch (native plan step 7, "bake jobs", still in the revised order). Conflict with dlcblob resolved: the jobs copy full `GxVertex` records, so `dlcjob` turns itself off under `dlcblob` (log line) | `36f899bf` |
| sortjob | MERGE | `sortjob`: parallel `qqsort` (dispSort) on the job workers, permutation identical. Game-side parallel work (owner core-split rule). `src/` change under `TARGET_PORT` | `cdafda98` |
| flushmtx | MERGE (mapmtxjob only) | `mapmtxjob` merged (mapReCalcMatrix subtrees on the job workers). `gxnoflush` not taken: `gpuclean` (wip/gpuplace, merged) already skips the record's own cleans of linear-heap buffers and replaces the C3D_FrameEnd heap flush that gxnoflush relied on | `79f3be74` |
| gamepar2 | MERGE | `mapdispjob` phase P lists only objects with work (same switch); `animprejob` early pose evaluation on worker 0. Conflicts with nanim only in `animdrv.c` includes | `847459e6` |
| gxcall | MERGE | GX native step 5 (CALL mode): whole batch chunks called from the frame list instead of copied. On the K path that nmap uses, not fallback. Console-gated: gpuprobe `cmdlist` first (Azahar is no evidence for jump semantics). Note: its "no flush added" reasoning assumes the C3D_FrameEnd heap flush; with `gpuclean`/`gpuplace` (frame list in QTM) the console run must cover that combination | `5fe11c9d` |
| vshround2 | MERGE | `gxvshlit2`, `gxvshpost`, `gxvshpal`: more draws on the vertex-shader path (lit alpha, channel 1, specular; post-transform matrices; matrix palette for win_00). Shader changes are byte-neutral at default by design; the sanity run below checks it. Also takes `win_00` into `gx_perf_ab.py` (the uncommitted line of batch3) | `1f3b5cc4` |
| whyslow | MERGE | Calibration-mode rows that time one instruction kind each (Azahar vs console timing model) and `TTYD_AZAHAR_CPU_CLOCK` in `run_azahar.py`. Debug tool, no switch. Was an unverified session-end WIP; compiles. `docs/PORT_3DS_WHYSLOW.md`, which its comments name, does not exist | `52544cd2` |
| gxsplit3 | DROP | gxsplit stages 1-3 move K onto the translator thread: `gxsplit=1` is `gxthread=2 gxpipeline=1`, the record path that hangs the GPU on the console (C3) and is slated for deletion. Its event ring and state-list deltas (gxsdlx-style) are record-path / fallback work | - |
| batch7 | DROP | gxsplit3 plus a merge of an older port3ds; no other commit | - |
| gxbopen2 | DROP | gxlcall + gxbopen + gxbopenxf: batch forming and `bat_open` validation, listed fallback-only; most of the gain goes away with nmap | - |
| gxlcall | DROP | Inline batch-member test before `gx_call_list`: fallback-only (NATIVE_RENDER.md); included in gxbopen2 | - |
| gxrows | DROP | `gxrows` (uniform rows compared once) is listed fallback-only ("most of gxrows' gain goes away with nmap"). `gxkold` (no state region copies under K) is in the same commit; conflicts with gx_draw.c. See owner question 1 | - |
| gxtexkey | DROP | Keep TEX over a TEV change: front-end state work listed fallback-only | - |
| gxsdlx | DROP | gxsdl state lists as net deltas: gxsdl and the gxrecfuse record path are fallback-only / slated for deletion | - |
| qtmplace | DROP | QTM placements for GX-native buffers by `place=`. Superseded by wip/gpuplace (merged), which redesigned `memplace.c` (tier policy, VRAM tier, priorities) and already places `gx frame list` and `gx chunks`; conflicts in 4 files. The remaining rows (imm ring, class/layout blocks, ListObj index, class intern) can be added as gpuplace policy rows. See owner question 2 | - |
| batch1 | DROP (aggregate) | Merge of dlcblob + aramlin + gxtexkey; no own commit. Content triaged per branch | - |
| batch2 | DROP (aggregate) | Merge of gxsdlx + dlcjobs + gxstereo; own WIP commit `4cfae046` only changes the gxsdl log interval (gxsdl is fallback-only) | - |
| batch3 | DROP (aggregate) | Merge of gxsplit stage 1 + vshround2; own WIP commit `d6266eff` adds `win_00` to `gx_perf_ab.py` (taken with vshround2) | - |
| batch4 | DROP (aggregate) | Merge of gxrows + sortjob + flushmtx; no own commit | - |
| batch5 | DROP (aggregate) | Merge of qtmplace + gamepar2 + gxcall; no own commit | - |
| batch6 | DROP (aggregate) | Merge of gxbopen2 + gxstereo2; no own commit | - |
| gxfifo, gxfifo2, gxfifo3 | already merged | ancestors of port3ds (gxfifo3 merged in `4825262b`) | - |
| gxown, gxown2 | already merged | ancestors of port3ds (`f22fe41e`) | - |
| consoleloop, consoleloop2 | already merged | ancestors of port3ds (`a9aac6bd`) | - |
| debugmode | already merged | ancestor of port3ds (with menutabs, `45b735de`) | - |

The switch rows for every merged switch are in docs/PORT_3DS_SWITCHES.md, section "Added by the wip triage"
(all PENDING-CONSOLE, temporary).

## Builds and sanity

- Dev build (`tools/port3ds/build.sh --dev --no-cia`) after each merge: OK, no new warnings.
- Release build: see "Results" below.
- Azahar sanity: `determ_ab.py --build <port3ds CIA> --build-b <wiptriage CIA>`, defaults (no switches), gor_01 and
  battle. Pass: every shot byte-identical. Results below.

## Results

- `port3ds` moved to `815e01e3` (texlife) during the triage; it is merged into `wiptriage` (`5cb0159f`, no conflict).
- Dev build of the final `wiptriage`: OK. Release build (LTO, CIA): OK; only the warnings the base build has too.
- Azahar sanity (one instance), release CIAs: base `port3ds` `815e01e3` against `wiptriage` `5cb0159f`, no switches,
  shots 780-785: gor_01 6 of 6 byte-identical (91.6 % of pixels off the commonest colour), battle 6 of 6
  byte-identical (about 80 %). Defaults are unchanged.
- No switch of the merged branches was run (no verify mode, no timing). Each needs its gates (docs named in the
  switch ledger rows) and then the console A/B.

## Owner questions

1. `gxkold` (wip/gxrows): K costs about +2.5 ms of core 0 on the console (gor_01). gxkold removes K's state region
   copies and is not replaced by nmap. Re-do it on the current base (it conflicts with gx_draw.c), or wait for the nmap
   console numbers?
2. qtmplace: add its remaining placements (imm ring, class/layout blocks, ListObj index, class intern) as gpuplace
   policy rows now, or only after the gpuplace console A/B?
3. Stereo: GX_NATIVE.md step 6 still has the open question "per-eye rows on the CPU (byte-identical) or a shader shear
   (cheaper, not identical)". With the relaxed-visuals rule (near-identical is OK), is the shear allowed for stereo?
