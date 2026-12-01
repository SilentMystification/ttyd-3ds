/* Battle test hook, shared by the 3DS port and the GameCube debug DOL (C89).
 *
 * btlauto=perfect|fail  runs battles unattended:
 *   - while the command menu is up (BATTLE_DISP_FLAG_COMMAND_MENU) and no
 *     action command runs, it presses the keys of the current turn's entry in
 *     btlmoves (default: A, which takes the menu's default: the first action,
 *     its first move, the first target), one key every btlstep=N frames
 *     (default 10, held 2 frames);
 *   - perfect: Mario's side carries the Auto Command badge (the game's own
 *     debug badge: every action command and guard succeeds, guards are
 *     Superguards where the move allows them);
 *   - fail: the badge is taken away and no key is pressed while an action
 *     command or an enemy's move runs, so every command fails;
 *   - during the end of the battle (star points, a level-up) and while a
 *     message window waits (a boss or a tutorial talking) it presses A.
 * btlmoves=<turn>,<turn>,...  one entry per command menu opening: a
 *   "."-separated key list (a b x y l r z start up down left right, and
 *   su sd sl sr: the control stick, which the command menu reads; w: no key
 *   for one step, while a menu opens), for example "w.w.sr.a.a" (the next
 *   action of the wheel, then its first move and target; sd moves down a
 *   list). After the list, A only.
 * Logs "btlauto: turn T unit U menu", the moves and "btlauto: action command
 * ... result R".
 *
 * With btlauto on, each move a unit starts is logged once as "btlmove: unit U
 * <kind name> weapon <address>" (the hooks in btlevtcmd_WeaponAftereffect and
 * btlevtcmd_PayWeaponCost; tools/port3ds/ttest.py names the weapon from the
 * ELF's symbols).
 * btlforce=1 (with btlauto): every enemy move, not only the ones its AI draws
 * most:
 *   - the first btlforcedraws=N (default 1) random draws of each enemy action
 *     (evt_sub_random, btlevtcmd_GetRandomValue, btlevtcmd_DrawLots) are
 *     replaced by a sweep that counts per enemy kind: the k-th action of a
 *     kind draws 0, then the top value, then 1/2, 1/4, 3/4, 1/8 ... of the
 *     range (DrawLots: its k-th lot of non-zero weight). The generator still
 *     advances as without the switch;
 *   - enemies get at least 99 HP and are refilled while they do not act, so
 *     the battle lasts; Mario's side is refilled (HP, FP) every frame;
 *   - at the first command menu of battle turn btlturns=N + 1 (default 6) the
 *     battle is ended (BATTLE_SEQ_END).
 * An AI that chooses by state (HP, a partner alive, a status) instead of a
 * draw keeps its own choice.
 */
#include <dolphin/pad.h>
#include <stdio.h>
#include <string.h>

#include "battle/battle.h"
#include "battle/battle_ac.h"
#include "battle/battle_unit.h"
#include "driver/seqdrv.h"
#include "driver/windowdrv.h"
#include "mario/mariost.h"
#include "test_mode.h"
#ifdef TARGET_PORT
#include "port3ds/btltest.h"
#endif

#define MOVES_MAX 32
#define KEYS_MAX 12

static int s_state = -1; /* -1 unread, 0 off, 1 perfect, 2 fail */
static char s_moves[MOVES_MAX][KEYS_MAX];
static int s_moves_len[MOVES_MAX];
static int s_moves_n, s_turn;
static int s_step = 10;
static int s_menu_was_up;
static u32 s_menu_frame;
static int s_ac_was_on;

/* ---- btlforce and the move log (hooks in src/, TARGET_PORT) ---- */
int tst_btl_hooks;
static int s_force;
static int s_force_draws = 1;
static int s_force_turns = 6;
static int s_act_serial;     /* enemy actions started (seen by the frame hook) */
static int s_act_was_on;
static int s_hook_serial = -1, s_hook_unit = -1, s_draws, s_sweep;
static u16 s_kind_actions[256];
static const void* s_last_weapon;
static s32 s_last_weapon_unit = -1;

#define SEQ_MOVE_ACT 0x5000009 /* battle_seq.c: the acting unit's move runs */

