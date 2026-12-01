# Function-pointer casts and the 3DS build

Audit of every call through a cast function pointer in src/ and rels/ (branch castaudit). Line numbers are the lines before the fixes; search for the helper names to find the fixed sites.

Why it matters: the decomp's fakes call a function through a cast to another prototype (argument order, types, return type) to match GameCube code generation. On the ARM hard-float EABI the integer and float registers are assigned independently, so a cast call often reaches the right registers by luck. Three things break it:

1. LTO inlines through the cast and binds the arguments by position (a float lands in a pointer slot).
2. A struct by value (GXColor, Vec) is a pointer on PowerPC EABI but a register value (or float registers for Vec) on ARM.
3. The callee has another return type (void against a pointer) or another floating-point type (f32 against double).

Classes: (a) safe: same types in the same order, or only integer or pointer types of equal register size differ (s16/u16/s32, Vec*/f32*), or an extra or missing trailing integer argument the callee does not read, or an indirect call whose target the compiler cannot see. (b) unsafe on ARM or under LTO. (c) unsure. Every (b) and (c) is fixed under `TARGET_PORT` only; without it the original cast stays and the GameCube build is unchanged.

Counts, by call site: 102 casts compile under TARGET_PORT. 32 are class (b) in 7 groups (fixed here), 70 are class (a), 0 are class (c). 7 more cast lines are compiled only without TARGET_PORT (wrapped earlier, listed under "already handled"). lto3f8 fixed iconDispGx, intpl_sub, effUltraHammerEntry, spline_getvalue (himo.c), marioSetForceMove, windowDispGX_Waku_col (two forms), btlDispTexPlane and marioSetSplash; those are not in the table.

## Class (b), fixed in this branch

| file:line | function | cast type | real prototype | class | action |
|---|---|---|---|---|---|
| rels/kpa/src/kpa.c:709-780 (16 calls) | iconDispGx | `void (*)(f32, Vec*, s16, u16)` | `void iconDispGx(Vec*, s16, u16, f32)` | b: scale first, LTO binds the float to the Vec* slot | TARGET_PORT static inline `iconDispGxArgOrder` with the old order |
| rels/tst/src/unit/unit_yoshi.c:2625, 2636 | btlDispTexPlane | `void (*)(f32,f32,f32,f32,f32,u32,GXColor,s32)` | `btlDispTexPlane(u32, GXColor, s32, f32 x5)` | b: floats first (LTO position binding) | TARGET_PORT wrapper `btlDispTexPlaneArgOrder` |
| rels/mri/src/mri_puni.c:1595 | hitCheckFilter | `void* (*)(f32,f32,f32,void*,f32* x7,f32,f32,f32)` | `hitCheckFilter(HitFilterCallback, f32* x7, f32 x6)` | b: three floats land in the callback and pointer slots under LTO | TARGET_PORT wrapper `puniHitCheckStartFirst` |
| src/battle/battle_status_effect.c:793 | windowDispGX_Waku_col | `void (*)(u16, GXColor*, f32 x5)` | `(u16, GXColor, f32 x5)` | b: an address where r1 holds the 4-byte struct (wrong colour even without LTO) | TARGET_PORT direct call with `col0` by value |
| src/event/evt_map.c:231 | mapObjSetColor | `void (*)(const char*, GXColor)` | `mapObjSetColor(const char*, GXColor*)` | b: struct by value in r1 where a pointer is read | TARGET_PORT local GXColor, pass its address |
| src/motion/mot_hammer.c:819, 841, 864, 887 | cos | `double (*)(f32)` | `double cos(double)` | b: f32 in s0 where cos reads d0 | TARGET_PORT macro `cosFloatArg(x)` = `cos((double)(x))` |
| src/party/party_motion.c:469, 2051, 2785, 2874, 3453, 3817; src/party/party_move.c:1230 | partySearchHead | `void* / HitEntry* (*)(PartyEntry*, Vec*, f32*, f32)` | `void partySearchHead(PartyEntry*, Vec*, f32*, f32)` | b: the callers read the return value of a void function (undefined on ARM) | TARGET_PORT: partySearchHead returns its `hit` (party_hit.c, party_hit.h); callers call it directly through macro `partySearchHeadRet` |

