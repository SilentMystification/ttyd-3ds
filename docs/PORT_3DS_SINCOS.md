# GameCube-identical sin and cos (owner question 16)

Status (2026-11-30, owner decision, question 16): **GameCube-identical sin/cos is NOT required. The fastest implementation wins.** `gc_sincosf.c` and `gc_fdlibm.c` stay in the tree as a reference and are **not linked into the game** (section 9 gives the reasons). The game's candidate is `port_sincosf` (section 10), behind the temporary switch `sincosfast` (default 0) until the console A/B. Sections 1 to 8 are the study that led to the decision and stay valid as a record.

## 1. Summary

- The GameCube's `sin`/`cos` are MSL fdlibm **built with fused multiply-adds** (`-fp_contract on`: 9 `fmadd`/`fmsub` in `__kernel_sin`, 9 in `__kernel_cos`, 2 that change values in `__ieee754_rem_pio2`). MSL's `sinf(x)` is `(float)sin((double)x)`.
- Host comparison over every float input, against that GameCube computation:
  1. **`sinf`/`cosf` (newlib, ARM optimized-routines): not identical.** 29,362,802 inputs give a different `sinf` (0.686 %) and 28,209,648 a different `cosf` (0.659 %), always by 1 ulp. In the port, these calls come only from `PSMTXRotRad` (rotation matrices): 163-187 calls per frame in gor_01, 211-310 in a battle.
  2. **`(f32)sin(f)` / `(f32)cos(f)` through the double `sin`/`cos` (newlib fdlibm, unfused): identical for all inputs** (0 differences after the narrowing). The double results differ for 0.27 % of the float inputs (sin 11,585,530, cos 11,095,728). This matters only where the game keeps the double. 587 of the 724 `sin`/`cos` calls in `src/` are cast to `f32` at the call site.
- New code, not linked: `port3ds/gcmath/gc_sincosf.c` has `gc_sinf`, `gc_cosf` and `gc_sincosf`. For **all 2^32 inputs** they equal the GameCube's `(float)sin((double)x)` and `(float)cos((double)x)` (host, exhaustive, 0 differences). The fast path uses only 32-bit integer arithmetic: no double, no divide. About 1 result in 10^5 (9.8e-6) takes a slow path. The slow path runs the GameCube's own double computation (`port3ds/gcmath/gc_fdlibm.c`, software fused multiply-add).
- Cost: on the host, `gc_sincosf` takes 58 ns against 19 ns for newlib `sinf` + `cosf` (3x). The console estimate is 2-3x per call, which is +0.02 to +0.06 ms per frame at the battle peak of 310 rotations per frame (0.1-0.4 % of 16.7 ms). Code: +5.6 KB text and 1.1 KB tables for the fast path, +6.0 KB for the slow path.
- Recommendation: **switch `sinf`/`cosf` to `gc_sinf`/`gc_cosf`** (in the matrix rotations, one `gc_sincosf`). This closes the only measured sin/cos identity gap at a small cost. Keep the double `sin`/`cos`: as the game uses them they already match. Measure on the console first (section 7).

## 2. What the GameCube computes

| entry | MSL (GameCube) | fused ops in the object code |
|---|---|---|
| `sin`, `cos` (double) | fdlibm `s_sin`/`s_cos` -> `__kernel_sin`/`__kernel_cos`, `__ieee754_rem_pio2`, `__kernel_rem_pio2` | k_sin 9, k_cos 9, e_rem_pio2 4 (2 change values: `n = (int)(t*invpio2 + half)` and the `pio2_2t`/`pio2_3t` corrections), k_rem_pio2 24 (all on exact products: no effect) |
| `sinf`, `cosf` | `math_ppc.c`: `return sin(x);` (double, then `frsp`) | as `sin`/`cos` |
| `tan`, `atan`, `atan2`, `acos`, `asin`, `hypot`, `pow`, `log` | fdlibm | k_tan 17, s_atan 13, e_acos 32, e_asin 26, e_hypot 5, e_pow 20, e_log 15 |
| `sqrtf` | inline in MSL `math.h`: `__frsqrte` and 3 Newton steps in double | (not fdlibm) |
| `fmod`, `floor` | exact | 0 |