/* The acting enemy whose draw this is, or NULL: no forcing. */
static BattleUnit* force_actor(s32 unitId) {
    BattleWork* wp = _battleWorkPointer;
    BattleUnit* u;
    if (!s_force || wp == NULL || unitId < 0 || unitId != wp->activeUnitId) {
        return NULL;
    }
    if (BattleGetSeq(wp, SEQ_MOVE) != SEQ_MOVE_ACT) {
        return NULL;
    }
    u = BattleGetUnitPtr(wp, unitId);
    return (u != NULL && u->alliance == 1) ? u : NULL;
}

/* The sweep index of this draw, or -1 when the draw is the game's own. */
static int force_step(s32 unitId) {
    BattleUnit* u = force_actor(unitId);
    if (u == NULL) {
        return -1;
    }
    if (s_hook_serial != s_act_serial || s_hook_unit != unitId) {
        s_hook_serial = s_act_serial;
        s_hook_unit = unitId;
        s_draws = 0;
        s_sweep = s_kind_actions[(u32)u->currentKind & 255]++;
    }
    if (s_draws >= s_force_draws) {
        return -1;
    }
    s_draws++;
    return s_sweep;
}

s32 tst_btl_rand(s32 unitId, s32 range, s32 value) {
    int k = force_step(unitId);
    s32 v;
    u32 j, num, den;
    if (k < 0 || range <= 1) {
        return value;
    }
    if (k == 0) {
        v = 0;
    } else if (k == 1) {
        v = range - 1;
    } else {
        /* van der Corput: 1/2, 1/4, 3/4, 1/8, 5/8, 3/8, 7/8, ... */
        j = (u32)(k - 1) & 0xFFFF;
        num = 0;
        den = 1;
        while (j != 0) {
            num = num * 2 + (j & 1);
            den *= 2;
            j >>= 1;
        }
        v = (s32)((u32)range * num / den);
    }
    tst_log("btlforce: unit %ld draw %ld of %ld (game %ld, sweep %d)", (long)unitId, (long)v, (long)range, (long)value,
            k);
    return v;
}

s32 tst_btl_lots(s32 unitId, const s32* weights, s32 count, s32 ceiling) {
    int k = force_step(unitId);
    s32 i, n = 0, sum = 0, pick;
    if (k < 0) {
        return ceiling;
    }
    for (i = 0; i < count; i++) {
        if (weights[i] > 0) {
            n++;
        }
    }
    if (n == 0) {
        return ceiling;
    }
    pick = k % n;
    for (i = 0; i < count; i++) {
        if (weights[i] > 0) {
            if (pick == 0) {
                break;
            }
            pick--;
        }
        sum += weights[i];
    }
    tst_log("btlforce: unit %ld lot %ld of %ld (sweep %d)", (long)unitId, (long)i, (long)count, k);
    return sum;
}

void tst_btl_weapon(s32 unitId, const void* weapon) {
    BattleWork* wp = _battleWorkPointer;
    BattleUnit* u;
    if (weapon == NULL || wp == NULL || (weapon == s_last_weapon && unitId == s_last_weapon_unit)) {
        return;
    }
    s_last_weapon = weapon;
    s_last_weapon_unit = unitId;
    u = BattleGetUnitPtr(wp, unitId);
    tst_log("btlmove: unit %ld %s alliance %d weapon %08lx", (long)unitId,
            (u != NULL && u->kindParams != NULL && u->kindParams->name != NULL) ? u->kindParams->name : "?",
            u != NULL ? (int)u->alliance : -1, (unsigned long)weapon);
}

