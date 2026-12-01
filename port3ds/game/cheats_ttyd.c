/* TTYD's cheats (the Cheats page of the options menu, options_ttyd.c). Ported from the Paper Mario 3DS port's
 * Cheats tab. Nothing here runs unless the player turns a cheat on or runs an action:
 *
 *  - Switches (keys cheat_*, stored in sdmc:/3ds/ttyd/cheats.txt, never in options.txt or the memory card save;
 *    all default off): Infinite HP, Infinite FP, Infinite star power, No battles, Speed x2, Perfect action
 *    commands, Moon jump. port_cheats_frame runs once per game frame (vi.c frame hooks, after the game's own step).
 *  - Actions (one-shot edits of the pouch, A and then A again for the larger ones): coins, max HP / FP / BP, star
 *    power, boots, hammer, partners, badges, key items, items, spawn item, position, end battle. An action
 *    changes the running game's pouch like play does: the game saves it only if the player saves afterwards.
 *
 * The hooks use the game's own debug and badge paths where it has them: No battles sets the game's dbg_battleskip
 * (npcdrv.c); Perfect action commands gives the battle units the Auto Command effect (badgesEquipped.AutoCommand);
 * Speed x2 is a one-line scale in marioGetWalkSpd / marioGetDashSpd (src/motion/mot_walk.c, TARGET_PORT). */
#include <stdio.h>
#include <string.h>

#include <dolphin/pad.h>

#include "battle/battle.h"
#include "battle/battle_unit.h"
#include "data/mapdata.h"
#include "driver/itemdrv.h"
#include "driver/seqdrv.h"
#include "mario/mario.h"
#include "mario/mario_party.h"
#include "mario/mario_pouch.h"
#include "mario/mariost.h"
#include "plat/hud.h"
#include "plat/options.h"
#include "plat/plat.h"

extern BOOL dbg_battleskip; /* src/driver/npcdrv.c: 1 = a touched enemy starts no battle */
extern WorldData world_data; /* src/data/mapdata.c */
void port_cheats_init_maps(void);
int port_cheat_option(const char* key, int32_t value);
void port_cheats_frame(void);
f32 port_cheat_speed_scale(void);
f32 marioGetWalkSpd(void); /* src/motion/mot_walk.c */

enum { CH_HP, CH_FP, CH_SP, CH_NOBATTLE, CH_SPEED, CH_ACTION, CH_MOON, CH_N };
static const char* const k_key[CH_N] = {"cheat_hp",    "cheat_fp",     "cheat_sp",  "cheat_nobattle",
                                        "cheat_speed", "cheat_action", "cheat_moon"};
static const char* const k_name[CH_N] = {"Infinite HP",   "Infinite FP",           "Infinite star power", "No battles",
                                         "Speed x2",      "Perfect action commands", "Moon jump"};
static unsigned s_on;         /* bit CH_x: the switch is on */
static unsigned s_seen;       /* bits already logged as active */
static int s_ac_applied;      /* Auto Command was forced on the battle units: undo it when the switch goes off */
static int s_item = 0;        /* cheat_item: the item for Fill items and Spawn item */

/* The choices of cheat_item (the same order as k_item_ids). */
const char* const port_cheat_item_names[] = {"Mushroom",     "Super Shroom", "Ultra Shroom", "Life Shroom", "Thunder Rage",
                                             "Shooting Star", "Fire Flower", "Courage Meal", NULL};
static const s32 k_item_ids[] = {ITEM_MUSHROOM,      ITEM_SUPER_SHROOM, ITEM_ULTRA_SHROOM, ITEM_LIFE_SHROOM,
                                 ITEM_THUNDER_RAGE,  ITEM_SHOOTING_STAR, ITEM_FIRE_FLOWER, ITEM_COURAGE_MEAL};

/* Options menu on_change (also called once per key at start-up with the stored value). 1 when the key is a cheat key. */
int port_cheat_option(const char* key, int32_t value) {
    if (strncmp(key, "cheat_", 6) != 0) {
        return 0;
    }
    if (strcmp(key, "cheat_item") == 0) {
        s_item = value;
        return 1;
    }
    for (int k = 0; k < CH_N; k++) {
        if (strcmp(key, k_key[k]) != 0) {
            continue;
        }
        unsigned bit = 1u << k;
        if (((s_on & bit) != 0) != (value != 0)) {
            plat_log(PLAT_LOG_INFO, "cheat: %s %s", k_name[k], value ? "on" : "off");
        }
        if (value) {
            s_on |= bit;
        } else {
            s_on &= ~bit;
            s_seen &= ~bit;
        }
        if (k == CH_NOBATTLE) {
            dbg_battleskip = value ? 1 : 0;
        }
        return 1;
    }
    return 1;
}

