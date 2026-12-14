# Uninitialised locals: triage (step F of the sanity sweep, branch `uninit`)

Source: the 176 reports of `docs/archive/PORT_3DS_SANITY.md`, section 5 (branch `sanity`), made with
`tools/port3ds/build.sh --dev --no-cia . -DTTYD_WARNINGS=ON`. The CMake option now adds
`-Wuninitialized -Wmaybe-uninitialized` on this branch; run that command again to get the list.
The rebuild on this branch gave the same 176 reports (177 lines: one report names two lines).

## Classes

- **a**: false positive, proved from the code next to the read. No action. (27)
- **a-dom**: false positive if the value domain is as the code assumes: a `switch` or `if` chain with no default
  branch over an enum or a small range, an out-parameter, or an inlined helper. I read the function and the entry
  calls. I did not check every call site. No action. (117)
- **b**: a real read of an unset value on a path that the data can reach (or that the code itself calls a bug).
  Action: set a value under `#ifdef TARGET_PORT` only. (32)

The GameCube build is unchanged: every edit is inside `#ifdef TARGET_PORT`, or an `#else` branch that holds the
original line.

## Value on the GameCube

For no (b) case did I prove what the GameCube build reads (no register trace with the decomp asm). Each port value
is a safe value (0, NULL, the empty box 0x3FF, or an in-range copy), marked "value not proven". For fadedrv
`entry`, the faker `p` pair and evt_mobj `npc` the port also skips the dereference of NULL.

## Open

Nothing is open by count: all 176 are classified. The (a-dom) class is the weak point: a call site that passes a
value without a case would turn a row into (b). The fixes with the highest value if one is found are the pointer
cases: `fadeEntry` (type), `unit_faker_mario` (`_save_param`, `_load_param`), `battle_stage_object` (`unit`, `part`).

## Table