/* btlforce, once per battle frame: the action count, the HP refills and the end. */
static void force_frame(BattleWork* wp, int menu_opened, u32 frame) {
    int i, act_on;
    BattleUnit* active = wp->activeUnitId >= 0 ? BattleGetUnitPtr(wp, wp->activeUnitId) : NULL;
    act_on = BattleGetSeq(wp, SEQ_MOVE) == SEQ_MOVE_ACT && active != NULL;
    if (act_on && !s_act_was_on) {
        s_act_serial++;
        s_last_weapon = NULL;
        if (active->alliance == 1) {
            tst_log("btlforce: enemy action %d: unit %ld %s, %u of its kind so far", s_act_serial,
                    (long)wp->activeUnitId, active->kindParams != NULL ? active->kindParams->name : "?",
                    (unsigned)s_kind_actions[(u32)active->currentKind & 255]);
        }
    }
    s_act_was_on = act_on;
    for (i = 0; i < BATTLE_UNIT_MAX; i++) {
        BattleUnit* u = wp->units[i];
        if (u == NULL || u == active) {
            continue;
        }
        if (u->alliance == 1 && u->currentHp > 0) {
            if (u->maxHp < 99) {
                u->maxHp = 99;
            }
            u->currentHp = u->maxHp;
        } else if (u->alliance == 0 && u->currentHp > 0) {
            u->currentHp = u->maxHp;
            u->currentFp = u->maxFp;
        }
    }
    if (menu_opened && wp->turnCount > s_force_turns && !(wp->flags & BATTLE_SEQ_END)) {
        tst_log("btlforce: battle turn %d: ending the battle at frame %lu", (int)wp->turnCount, (unsigned long)frame);
        wp->flags |= BATTLE_SEQ_END;
    }
}

static u32 key_bit(const char* k, int n) {
    static const struct {
        const char* name;
        u32 bit;
    } keys[] = {
        {"a", PAD_BUTTON_A},         {"b", PAD_BUTTON_B},         {"x", PAD_BUTTON_X},
        {"y", PAD_BUTTON_Y},         {"l", PAD_TRIGGER_L},        {"r", PAD_TRIGGER_R},
        {"z", PAD_TRIGGER_Z},        {"start", PAD_BUTTON_START}, {"up", PAD_BUTTON_UP},
        {"down", PAD_BUTTON_DOWN},   {"left", PAD_BUTTON_LEFT},   {"right", PAD_BUTTON_RIGHT},
        {"su", TST_STICK_UP},        {"sd", TST_STICK_DOWN},      {"sl", TST_STICK_LEFT},
        {"sr", TST_STICK_RIGHT},     {"w", 0},
    };
    u32 i;
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if ((int)strlen(keys[i].name) == n && strncmp(keys[i].name, k, n) == 0) {
            return keys[i].bit;
        }
    }
    tst_log("btlauto: unknown key %.*s", n, k);
    return 0;
}

static void read_switches(void) {
    char v[16];
    char text[256];
    char* p;
    s_state = 0;
    if (!tst_sw_value("btlauto", v, sizeof(v))) {
        return;
    }
    s_state = strcmp(v, "fail") == 0 ? 2 : 1;
    tst_btl_hooks = 1;
    s_force = tst_sw_int("btlforce", 0);
    s_force_draws = tst_sw_int("btlforcedraws", 1);
    s_force_turns = tst_sw_int("btlturns", 6);
    if (s_force) {
        tst_log("btlforce: on, %d forced draws per enemy action, battles end after turn %d", s_force_draws,
                s_force_turns);
    }
    s_step = tst_sw_int("btlstep", 10);
    if (s_step < 3) {
        s_step = 3;
    }
    if (tst_sw_value("btlmoves", text, sizeof(text))) {
        p = text;
        while (*p != '\0' && s_moves_n < MOVES_MAX) {
            int n = 0;
            while (*p != '\0' && *p != ',') {
                const char* k = p;
                while (*p != '\0' && *p != ',' && *p != '.') {
                    p++;
                }
                if (p > k && n < KEYS_MAX) {
                    /* stored as the bit number + 1 (0: no key) */
                    u32 bit = key_bit(k, (int)(p - k));
                    int b;
                    s_moves[s_moves_n][n] = 0;
                    for (b = 0; b < 20; b++) {
                        if (bit == (1u << b)) {
                            s_moves[s_moves_n][n] = (char)(b + 1);
                        }
                    }
                    n++;
                }
                if (*p == '.') {
                    p++;
                }
            }
            s_moves_len[s_moves_n++] = n;
            if (*p == ',') {
                p++;
            }
        }
    }
    tst_log("btlauto: %s, %d turn entries, a key every %d frames", s_state == 1 ? "perfect" : "fail", s_moves_n, s_step);
}

/* A message window that has printed its page and waits for A (windowdrv's
 * 7 slots, msgdrv's window states). */