/* marioGetWalkSpd / marioGetDashSpd (src/motion/mot_walk.c, TARGET_PORT): the factor on both. */
f32 port_cheat_speed_scale(void) { return (s_on & (1u << CH_SPEED)) ? 2.0f : 1.0f; }

/* The warp rows of the options menu's Debug tab (plat/menu.c) take their maps from the game: every map of the
 * world table except the test and stage-set areas, which have no scripts. */
#define MAP_MAX 400
static const char* s_maps[MAP_MAX];
void port_cheats_init_maps(void) {
    int n = 0;
    for (int a = 0; a < 64 && world_data.areas[a] != NULL; a++) {
        const AreaData* area = world_data.areas[a];
        if (strcmp(area->areaName, "tst") == 0 || strcmp(area->areaName, "bti") == 0 || strcmp(area->areaName, "stg") == 0) {
            continue;
        }
        for (int m = 0; area->maps[m] != NULL && n < MAP_MAX; m++) {
            s_maps[n++] = area->maps[m]->mapName;
        }
    }
    plat_set_map_list(s_maps, n);
}

static int in_battle(void) { return seqGetSeq() == SEQ_BATTLE && _battleWorkPointer != NULL && gp->inBattle; }
static int in_field(void) { return gp != NULL && seqGetSeq() == SEQ_GAME && !gp->inBattle; }

/* Auto Command is the count of the badge on the unit (battle.c). With the cheat: at least 1. Off: the badge count. */
static void auto_command(BattleUnit* u, int force) {
    if (u == NULL) {
        return;
    }
    int real = pouchEquipCheckBadge(ITEM_AUTO_COMMAND_BADGE);
    u->badgesEquipped.AutoCommand = (u8)(force && real < 1 ? 1 : real);
}

static void battle_frame(BattleWork* wp) {
    BattleUnit* mario = BattleGetMarioPtr(wp);
    BattleUnit* party = BattleGetPartyPtr(wp);
    if (mario == NULL) {
        return;
    }
    if ((s_on & (1u << CH_HP)) && mario->currentHp != mario->maxHp) {
        plat_log(PLAT_LOG_INFO, "cheat: infinite HP refill (battle) %d -> %d", (int)mario->currentHp, (int)mario->maxHp);
        mario->currentHp = mario->maxHp;
    }
    if ((s_on & (1u << CH_HP)) && party != NULL) {
        party->currentHp = party->maxHp;
    }
    if ((s_on & (1u << CH_FP)) && mario->currentFp != mario->maxFp) {
        plat_log(PLAT_LOG_INFO, "cheat: infinite FP refill (battle) %d -> %d", (int)mario->currentFp, (int)mario->maxFp);
        mario->currentFp = mario->maxFp;
    }
    if (s_on & (1u << CH_ACTION)) {
        if (!s_ac_applied) {
            plat_log(PLAT_LOG_INFO, "cheat: Auto Command on the battle units (Mario had %d)",
                     (int)mario->badgesEquipped.AutoCommand);
        }
        auto_command(mario, 1);
        auto_command(party, 1);
        s_ac_applied = 1;
    } else if (s_ac_applied) {
        auto_command(mario, 0);
        auto_command(party, 0);
        s_ac_applied = 0;
    }
}