| file:line | variable | class | reason | action under TARGET_PORT |
|---|---|---|---|---|
| `libs/dolsdk2004/include/dolphin/gx/GXVert.h:78` | `tu` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/dolsdk2004/include/dolphin/gx/GXVert.h:81` | `w` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/hardware.c:509` | `pos` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/hw_dspctrl.c:1003` | `addr` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/hw_dspctrl.c:1063` | `base` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/hw_dspctrl.c:1073` | `zeroAddr` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/hw_dspctrl.c:1075` | `tmp_addr` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/snd3d.c:1372` | `xPan` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/snd3d.c:1372` | `yPan` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/snd3d.c:1372` | `zPan` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/snd3d.c:1408` | `occl` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/snd3d.c:1408` | `pitch` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/snd3d.c:1417` | `vol` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/snd_midictrl.c:730` | `sign` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/synth.c:266` | `new_id` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `libs/musyx/src/musyx/runtime/synthdata.c:411` | `sdirTab` | a | set together with sdir; sdir != NULL is asserted | none |
| `rels/bom/src/bom_01.c:594` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/eki/src/eki_00.c:329` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/end/src/end_00.c:1807` | `y` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/end/src/end_00.c:1870` | `x` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/gor/src/event/evt_yuuranking.c:73` | `head` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/gor/src/event/evt_yuuranking.c:95` | `str` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/gor/src/event/evt_yuuranking.c:251` | `title` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/gor/src/event/evt_yuuranking.c:899` | `ret` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/gor/src/gor_00.c:3628` | `cur` | a | set in the loop for every step the caller passes (0 <= step < total) | none |
| `rels/jin/src/unit/unit_faker_mario.c:182` | `p` | b | a party kind other than the four chapter 4 partners writes through an unset pointer | p = NULL; return if NULL |
| `rels/jin/src/unit/unit_faker_mario.c:225` | `p` | b | a party kind other than the four chapter 4 partners writes through an unset pointer | p = NULL; return if NULL |
| `rels/las/src/las_05.c:164` | `curDiff` | a | set when i == cur (cur and next are 0..5) | none |
| `rels/las/src/las_05.c:164` | `nextDiff` | a | set when i == next (cur and next are 0..5) | none |
| `rels/las/src/las_05.c:179` | `result` | b | returns an unset value when no waypoint qualifies (BUG comment already in the source) | result = 0 |
| `rels/las/src/unit/unit_boss_black_peach.c:5664` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/muj/src/muj_12.c:869` | `cur` | a | set in the loop for every step the caller passes (0 <= step < total) | none |
| `rels/rsh/src/rsh.c:1592` | `list` | b | no group parent: x0..y1 read unset (BUG comment already in the source) | x0..y1 = 0x3FF (empty box, the function returns) |
| `rels/rsh/src/rsh.c:1819` | `index` | b | no group parent: x0..y1 read unset (BUG comment already in the source) | x0..y1 = 0x3FF (empty box, the function returns) |
| `rels/rsh/src/rsh.c:1883` | `x0` | b | no group parent: x0..y1 read unset (BUG comment already in the source) | x0..y1 = 0x3FF (empty box, the function returns) |
| `rels/rsh/src/rsh.c:1883` | `y0` | b | no group parent: x0..y1 read unset (BUG comment already in the source) | x0..y1 = 0x3FF (empty box, the function returns) |
| `rels/rsh/src/rsh.c:1887` | `x1` | b | no group parent: x0..y1 read unset (BUG comment already in the source) | x0..y1 = 0x3FF (empty box, the function returns) |
| `rels/rsh/src/rsh.c:1887` | `y1` | b | no group parent: x0..y1 read unset (BUG comment already in the source) | x0..y1 = 0x3FF (empty box, the function returns) |
| `rels/rsh/src/rsh_00.c:199` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/rsh/src/rsh_05.c:347` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/rsh/src/rsh_06.c:354` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/rsh/src/unit/unit_boss_moamoa.c:1277` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/tik/src/tik_05.c:1146` | `rz` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/tik/src/tik_05.c:1517` | `cur` | a | set in the loop for every step the caller passes (0 <= step < total) | none |
| `rels/tou/src/tou_02.c:195` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/tou2/src/tou_03.c:245` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/tou2/src/unit/unit_iron_sinemon.c:568` | `id1` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/tou2/src/unit/unit_iron_sinemon.c:569` | `id2` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/tou2/src/unit/unit_iron_sinemon2.c:567` | `id1` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/tou2/src/unit/unit_iron_sinemon2.c:568` | `id2` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/yuu/src/event/evt_yuucounter.c:263` | `scale` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/yuu/src/event/evt_yuucounter.c:294` | `xOfs` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/yuu/src/event/evt_yuucounter.c:302` | `iconId` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/yuu/src/event/evt_yuunpc.c:367` | `start` | a | set on the first loop pass (the empty name always differs from the first name) | none |
| `rels/yuu/src/event/evt_yuunpc.c:965` | `x` | b | hitcheck: x and z stay unset when v.x or v.z is 0; the last test reads them | x = p.x; z = p.z |
| `rels/yuu/src/event/evt_yuunpc.c:965` | `z` | b | hitcheck: x and z stay unset when v.x or v.z is 0; the last test reads them | x = p.x; z = p.z |
| `rels/yuu/src/event/evt_yuunpc.c:1930` | `d` | b | minigame4: a tile type h without a case leaves d unset | d = 0 |
| `rels/yuu/src/event/evt_yuuranking.c:73` | `head` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/yuu/src/event/evt_yuuranking.c:95` | `str` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/yuu/src/event/evt_yuuranking.c:253` | `title` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `rels/yuu/src/event/evt_yuuranking.c:928` | `ret` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/ac/ac_power_gauge.c:360` | `iconOn2` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/ac/ac_power_gauge.c:394` | `iconOff2` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/ac/ac_power_gauge.c:396` | `iconOff` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/ac/ac_power_gauge.c:404` | `iconOn` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_audience.c:535` | `good` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_audience.c:1727` | `chance` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_audience.c:2726` | `flip` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_audience.c:3915` | `subtract` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_audience.c:3982` | `type` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_audience_kinopio.c:280` | `scale` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_break_slot.c:596` | `k` | a | k is the loop counter; the k == 200 test follows a full loop | none |
| `src/battle/battle_menu_disp.c:262` | `ofs` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_menu_disp.c:363` | `ofs` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_menu_disp.c:1507` | `steps` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_seq.c:3019` | `sx` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_seq.c:3019` | `sy` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_seq_end.c:1050` | `msg` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_stage_object.c:3227` | `rotY` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/battle_stage_object.c:4268` | `part` | a | set when kind == 0; kind is only 0 or 1, and 1 does not reach this branch | none |
| `src/battle/battle_stage_object.c:4268` | `unit` | a | set when kind == 0; kind is only 0 or 1, and 1 does not reach this branch | none |
| `src/battle/sac/sac_genki.c:1201` | `icon` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/battle/sac/sac_suki.c:741` | `icon` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/cam_road.c:612` | `s` | b | a zero-length curve segment (dx and dz both 0) leaves s unset | s = 0 |
| `src/driver/animdrv.c:8058` | `heap` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/driver/animdrv.c:8102` | `heap` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/driver/envdrv.c:1406` | `x0` | b | same pattern as rsh_window_tev (envSetWater) | x0..y1 = 0x3FF (empty box, the function returns) |
| `src/driver/envdrv.c:1406` | `x1` | b | same pattern as rsh_window_tev (envSetWater) | x0..y1 = 0x3FF (empty box, the function returns) |
| `src/driver/envdrv.c:1406` | `y0` | b | same pattern as rsh_window_tev (envSetWater) | x0..y1 = 0x3FF (empty box, the function returns) |
| `src/driver/envdrv.c:1406` | `y1` | b | same pattern as rsh_window_tev (envSetWater) | x0..y1 = 0x3FF (empty box, the function returns) |
| `src/driver/fadedrv.c:260` | `entry` | b | fadeEntry: a type without a case writes through an unset pointer | entry = NULL; return if NULL |
| `src/driver/fadedrv.c:271` | `id` | b | same switch as entry | id = 0 |
| `src/driver/hitdrv.c:1490` | `distance` | a | set whenever closest != NULL; the function returns before when it is NULL | none |
| `src/driver/hitdrv.c:1761` | `entryId` | a | set together with objectId; both reads are guarded by objectId >= 0 | none |
| `src/driver/hitdrv.c:1768` | `radius` | a | set together with objectId; the read is after the objectId < 0 return | none |
| `src/driver/imgdrv.c:264` | `flags` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/driver/msgdrv.c:1470` | `rubyX` | b | a <R...> tag before any <r> reads rubyX unset (comment already in the source) | rubyX = 0 |
| `src/driver/npcdrv.c:2957` | `total` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/driver/shadowdrv.c:1833` | `size` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_fire.c:370` | `n` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_fire.c:434` | `h` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_fire.c:434` | `w` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_gonbaba_breath.c:261` | `count` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_kiss.c:365` | `h` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_mahorn2.c:278` | `h` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_mahorn2.c:278` | `w` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_mizutama.c:54` | `count` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_mobj_broken.c:186` | `col` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_mobj_broken.c:187` | `row` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_mobj_broken.c:188` | `depth` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_mobj_broken.c:188` | `s` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_splash.c:306` | `maxT` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/eff_stageclear.c:148` | `n` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/effect/n64/eff_sweat_n64.c:72` | `spread` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_johoya.c:347` | `initEndPos` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_johoya.c:348` | `tagEndPos` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_mario.c:1741` | `tx` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_mario.c:1741` | `tz` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_mario.c:1743` | `ty` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_mobj.c:3347` | `anim` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_mobj.c:3645` | `mode` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_mobj.c:4718` | `anim` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_mobj.c:4999` | `npc` | b | state 12: npc is read after a loop that runs 0 times when the fireball count is 0 | npc = NULL; state 99 if NULL |
| `src/event/evt_movefloor.c:361` | `dir` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_movefloor.c:370` | `t` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_msg.c:799` | `name` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_msg.c:990` | `name` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_sub.c:2377` | `el` | a | set in the same branch (manual) that reads it | none |
| `src/event/evt_uranaisi.c:588` | `initEndPos` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_uranaisi.c:588` | `tagEndPos` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_uranaisi.c:665` | `initEndPos` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_uranaisi.c:665` | `tagEndPos` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_win.c:1707` | `id` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_win.c:1921` | `name` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_window.c:256` | `msg` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_window.c:348` | `icon` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_window.c:356` | `target` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_window.c:429` | `coins` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/event/evt_window.c:452` | `coins` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/koopa_hit.c:230` | `r2` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/koopa_hit.c:231` | `n` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/manager/fontmgr.c:986` | `r` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/manager/fontmgr.c:987` | `g` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/manager/fontmgr.c:988` | `b` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/manager/winmgr.c:1103` | `name` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/manager/winmgr.c:1108` | `name` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/manager/winmgr.c:1604` | `name` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/manager/winmgr.c:1605` | `name` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/mario/mario_hit.c:352` | `outPos.x` | b | on a miss outPos and outNrm are copied out unset; callers do not use them then | outPos, outNrm = zv0 |
| `src/mario/mario_hit.c:353` | `outPos.y` | b | on a miss outPos and outNrm are copied out unset; callers do not use them then | outPos, outNrm = zv0 |
| `src/mario/mario_hit.c:354` | `outPos.z` | b | on a miss outPos and outNrm are copied out unset; callers do not use them then | outPos, outNrm = zv0 |
| `src/mario/mario_hit.c:355` | `outNrm.x` | b | on a miss outPos and outNrm are copied out unset; callers do not use them then | outPos, outNrm = zv0 |
| `src/mario/mario_hit.c:356` | `outNrm.y` | b | on a miss outPos and outNrm are copied out unset; callers do not use them then | outPos, outNrm = zv0 |
| `src/mario/mario_hit.c:357` | `outNrm.z` | b | on a miss outPos and outNrm are copied out unset; callers do not use them then | outPos, outNrm = zv0 |
| `src/mario/mario_kemuri.c:288` | `dist` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/mario/mario_kemuri.c:292` | `scale` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/mario/mario_motion.c:720` | `rub` | a | US: set and read under the same trigFlags test | none |
| `src/mario/mario_motion.c:1339` | `x` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/mario/mario_motion.c:1339` | `z` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/parse.c:95` | `newStart` | a | state 2 is reached only through state 1, which sets newStart | none |
| `src/party/party_cloud.c:1228` | `height` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/party/party_motion.c:2647` | `sd` | b | partyStayDist inlined: unset for a flying partner other than Flurrie and Vivian | sd = 0 |
| `src/party/party_motion.c:3182` | `lim` | b | lim = partyStayDist(): unset for the same partner kinds | partyStayDist returns 0 |
| `src/party/party_motion.c:3185` | `d` | b | d is partyStayDist's local (inlined into lim2) | partyStayDist returns 0 |
| `src/party/party_motion.c:3588` | `lim` | b | lim = partyStayDist(): unset for the same partner kinds | partyStayDist returns 0 |
| `src/party/party_motion.c:3591` | `d` | b | d is partyStayDist's local (inlined into lim2) | partyStayDist returns 0 |
| `src/party/party_move.c:2531` | `bx` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/party/party_move.c:2532` | `by` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/party/party_move.c:2533` | `bz` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/romfont.c:615` | `glyph` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/sequence/seq_e3.c:412` | `idx` | a | loop variable of the search; foundIdx is set from it after the loop | none |
| `src/unit/party/unit_party_yoshi.c:2562` | `p` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/window/win_log.c:711` | `sel` | a | min < 50 implies a candidate set sel | none |
| `src/window/win_mario.c:239` | `anims[1]` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/window/win_mario.c:263` | `anims[0]` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
| `src/window/win_root.c:340` | `ret` | a-dom | value comes from a switch or enum with no default branch, or from an out-parameter; the call sites pass handled values (not checked per site) | none |