## Already handled (cast compiled only without TARGET_PORT)

| file:line | function | real prototype | class |
|---|---|---|---|
| src/statuswindow.c:261 | iconDispGx (scale first) | `iconDispGx(Vec*, s16, u16, f32)` | b, wrapped |
| src/event/evt_win.c:1379 (ICONGX2) | iconDispGx (f32 third) | same | b, wrapped |
| src/window/win_party.c:486 | winKageGX | `(WindowWork*, GXColor, f32 x4)` | b, wrapped |
| src/window/win_main.c:1331 | FontDrawStringVecPitch | `(Vec, f32, const s8*)` | b, wrapped |
| src/battle/battle_seq_end.c:2212 | btlDispTexPlane | `(u32, GXColor, s32, f32 x5)` | b, wrapped |
| src/effect/eff_naniga.c:350 | iconGetTexObj | `(GXTexObj*, s32)` | a |
| src/driver/msgdrv.c:1351 | iconGetWidthHight | `(u16*, u16*, s32)` | a |

## Class (a), no action

| file:line | function | cast type | real prototype | note |
|---|---|---|---|---|
| src/battle/ac/ac_button_down.c:392, 397 | iconDispGx | `(Vec*, s32, s32, f32)` | `(Vec*, s16, u16, f32)` | int widths only |
| src/battle/ac/ac_gauge_timing2.c:41; sac_zubastar.c:1026 | iconDispGx | `(Vec*, s16, s32, f32)` | same | int widths only |
| src/event/evt_win.c:1373 (ICONGX) | iconDispGx | `(Vec*, u16, u16, f32)` | same | same order |
| src/battle/ac/ac_gauge_timing2.c:414, 415 | BattleACGetButtonIcon | `s32 (*)(s32, s32)` | `u16 (s32, s32)` | return width |
| src/battle/sac/sac_bakugame.c:42; src/battle/battle_audience.c:157 (4 uses) | BattleAudience_GetExist | `u8 (*)(s32)` | `BOOL (s32)` | |
| src/battle/battle_audience.c:4617 | psndSFX_vol | `(s32, s32)` | `(s32, u8)` | |
| src/battle/battle_menu_disp.c:305 | FontDrawStringCenterMtx | `(Mtx, const char*)` | `(Mtx, const s8*)` | |
| src/battle/battle_seq_command.c:1482, 1484 | BattleCommandDisplay_ChangePartySelectMenuSetup | `(BattleWork*, BOOL)` | same | |
| src/battle/battle_seq_command.c:615 | BtlUnit_GetData result | `void (*)(BattleCommand*, s32*)` | data pointer, indirect | target unseen by LTO |
| src/battle/battle_seq_command.c:2792 | btlataudGetMoveEventPtr | `EvtWord* (*)(s32)` | `(void)` | extra integer ignored |
| src/battle/sac/sac_genki.c:316, 360, 377, 385 | object_entry, object_get_num, weapon_entry | `(void)` | USER_FUNC(EventEntry*, BOOL), `void (void)` | the bodies read no argument; object_entry returns nothing and the caller ignores it |
| src/driver/animdrv.c:7145 | pose->dispCallback | `void (*)(void*, s32, Mtx*)` | data pointer, indirect | integer and pointer arguments only |
| src/effect/eff_funemizu.c:443 | GXPeekARGB | `void (*)()` with (s32, s32, u32*) | integer arguments | |
| src/effect/eff_mobj_broken.c:426 | rendermodeFunc | `void (*)(s32)` | `static void (s32)` | |
| src/error_handler.c:27-29 | N_systemErrorHandler | `void (*)(u16, OSContext*, ...)` | `(OSError, OSContext*, u32, u32)` | stored only; port os.c never calls the table |
| src/event/evt_batstage.c:29-77 (6 calls) | BattleStage{Set,Return}{Stg,Aud}Dark[Base] | `(u8, s32, s32)` / `(s32, s32)` | `(u8, s32, u8)` / `(s32, u8)` | |
| src/event/evt_ext.c:17-19; evt_nannpc.c:402, 403, 470, 473, 476, 786 | script data pointers | `void (*)(void)`, `void (*)(NanNPC*)` | indirect | |
| src/event/evt_mario.c:1000; src/mario/mario_hit.c:1920, 1924 | marioChgMot | `void/BOOL (*)(s32)` | `void (MarioMotion)` | result ignored |
| src/event/evt_msg.c:66, 458 | msgWindow_Entry | `(const char*, s32, s32)` | `(const char*, s32, u16)` | |
| src/event/evt_party.c:695 | partyChgPose | `void (*)()` with (PartyEntry*, s32) | `(PartyEntry*, const char*)` | pointer-sized |
| src/event/evt_snd.c:237 | psndENVOn | `(s32, s32)` | `(u32, const char*)` | 32-bit |
| src/event/evt_sub.c:2370, 2403 | spline_getvalue | `(f32*, f32, s32, Vec*, f32*, Vec*)` | `(Vec*, f32, s32, Vec*, f32*, Vec*)` | pointer types only |
| src/event/evt_window.c:24 (4 uses) | pouchGetSuperCoin, pouchGetStarPiece | `s32 (*)(void)` | same | |
| src/himo.c:99 | spline_maketable | `(s32, Vec*, f32*, f32*)` | `(s32, Vec*, f32*, Vec*)` | |
| src/manager/winmgr.c:782 | L_pouchEquipBadge | `u16 (*)(s32)` | `ItemType (s32)` | |
| src/mario/mario.c:1767 | N_dou10_yoko_yari3 | `HitEntry* (*)(f32*)` | `(void)` | extra pointer ignored |
| src/party/party_chuchu.c:183, 197 | effFukidashiEntry | `(s32,s32,s32,f32 x5,s32)` | `(s32,s32,NpcEntry*,f32 x5,s32)` | |
| src/party/party_chuchu.c:510; party_nokonoko.c:127 | partyWalkInit | `(PartyEntry*, s32)` | `(PartyEntry*)` | extra integer ignored |
| src/party/party_move.c:442, 854 | partyClearFootmark2 | `void (*)(void)` | same | |
| src/party/party_motion.c:293, 370, 3242, 3351, 3650 | partyChgMotSlitFloor | `void (*)(PartyEntry*)` | same | |
| src/sequence/seq_mapchange.c:200, 268, 596 | module prolog and epilog | `void (*)(void)` | same | |
| src/system.c:268 | intplGetValue custom mode | `f32 (*)(s32, s32, f32, f32)` | indirect through the mode value | target unseen by LTO |
| rels/tst/include/evt_init.h:11-13 | _unresolved (dbgDraw*) | `(s32)`, variadic with f32, `(s32,s32,GXColor,f32)` | `void _unresolved(void)` empty stub | nothing is read |
| rels/tst/src/glu/sweep.c:1168, 1244 | EdgeLeq, __gl_vertLeq | comparator casts | pointer-only | |

## K&R declarations and variadic calls

- K&R `()` declarations with arguments (tri1, tri2 in the eff_*_n64.c files, bomheiGetStatus, cloudGetStatus, mobjCheckExec, bomhei_use_cancel, cloudResetAt, the static script functions in sac_scissor.c and battle_audience_kinopio.c) take no float arguments: class (a). bomheiGetStatus and cloudGetStatus return u8 and are read as s32; ARM extends a u8 return, so this is safe.
- Variadic functions (romFontPrintGX, __assert2, sysDebugReport, fileAllocf, fileAsyncf, winFontSet*) are called through their real prototypes, so the compiler promotes the floats itself. The only variadic cast is `dbgDrawPrintf` in rels/tst, which calls an empty stub.