static void field_frame(void) {
    PouchData* p = pouchGetPtr();
    if (s_on & (1u << CH_HP)) {
        if (p->currentHP != p->maximumHP) {
            plat_log(PLAT_LOG_INFO, "cheat: infinite HP refill %d -> %d", (int)p->currentHP, (int)p->maximumHP);
        }
        p->currentHP = p->maximumHP;
        for (int i = 1; i < 8; i++) {
            p->partyData[i].currentHP = p->partyData[i].maximumHP;
        }
    }
    if (s_on & (1u << CH_FP)) {
        if (p->currentFP != p->maximumFP) {
            plat_log(PLAT_LOG_INFO, "cheat: infinite FP refill %d -> %d", (int)p->currentFP, (int)p->maximumFP);
        }
        p->currentFP = p->maximumFP;
    }
    if (s_on & (1u << CH_MOON)) {
        MarioWork* m = marioGetPtr();
        /* Hold A in the rise of a jump: the climb keeps its speed (marioJump, src/mario/mario_motion.c, adds the
         * speed and lets the jump curve decay it). Letting go ends the rise through the game's own cut-off. */
        if ((m->flags & MARIO_FLAG_IS_JUMPING) && m->currMotionId == MARIO_MOTION_JUMP && m->currSubMotionId >= 10 &&
            (m->buttonHold & PAD_BUTTON_A)) {
            if (m->jumpVelocityY < 3.0f) {
                m->jumpVelocityY = 3.0f;
            }
            m->jumpAccelerationY = 0.0f;
            m->jumpJerkY = 0.0f;
            m->jumpSnapY = 0.0f;
            if ((m->airTimer % 10) == 0) {
                plat_log(PLAT_LOG_INFO, "cheat: moon jump air %d y %.1f", (int)m->airTimer, m->position.y);
            }
        }
    }
}

/* Once per game frame, after the game's step (port3ds/game/vi.c frame_hooks). Nothing to do with every cheat off. */
void port_cheats_frame(void) {
    if (s_on == 0 && !s_ac_applied) {
        return;
    }
    if (gp == NULL || pouchGetPtr() == NULL) { /* the pouch exists once the game has started a file */
        return;
    }
    if (s_on & (1u << CH_NOBATTLE)) {
        dbg_battleskip = 1;
    }
    if (s_on & (1u << CH_SP)) {
        if (pouchGetAP() != pouchGetMaxAP()) {
            plat_log(PLAT_LOG_INFO, "cheat: infinite star power refill %d -> %d", (int)pouchGetAP(), (int)pouchGetMaxAP());
        }
        pouchSetAP(pouchGetMaxAP());
    }
    if (in_battle()) {
        battle_frame(_battleWorkPointer);
    } else if (in_field()) {
        field_frame();
    }
    if (s_on & ~s_seen) {
        for (int k = 0; k < CH_N; k++) {
            if ((s_on & ~s_seen) & (1u << k)) {
                PouchData* p = pouchGetPtr();
                plat_log(PLAT_LOG_INFO, "cheat: %s active (hp %d/%d fp %d/%d sp %d/%d, walk speed %.2f, battleskip %d)", k_name[k],
                         (int)p->currentHP, (int)p->maximumHP, (int)p->currentFP, (int)p->maximumFP, (int)p->currentSP,
                         (int)p->maximumSP, (double)marioGetWalkSpd(), (int)dbg_battleskip);
            }
        }
        s_seen = s_on;
    }
}

/* ---- Actions (PlatOptItem.action: confirm 0 = the first A, 1 = the second A; return 1 to ask for the second A) ---- */

#define NEED_FIELD(note, n) \
    do { \
        if (!in_field()) { \
            snprintf(note, (size_t)(n), "Needs the field (not a battle)"); \
            return 0; \
        } \
    } while (0)

static void revise(void) {
    pouchReviseMarioParam();
    PouchData* p = pouchGetPtr();
    p->currentHP = p->maximumHP;
    p->currentFP = p->maximumFP;
}

int port_cheat_act_coins(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    pouchSetCoin(999);
    snprintf(note, (size_t)n, "Coins: 999");
    plat_log(PLAT_LOG_INFO, "cheat: coins 999");
    return 0;
}

int port_cheat_act_hp(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    PouchData* p = pouchGetPtr();
    p->baseMaxHP = (s16)(p->baseMaxHP + 5 > 99 ? 99 : p->baseMaxHP + 5);
    revise();
    snprintf(note, (size_t)n, "Max HP %d", (int)p->maximumHP);
    plat_log(PLAT_LOG_INFO, "cheat: max HP base %d", (int)p->baseMaxHP);
    return 0;
}