Sources: the original object code `build/G8ME01/asm/MSL_C.PPCEABI.bare.H.a/*.s`, and `configure.py` (MSL is built with `-fp_contract on`). A PowerPC `fmadd` rounds once.

The reference, `port3ds/gcmath/gc_fdlibm.c`, follows `k_sin.s`, `k_cos.s`, `e_rem_pio2.s`, `s_sin.s` and `s_cos.s` instruction by instruction. Each fused instruction is one `fma`. Independent cross-check: host GCC compiles MSL's C with `-mfma -ffp-contract=fast` (GCC fuses every `a*b+c`). It gives the same double for every float input (0 differences in 2 x 2^32 inputs). Thus the fusions are where CodeWarrior put them, and the 24 fused ops of `k_rem_pio2` have no effect.

## 3. What the port computes now

| port entry | implementation | call sites in the release ELF |
|---|---|---|
| `sin` / `cos` | newlib fdlibm, `vmla.f64` (unfused) | 740 / 627 |
| `sinf` / `cosf` | newlib optimized-routines (double inside, <= 0.56 ulp) | 485 / 485 (`PSMTXRotRad`, `PSMTXRotAxisRad`, `MTX44Rot*`, quaternions; LTO inlines them) |
| `tan`, `atan`, `atan2`, `acos`, `asin` | newlib fdlibm, unfused | 8, 7, 27, 4, 1 |
| `tanf`, `atan2f` | newlib float fdlibm | 2, 1 |
| `sqrtf` | `vsqrt.f32` (correctly rounded) | inline |

Exhaustive host comparison, every finite float x (4,278,190,080 inputs), against the GameCube's `(float)sin((double)x)` and `(float)cos((double)x)` (`tools/port3ds/sinstudy/gcref_test.c`, `gcref compare`):

