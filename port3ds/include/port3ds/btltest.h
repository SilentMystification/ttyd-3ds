/* Battle test hooks in the game's battle code (TARGET_PORT only; port3ds/game/test_battle.c).
 *
 * tst_btl_hooks is 0 unless the test switch btlauto is on (Debug mode): then every hook below is a
 * load and a branch. With btlauto, the game logs each enemy move (tst_btl_weapon). With btlforce=1 too,
 * the first draws of each enemy action (evt_sub_random, btlevtcmd_GetRandomValue, btlevtcmd_DrawLots)
 * are replaced so that, over the actions of one enemy kind, each choice of its AI comes up
 * (docs/PORT_3DS_TESTING.md, "Test procedures"). The random generator still advances as without it.
 */
#ifndef PORT3DS_BTLTEST_H
#define PORT3DS_BTLTEST_H

#include <dolphin/types.h>

extern int tst_btl_hooks;
/* value: the game's draw in [0, range); returns the value to use */
s32 tst_btl_rand(s32 unitId, s32 range, s32 value);
/* ceiling: the game's draw in [0, sum of weights); returns the draw to use */
s32 tst_btl_lots(s32 unitId, const s32* weights, s32 count, s32 ceiling);
/* a move of unit unitId starts with this weapon (btlevtcmd_WeaponAftereffect, btlevtcmd_PayWeaponCost) */
void tst_btl_weapon(s32 unitId, const void* weapon);

#endif