int port_cheat_act_fp(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    PouchData* p = pouchGetPtr();
    p->baseMaxFP = (s16)(p->baseMaxFP + 5 > 99 ? 99 : p->baseMaxFP + 5);
    revise();
    snprintf(note, (size_t)n, "Max FP %d", (int)p->maximumFP);
    plat_log(PLAT_LOG_INFO, "cheat: max FP base %d", (int)p->baseMaxFP);
    return 0;
}

int port_cheat_act_bp(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    PouchData* p = pouchGetPtr();
    p->maximumBP = (s16)(p->maximumBP + 3 > 99 ? 99 : p->maximumBP + 3);
    pouchReviseMarioParam();
    snprintf(note, (size_t)n, "Max BP %d", (int)p->maximumBP);
    plat_log(PLAT_LOG_INFO, "cheat: max BP %d", (int)p->maximumBP);
    return 0;
}

int port_cheat_act_starpoints(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    PouchData* p = pouchGetPtr();
    p->starPoints = (s16)(p->starPoints + 10 > 99 ? 99 : p->starPoints + 10);
    snprintf(note, (size_t)n, "Star points %d", (int)p->starPoints);
    plat_log(PLAT_LOG_INFO, "cheat: star points %d", (int)p->starPoints);
    return 0;
}

int port_cheat_act_starpiece(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    pouchAddStarPiece(1);
    snprintf(note, (size_t)n, "Star pieces %d", (int)pouchGetStarPiece());
    plat_log(PLAT_LOG_INFO, "cheat: star piece %d", (int)pouchGetStarPiece());
    return 0;
}

int port_cheat_act_starpower(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    for (u32 id = 0; id < 7; id++) {
        pouchGetStarStone(id);
    }
    pouchSetAP(pouchGetMaxAP());
    snprintf(note, (size_t)n, "All star powers, SP %d", (int)pouchGetMaxAP() / 100);
    plat_log(PLAT_LOG_INFO, "cheat: star powers, max SP %d", (int)pouchGetMaxAP());
    return 0;
}

int port_cheat_act_boots(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    pouchGetItem(ITEM_ULTRA_BOOTS);
    snprintf(note, (size_t)n, "Ultra Boots");
    plat_log(PLAT_LOG_INFO, "cheat: ultra boots, jump level %d", (int)pouchGetJumpLv());
    return 0;
}

int port_cheat_act_hammer(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    pouchGetItem(ITEM_ULTRA_HAMMER);
    snprintf(note, (size_t)n, "Ultra Hammer");
    plat_log(PLAT_LOG_INFO, "cheat: ultra hammer, hammer level %d", (int)pouchGetHammerLv());
    return 0;
}

int port_cheat_act_partners(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    for (int id = PARTNER_GOOMBELLA; id <= PARTNER_MSMOWZ; id++) {
        if (!(pouchGetPtr()->partyData[id].flags & POUCH_PARTY_FLAG_JOINED)) {
            partyJoin((PartyId)id);
        }
    }
    snprintf(note, (size_t)n, "All 7 partners joined");
    plat_log(PLAT_LOG_INFO, "cheat: all partners");
    return 0;
}

static int has_badge(s32 id) {
    for (int i = 0; i < MAX_BADGES; i++) {
        if ((s32)pouchHaveBadge(i) == id) {
            return 1;
        }
    }
    return 0;
}

int port_cheat_act_badges(int confirm, char* note, int n) {
    NEED_FIELD(note, n);
    if (!confirm) {
        snprintf(note, (size_t)n, "Gives every badge you lack");
        return 1;
    }
    int added = 0;
    for (s32 id = BADGE_MIN; id < BADGE_MAX; id++) {
        if (id == ITEM_UNUSED_DEFEND_BADGE || id == ITEM_UNUSED_DEFEND_BADGE_P || has_badge(id)) {
            continue;
        }
        if (pouchGetItem((ItemType)id)) {
            added++;
        }
    }
    snprintf(note, (size_t)n, "%d badges added", added);
    plat_log(PLAT_LOG_INFO, "cheat: badges added %d", added);
    return 0;
}

static int has_key_item(s32 id) {
    for (int i = 0; i < MAX_KEY_ITEMS; i++) {
        if ((s32)pouchKeyItem(i) == id) {
            return 1;
        }
    }
    return 0;
}