| port path | sin: inputs that differ | cos: inputs that differ |
|---|---|---|
| newlib `sinf` / `cosf` (the port's `sinf`/`cosf`) | 29,362,802 (0.686 %), 1 ulp | 28,209,648 (0.659 %), 1 ulp |
| `(float)` of newlib `sin`/`cos` (strict fdlibm) | **0** | **0** |
| double result of newlib `sin`/`cos` | 11,585,530 (0.271 %) | 11,095,728 (0.259 %) |

newlib `sinf` differences by binade of x: none below 2^-12. In [2^-12, 2^-5): 1,000 to 15,000 per binade. Near 1 radian: 0.2-0.6 million per binade. From 2^1 up: about 218,000 per binade. `cosf` is similar. The game passes angles in radians, mostly |x| < 8, which is the dense zone.

Notes:
- newlib `sinf`/`cosf` here is the transliteration of the devkitARM object code (`tools/port3ds/sinstudy/newlib_sincosf.h`). The `sinf` count equals the earlier study (`study.c`, 29,362,802), which compared against unfused fdlibm. Fused or not, the GameCube's float results are the same.
- The double `sin`/`cos` of the port differ from the GameCube in the last bits of the double. A site that casts the result to `f32` (587 of 724 in `src/`) cannot see the difference. A site that keeps the double, for example `d * sin(a)` in double, sees it for 0.27 % of the arguments. Those sites need `gcm_sin`/`gcm_cos` (exact, slow) or a check of the site. This has not been done (section 7).
- Not studied: `tan`, `atan`, `atan2`, `acos`, `asin` (fused on the GameCube, unfused in the port: the same kind of last-bit difference is possible), `tanf`/`atan2f` (newlib float code: not identical), and `sqrtf` (GameCube `frsqrte` with Newton steps against the port's correctly rounded `vsqrt`).

## 4. Calls per frame (Azahar)

Counter: `port3ds/plat/port_mathcount.c`. It runs in Debug mode only, with no switch. In non-retail builds the linker sends the libm entries and `PSMTXRotRad` through it (`--wrap`). Every 300 game frames it logs the calls per frame and the 16 busiest call sites (return addresses). Runs: dev build, Azahar, `fastboot`. Azahar ran at about 20-28 game frames per second, so each run gives 3-4 windows in 300 s.

| scene (frames) | `sin` | `cos` | `sinf` | `cosf` | `PSMTXRotRad` | `tanf` | `atan2` | `tan` |
|---|---|---|---|---|---|---|---|---|
| gor_01, idle in town (600-900) | 44.8 | 39.0 | 163.5 | 163.5 | 162.7 | 3.8 | 33.6 | 0 |
| gor_01 (900-1200) | 51.0 | 42.7 | 187.2 | 187.2 | 186.2 | 4.0 | 43.0 | 0 |
| gor_01 (1200-1500) | 51.0 | 43.7 | 174.5 | 174.5 | 173.5 | 4.0 | 40.4 | 0 |
| hei_01 battle 0, `btlauto=perfect` (600-900, start at 695) | 16.8 | 10.8 | 240.9 | 240.9 | 240.6 | 3.9 | 2.0 | 0.3 |
| battle (900-1200) | 25.6 | 6.5 | 309.9 | 309.9 | 309.7 | 4.0 | 1.0 | 0 |
| battle (1200-1500) | 19.3 | 5.6 | 263.9 | 263.9 | 263.6 | 4.0 | 1.0 | 0 |
| battle (1500-1800) | 12.3 | 4.1 | 210.9 | 210.9 | 210.8 | 4.0 | 1.0 | 0 |
| boot / title (0-600) | 1.0-2.7 | 1.0-2.9 | 13.0 | 13.0 | 13.0 | 3.0 | 1.0 | 0-0.6 |

`atan`, `atan2f`, `acos`, `asin`, `hypot`, `pow`, `log`, `sqrt`: 0 in these windows. All but about 1 of the `sinf`/`cosf` calls per frame come from `PSMTXRotRad`.

Busiest call sites (addr2line on the dev ELF):

| site | function | calls per frame |
|---|---|---|
| `C_MTXRotRad` (mtx_sdk.c:226-227) | `sinf` + `cosf` of every `PSMTXRotRad` | 163-310 each |
| `pushGXModelMtx_JointNode__`, `pushGXModelMtx_TransformNode__` (animdrv.c:4959-5092) | `PSMTXRotRad`: model joint and node matrices | gor_01 about 90; battle about 160-230 |
| `mtx_setup` (npcdrv.c:305) | `PSMTXRotRad`: NPC matrices | gor_01 33-42 |
| `camMain` (camdrv.c:230) | `PSMTXRotRad`: camera | 13 (every frame, also on the title) |
| `_animPoseDrawMtx` (animdrv.c:6399), `_mapEnt` (mapdrv.c:379), `mapObjRotate` (mapdrv.c:4944), `iconDisp` (icondrv.c:437), `btlUnitPartsDisp` (battle_disp.c:736, 812) | `PSMTXRotRad` | 4-7 each |
| `ttyd_sincosf` (system.c:760-761, the game's `sincosf` in degrees) | `sin` + `cos`: facing to x/z direction (Mario, party, NPC movement) | gor_01 22-27 each; battle about 2 |
| `sinfd` (battle_sub.c:10) | `sin` | 7-14 |
| `intplGetValue` (system.c:225-261) | `sin`/`cos`: event interpolation curves | 2-9 |
| `calc3D` (pmario_sound.c:10067-10084), `SoundEfxMain` (sound.c:1326) | `sin`/`cos`: 3D sound pan | 1-2.6 |
| `evt_npc_move_position` (evt_npc.c:554-556), `urouro_main_func` (evt_urouro.c:139) | `sin`/`cos`: NPC movement and wandering | 1.7-2 |

Which game systems use them:
- **`sinf`/`cosf` (the non-identical path)**: rotation matrices of models (animation joints and nodes), NPCs, the camera, map objects (`_mapEnt`, `mapObjRotate`), icons and battle units. Most of them go to drawing. The map-object matrices also place collision (hitdrv takes map transforms), and joint matrices can give positions that game code reads. The counter cannot tell which results reach game state. A 1-ulp difference in a matrix entry is a sub-pixel change on screen. In game state it can grow (a collision test on a boundary, a position fed back every frame).
- **`sin`/`cos` (identical as used)**: movement direction (`ttyd_sincosf`, `evt_npc_move_position`, `urouro`), battle motion (`sinfd`), event interpolation (`intplGetValue`), sound panning.

## 5. The new functions (`port3ds/gcmath/`)

Files:
- `gc_sincosf.c/.h`: the fast path.
- `gc_sincosf_tables.h`: generated by `tools/port3ds/sinstudy/gen_gcsincos_tables.c` (MPFR).
- `gc_fdlibm.c/.h`: the GameCube's double `sin`/`cos`, used as the slow path and as the reference. `gcm_fma` is a correctly rounded fused multiply-add in integers (VFPv2 has none).

`CMakeLists.txt` does not build them: the `plat/` and `game/` globs do not include `port3ds/gcmath/`.

Method (the CORE-MATH pattern):
1. |x| < 2^-12: `sin` returns x and `cos` returns 1. The GameCube gives the same; the exhaustive check covers it.
2. Reduction, for any exponent: the 24-bit mantissa times a 96-bit window of 2/pi (3 `umull`) gives the quadrant and r in [-1/2, 1/2] with 64 fraction bits. The same code does Cody-Waite for small x and Payne-Hanek for large x. 2/pi table: 8 words.
3. |r| = k/64 + d. A 33-entry table (1056 bytes) holds sin and cos of k pi/128, and the same times pi/2, with 63 fraction bits. Then `sin = S - S c2 + sgn(d) (Cp |d| - C s3)` and `cos = C - C c2 - sgn(d) (Sp |d| - S s3)`, where c2 = 1 - cos(delta) and s3 = |delta| - sin|delta| are 32-bit fixed point.
4. Rounding test: v (63 fraction bits) has an absolute error bound err = 2^16 + 2^22 x (table value) units. If [v - err, v + err] holds no float midpoint, the rounded v is the correctly rounded result, and it is also the GameCube's result (the GameCube's double is within 2^-52 relative of the true value). Otherwise the slow path returns `(float)gcm_sin((double)x)`, which is the GameCube's own computation, including its rare misrounding.

Verification (host, `tools/port3ds/sinstudy/`):

| check | result |
|---|---|
| `gc_sinf`, `gc_cosf`, `gc_sincosf` (both outputs) against GameCube `(float)sin/cos((double)x)`, all 2^32 inputs (NaN compared as NaN) | **0 differences** in each of the 4 x 2^32 results |
| slow-path calls | 168,760 of 4 x 2^32 results (9.8e-6) |
| every error bound halved (`GCS_ERR_SHIFT=1`) | 0 differences (the bounds have at least 2x room); a quarter of the bounds fails on 2 `cos` inputs |
| `gc_fdlibm` with the software `gcm_fma` against C99 `fma`, all float inputs, double results | 0 differences (sin and cos) |
| `gcm_fma` against C99 `fma`, 4e8 random operands, a quarter with deep cancellation | 0 differences |
| `gc_fdlibm` (transcription) against GCC-fused MSL C | 0 differences |

NaN: for an infinity input both return the default NaN (`0x7FC00000`; the GameCube's `x - x` gives the same). For a NaN input, the bits depend on the FPU's NaN mode (3DS RunFast "default NaN" against PowerPC propagation). The game does not pass NaN; this is not checked.

Speed, host (one thread, x86-64, angles in [-2pi, 2pi]):

| function | ns/call |
|---|---|
| `gc_sinf` | 37.6 |
| `gc_cosf` | 36.3 |
| `gc_sincosf` (both) | 58.4 |
| newlib `sinf` / `cosf` (transliteration) | 9.3 / 9.8 |
| strict fdlibm `(float)sin((double)x)` / cos | 28.8 / 29.3 |
| GameCube reference with hardware FMA | 69.9 |

On the host, `gc_*` splits every 64-bit product into 32-bit pieces, as on the ARM11, so the host is slower than necessary. The host ratio is an upper bound for the ARM11, which does doubles slowly.

ARM11 build (`tools/port3ds/sinstudy/arm_build.sh`: devkitARM, `-march=armv6k -mtune=mpcore -O2`):

| item | value |
|---|---|
| `gc_sinf` / `gc_cosf` / `gc_sincosf` text | 1316 / 1332 / 2152 bytes |
| tables | 1056 + 32 bytes |
| slow path (`gc_fdlibm.o`) | 6036 bytes text + 456 bytes data (`k_rem_pio2` 1960, `gcm_fma` 2120) |
| `gc_sinf` common path (\|x\| < 4, no slow path), counted in the disassembly | about 176 instructions, 17 `umull`/`umlal`, 0 VFP, 0 divide |
| `gc_sincosf` common path (estimate from the disassembly) | about 245 instructions, 23 `umull`/`umlal` |
| cycle estimate, `gc_sinf` (ARM11: 1 cycle per ALU op, 3 per `umull`, +20 % interlocks) | about 250 cycles = 0.31 us at 804 MHz |
| cycle estimate, `gc_sincosf` | about 350 cycles = 0.44 us |
| newlib `sinf` (estimate: about 60 instructions, a chain of about 10 dependent VFP double ops at 8-9 cycles latency) | about 120-160 cycles = 0.15-0.20 us |

These are estimates. No console measurement exists (`calib` has a `sinf` row, but no console run yet).

## 6. Ramifications

Identity gained:
- `sinf`/`cosf` become GameCube-identical for every input. This removes the 0.66-0.69 % 1-ulp differences in every rotation matrix that `PSMTXRotRad` makes. These matrices place models, NPCs, the camera and map objects, 160-310 per frame.
- With the double `sin`/`cos` (already identical where the game casts to `f32`), every measured sin/cos path then matches the GameCube.

Identity not gained:
- Sites that keep the double result of `sin`/`cos`. Some of the 137 uncast calls in `src/` may do that. Each needs a check; `gcm_sin`/`gcm_cos` give the exact double (slow: soft FMA).
- `tan`, `atan`, `atan2` (33-43 per frame in gor_01), `acos`, `asin`, `tanf`, `atan2f` and `sqrtf` are not studied. `atan2` and `tanf` are the frequent ones.

Cost per frame (console estimate):
- Battle peak: 310 `PSMTXRotRad` per frame. Now `sinf` + `cosf` cost about 2 x 0.15-0.20 us = 0.30-0.40 us per rotation. With `gc_sincosf`: about 0.44-0.6 us (the cycle estimate, or the host ratio of 3x as an upper bound). The difference is +0.04 to +0.3 us per rotation, so **+0.01 to +0.09 ms per frame** (0.1-0.6 % of 16.7 ms). gor_01 (187 per frame): about two thirds of that.
- Slow path: 1e-5 of calls at about 3-10 us (soft FMA): below 0.01 ms per frame on average.
- No change for the double `sin`/`cos`.

Code size: +5.6 KB text and 1.1 KB tables for the fast path, +6.0 KB for the slow path. When nothing else calls newlib `sinf`/`cosf`, those drop out (about 1.2 KB and their tables). The image limit (end below 0x01000000) is not near.

Risks:
- The proof is the exhaustive host test of the C code. The ARM build is the same C, compiled by GCC for ARMv6K, with no float operation on the fast path. Integer behaviour is the same on both targets: no undefined behaviour, and shifts are guarded to below 64. A console check of a sample against the host values is still a good gate.
- The GameCube reference assumes PowerPC `fmadd` rounds once (architecture definition; Dolphin also models it that way). A Dolphin or console spot check of a few hundred inputs near rounding boundaries would confirm it without the host.

## 7. Recommendation

1. Switch the port's `sinf`/`cosf` to `gc_sinf`/`gc_cosf` (linker `--wrap=sinf,cosf`, or `#define` in `port3ds_prefix.h`), and make `C_MTXRotRad` / `C_MTXRotAxisRad` / `C_MTX44Rot*` call `gc_sincosf` once. Plain code with no switch, after this A/B:
   - `calib` gets rows `gc_sinf` and `gc_sincosf` beside newlib `sinf`/`cosf`. One console run gives ns per call. Accept if the battle-peak cost (310 x difference) stays under 0.2 ms per frame.
   - The determinism gate (`determ_ab.py`) on the same scenes, before and after the switch.
2. Keep the double `sin`/`cos`. After the `(f32)` cast they already match. Optionally, check the 137 uncast call sites in `src/` (for example with `-Wdouble-promotion`, or by reading them), and use `gcm_sin`/`gcm_cos` where a site keeps the double.
3. Next candidates with the same method: `atan2` (33-43 per frame in gor_01) and `tanf` (4 per frame), then `sqrtf` (the GameCube's `frsqrte` result is not the correctly rounded one).

## 8. Reproduce

```
tools/port3ds/sinstudy/run_gcref.sh                 # host build into build/sinstudy (gcc, OpenMP)
build/sinstudy/gcref fma                            # software fma against C99 fma, 4e8 cases (8 s)
build/sinstudy/gcref xcheck                         # transcription against GCC-fused MSL C, 2 x 2^32 (9 min)
build/sinstudy/gcref soft                           # gc_fdlibm with software fma against C99 fma (18 min)
build/sinstudy/gcref compare                        # section 3 table
build/sinstudy/gcsincos exhaustive                  # section 5 verification (8 min, 16 threads)
build/sinstudy/gcsincos_tight exhaustive            # the same with every error bound / 2
build/sinstudy/gcsincos timing
gcc -O2 tools/port3ds/sinstudy/gen_gcsincos_tables.c -lmpfr -lgmp -o build/gen && build/gen > port3ds/gcmath/gc_sincosf_tables.h
tools/port3ds/sinstudy/arm_build.sh                 # ARM objects and disassembly into build/sinarm
```
Calls per frame: make a dev build (`tools/port3ds/build.sh --dev --no-cia`). Then run `run_azahar.py --switches "map=gor_01" --frames 1500 --long 300` and `--switches "map=hei_01 story=30 battle=0-5 btlauto=perfect" --frames 1800 --long 300`. The data is in the `mathcount:` lines of the game log. To resolve a site, run `arm-none-eabi-addr2line -f -e build/3ds/game-dev/ttyd.elf <address - 4>`.

## 9. Why gc_sincosf and gc_fdlibm are not used (owner decision, 2026-11-30)

- The owner allows optimized sin/cos that differ from the GameCube in the last bit ("use whatever is fastest"). The only gain of `gc_sinf`/`gc_cosf` is bit identity (section 6), and bit identity is no longer a goal for these functions.
- The cost is real: 3x the host time of newlib `sinf` + `cosf` (section 5), +5.6 KB text, +1.1 KB tables, and 6 KB of slow path with a software fused multiply-add (`gcm_fma`). It runs 163-310 times per frame in the hot path (section 4).
- Nothing builds them: `port3ds/CMakeLists.txt` globs `port3ds/game/*.c` and `port3ds/plat/*.c`, and `port3ds/gcmath/` is in neither. Keep it that way. The files and the tests in `tools/port3ds/sinstudy/` stay as a reference for a future identity gate (for example to find which sites need the exact double `sin`/`cos`).
- The double `sin`/`cos` are not touched (section 3).

## 10. The fast candidate: port_sincosf (switch `sincosfast`)

`port3ds/game/port_sincosf.c`, declared in `port3ds/include/plat/port_sincosf.h`: `void port_sincosf(float x, float* s, float* c)`.

Method:
1. One shared reduction. `k = round(x * 2/pi)` with the 1.5 x 2^23 trick; the low two bits of that float are `k mod 4` (the quadrant).
2. Cody-Waite in float only (no double, no divide, no fused operation; the file needs `-ffp-contract=off`). `r = x - k pi/2` from parts of pi/2 whose products with `k` are exact floats: tier A (|k| <= 63, |x| < 98): three 18-bit parts; tier B (|x| < 65536): six 8-bit parts. The sum is kept as an unevaluated pair (hi, lo) with error-free `two_sum` steps, so `r` is accurate to about 2^-48 of its own size even when x is next to a multiple of pi/2. `|x| < pi/4`: no reduction. `|x| >= 65536`, NaN, Inf: newlib `sinf`/`cosf` (slow but correct).
3. Minimax-style polynomials (Chebyshev least squares, `tools/port3ds/sinstudy/gen_sincosfast.py`) in `z = r*r` on `|r| <= 0.82`: sin degree 11 (5 coefficients), cos degree 10 (4 coefficients plus the exact `1 - z/2` split as in fdlibm). `lo` enters as a first-order correction.
4. The quadrant picks and signs the two results through a two-element array and two 4-entry sign tables (no branch).

Use in the game: `tools/port3ds/gen_mtx.py` turns every `sinf(a)`/`cosf(a)` pair of one angle in the SDK matrix code into one call `port_sincos_sw`. The pairs are in `C_MTXRotRad` (so `PSMTXRotRad`, the 163-310 calls per frame of section 4), `C_MTXRotAxisRad`, `C_MTX44RotRad` and `C_MTX44RotAxisRad` and the quaternion function with `sh`/`ch`. Switch `sincosfast` (default 0 = newlib `sinf` + `cosf`, as before; 1 = `port_sincosf`). The other callers (section 4: `ttyd_sincosf`, `sinfd`, `intplGetValue`, sound pan, NPC movement) call the double `sin`/`cos` on their own and are not changed: state-bearing code keeps its current results. Determinism: with `sincosfast=1` the rotation matrices change in the last bit, so `determ` output differs from `sincosfast=0` by design.

Accuracy (host, exhaustive over every float with |x| <= 65536, both signs, 2,399,141,890 inputs, against double `sin`/`cos`; `tools/port3ds/sinstudy/sincosfast_test.c exhaustive`):

| | sin | cos |
|---|---|---|
| max error | 0.8087 ulp (x = 4837.28467) | 0.8028 ulp (x = 0.798396468) |
| results not correctly rounded (> 0.5 ulp) | 9,316,504 (0.39 %) | 9,557,148 (0.40 %) |
| > 1 ulp | 0 | 0 |
| > 2 ulp | 0 | 0 |

Speed, host (x86-64 with fast double arithmetic: **not** a prediction for the ARM11, where newlib's double chain is slow; `sincosfast_test timing`, ns per call for one sin + cos pair, 20e6 calls over 4096 random angles):

| x range | port_sincosf | newlib sinf+cosf (transliteration, doubles) | glibc sinf+cosf |
|---|---|---|---|
| +-2 pi | 24.1 | 12.3 | 13.2 |
| +-100 | 26.2 | 14.9 | 15.4 |
| +-30000 (tier B) | 72.1 | 24.0 | 19.5 |

On the host the new code is about 2x slower, because x86 does doubles at full speed. ARM11 cost is unmeasured. ARM build of the file (`-march=armv6k -mtune=mpcore -O2`): 1004 bytes text, no table, no call, no VFP double. Common path (tier A) about 70 VFP and ALU instructions. Console microbench (do not run before the console A/B): `calib` rows `sincosf_newlib_pair`, `sincosf_port_pair` (x in 0..2 pi, the game's range), `sincosf_newlib_big`, `sincosf_port_big` (x in 0..3000, tier B); `calibonly=sincosf` selects them; `calibpmu` gives cycles, or multiply ns by 0.804. Decision rule: `sincosfast=1` wins if `sincosf_port_pair` is faster than `sincosf_newlib_pair` (then delete the switch, keep `port_sincosf`, delete the `sinf`/`cosf` branch); otherwise delete `port_sincosf`, `sincosfast`, the calib rows and the generator change, and keep newlib.

Azahar sanity (dev build, `sincosfast=1`): see the ledger row in `docs/PORT_3DS_SWITCHES.md`.