static int message_waiting(u32 frame) {
    static u32 s_logged;
    int i;
    for (i = 0; i < 7; i++) {
        WindowEntry* w = windowGetPointer(i);
        u16 state = *(u16*)w->state;
        /* msgdrv's state 3: the page is out, waiting for A (or B); state 2: printed, not printing */
        if ((w->flags & WINDOW_FLAG_USED) && (state == 3 || (state == 2 && !(w->flags & WINDOW_FLAG_PRINTING)))) {
            if (frame > s_logged + 600) {
                s_logged = frame;
                tst_log("btlauto: message window %d waits (flags %x type %ld) at frame %lu", i, (unsigned)w->flags,
                        (long)w->type, (unsigned long)frame);
            }
            return 1;
        }
    }
    return 0;
}

/* The key to press now in this menu opening, or 0. */
static u32 menu_key(u32 frame) {
    u32 since = frame - s_menu_frame;
    int i;
    if (since < (u32)s_step || since % (u32)s_step >= 2) {
        return 0;
    }
    i = (int)(since / (u32)s_step) - 1;
    if (s_turn - 1 < s_moves_n && s_turn >= 1) {
        int t = s_turn - 1;
        if (i < s_moves_len[t]) {
            int b = s_moves[t][i];
            return b > 0 ? 1u << (b - 1) : 0;
        }
    }
    return PAD_BUTTON_A;
}

void tst_battle_frame(u32 frame) {
    BattleWork* wp;
    int menu_up, ac_on, i;
    u32 keys = 0;

    if (s_state < 0) {
        read_switches();
    }
    if (s_state <= 0) {
        return;
    }
    wp = _battleWorkPointer;
    if (seqGetSeq() != SEQ_BATTLE || wp == NULL || !gp->inBattle) {
        s_menu_was_up = 0;
        s_ac_was_on = 0;
        s_act_was_on = 0;
        tst_set_keys(0);
        return;
    }
    for (i = 0; i < BATTLE_UNIT_MAX; i++) {
        BattleUnit* u = wp->units[i];
        if (u != NULL && u->alliance == 0) {
            u->badgesEquipped.AutoCommand = s_state == 1 ? 1 : 0;
        }
    }
    menu_up = (wp->dispFlags & BATTLE_DISP_FLAG_COMMAND_MENU) != 0;
    ac_on = wp->actionCommands.maincb != NULL;
    if (menu_up && !s_menu_was_up) {
        s_turn++;
        s_menu_frame = frame;
        tst_log("btlauto: turn %d (battle turn %d) unit %ld menu at frame %lu", s_turn, (int)wp->turnCount,
                (long)wp->activeUnitId, (unsigned long)frame);
    }
    if (s_force) {
        force_frame(wp, menu_up && !s_menu_was_up, frame);
    }
    s_menu_was_up = menu_up;
    if (ac_on && !s_ac_was_on) {
        tst_log("btlauto: action command starts at frame %lu", (unsigned long)frame);
    } else if (!ac_on && s_ac_was_on) {
        tst_log("btlauto: action command ends at frame %lu, result %ld", (unsigned long)frame,
                (long)BattleActionCommandResult(wp));
    }
    s_ac_was_on = ac_on;
    if (!menu_up && frame % 600 == 0) {
        /* what a battle that stops moving waits for */
        char wins[7 * 12 + 1];
        int n = 0;
        for (i = 0; i < 7; i++) {
            WindowEntry* w = windowGetPointer(i);
            n += sprintf(wins + n, " %x/%x", (unsigned)w->flags, (unsigned)*(u16*)w->state);
        }
        tst_log("btlauto: frame %lu unit %ld ac %d acstate %ld windows%s", (unsigned long)frame, (long)wp->activeUnitId,
                ac_on, (long)wp->actionCommands.acState, wins);
    }
    if (menu_up && !ac_on) {
        keys = menu_key(frame);
    } else if (((!ac_on && wp->seqEndWork != NULL) || message_waiting(frame)) && frame % 10 < 2) {
        /* a waiting message window takes A even while a guard command is armed */
        keys = PAD_BUTTON_A;
    }
    tst_set_keys(keys);
}