int port_cheat_act_keyitems(int confirm, char* note, int n) {
    NEED_FIELD(note, n);
    if (!confirm) {
        snprintf(note, (size_t)n, "Can upset story events. A again?");
        return 1;
    }
    int added = 0;
    for (s32 id = KEY_ITEM_MIN; id < KEY_ITEM_MAX; id++) {
        if (id == ITEM_UNK_PAPER_0x53 || id == ITEM_UNK_PAPER_0x54 || id == ITEM_UNK_STAR_0x69 || id == ITEM_UNKNOWN_0x6F ||
            id == ITEM_UNKNOWN_0x70 || id == ITEM_UNKNOWN_0x71 || id == ITEM_ATTACK_FX_B_KEY_ITEM || has_key_item(id)) {
            continue;
        }
        if (pouchGetItem((ItemType)id)) {
            added++;
        }
    }
    snprintf(note, (size_t)n, "%d key items added", added);
    plat_log(PLAT_LOG_INFO, "cheat: key items added %d", added);
    return 0;
}

int port_cheat_act_fillitems(int confirm, char* note, int n) {
    NEED_FIELD(note, n);
    if (!confirm) {
        snprintf(note, (size_t)n, "Fills every item slot. A again?");
        return 1;
    }
    PouchData* p = pouchGetPtr();
    s32 id = k_item_ids[s_item];
    int slots = pouchCheckItem(ITEM_STRANGE_SACK) ? MAX_HELD_ITEMS : HELD_ITEM_COUNT_BASE;
    for (int i = 0; i < slots; i++) {
        p->heldItems[i] = (s16)id;
    }
    snprintf(note, (size_t)n, "%d slots filled", slots);
    plat_log(PLAT_LOG_INFO, "cheat: items filled with 0x%x", (unsigned)id);
    return 0;
}

int port_cheat_act_spawnitem(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    MarioWork* m = marioGetPtr();
    s32 id = k_item_ids[s_item];
    itemEntry(m->position.x, m->position.y + 40.0f, m->position.z, NULL, id, ITEM_ENTRY_DROP_20S, -1, NULL);
    snprintf(note, (size_t)n, "Item dropped over Mario");
    plat_log(PLAT_LOG_INFO, "cheat: spawn item 0x%x", (unsigned)id);
    return 0;
}

/* Position: one saved spot, usable on the same map only. */
static struct {
    int valid;
    char map[16];
    Vec pos;
} s_saved;

int port_cheat_act_savepos(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    snprintf(s_saved.map, sizeof(s_saved.map), "%s", gp->currentMapName);
    s_saved.pos = marioGetPtr()->position;
    s_saved.valid = 1;
    snprintf(note, (size_t)n, "Saved on %s", s_saved.map);
    plat_log(PLAT_LOG_INFO, "cheat: position saved on %s %.1f %.1f %.1f", s_saved.map, s_saved.pos.x, s_saved.pos.y,
             s_saved.pos.z);
    return 0;
}

int port_cheat_act_loadpos(int confirm, char* note, int n) {
    (void)confirm;
    NEED_FIELD(note, n);
    if (!s_saved.valid) {
        snprintf(note, (size_t)n, "No position saved");
        return 0;
    }
    if (strcmp(s_saved.map, gp->currentMapName) != 0) {
        snprintf(note, (size_t)n, "Saved on %s, not this map", s_saved.map);
        return 0;
    }
    marioGetPtr()->position = s_saved.pos;
    snprintf(note, (size_t)n, "Position loaded");
    plat_log(PLAT_LOG_INFO, "cheat: position loaded %.1f %.1f %.1f", s_saved.pos.x, s_saved.pos.y, s_saved.pos.z);
    return 0;
}

/* The way the map sweep ends a battle (vi.c): BATTLE_SEQ_END, so the battle leaves through its normal exit. The
 * victory rewards are skipped. */
int port_cheat_act_endbattle(int confirm, char* note, int n) {
    if (!in_battle()) {
        snprintf(note, (size_t)n, "Needs a battle");
        return 0;
    }
    if (!confirm) {
        snprintf(note, (size_t)n, "Ends the battle, no rewards");
        return 1;
    }
    _battleWorkPointer->flags |= BATTLE_SEQ_END;
    snprintf(note, (size_t)n, "Battle ended");
    plat_log(PLAT_LOG_INFO, "cheat: end battle");
    return 0;
}
