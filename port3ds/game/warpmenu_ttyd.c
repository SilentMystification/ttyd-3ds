/* TTYD's Warp and Battles tabs of the options menu (port of the Paper Mario 64 port's Warp area and
 * Start a Battle folders; the menu engine is plat/options_menu.c, the tree pages of include/plat/options.h).
 *
 * Warp: the first list is a warning row ("Warping is dangerous.") and the areas of the game's world table (the
 * test and stage-set areas left out). An area opens its maps (the names are the game's own); A on a map goes
 * there at the map's default entrance. The game state stays as it is: the story, the items, the party and the
 * coins do not change (as in the PM64 port). Where the game data gives the entrances of a map (it does not: the
 * entrance table sits in the area module, which is linked only while the area is loaded), a third list would
 * show them; the warp uses the default entrance.
 *
 * Battles: the first list is the areas. The game's battle setup table of an area (AreaData.btlSetupTbl, the
 * table the battle= test switch reads) is there only while the area's module is linked, that is, while Mario is in
 * the area. So the area you are in lists its battles (the first enemy of each, the number of enemies, and "boss"
 * when the battle music is a boss track) and A starts one the way the battle= switch does (test_gallery.c
 * tst_battle_now): the first NPC of the map stands in for the enemy. Any other area has one row, a warp to
 * its first map; open the tab again there.
 *
 * The area names are short texts of this file (the game data has only the area codes and Japanese names); the map
 * names, the battle setups and the enemy names come from the game's data tables. */
#include <stdio.h>
#include <string.h>

#include "battle/battle_unit.h"
#include "data/mapdata.h"
#include "driver/npcdrv.h"
#include "mario/mariost.h"
#include "plat/hud.h"
#include "plat/options.h"
#include "plat/plat.h"

extern WorldData world_data;                /* src/data/mapdata.c */
const char* tst_battle_now(int id);         /* test_gallery.c: NULL when the battle is queued, else why not */

#define AREA_MAX 48

static const struct {
    const char* code;
    const char* name;
} k_names[] = {
    {"aaa", "Mario's House"}, {"gor", "Rogueport"},       {"tik", "Rogueport Sewers"}, {"gon", "Hooktail Castle"},
    {"hei", "Petal Meadows"}, {"nok", "Petalburg"},       {"win", "Boggly Woods"},     {"mri", "Great Tree"},
    {"tou", "Glitzville"},    {"usu", "Twilight Town"},   {"gra", "Twilight Trail"},   {"jin", "Creepy Steeple"},
    {"muj", "Keelhaul Key"},  {"dou", "Pirate's Grotto"}, {"pik", "Poshley Heights"},  {"rsh", "Excess Express"},
    {"hom", "Riverside Stn"}, {"eki", "Riverside"},       {"bom", "Fahr Outpost"},     {"moo", "The Moon"},
    {"aji", "X-Naut Fortress"}, {"las", "Palace of Shadow"}, {"kpa", "Bowser"},        {"jon", "Pit of 100"},
    {"yuu", "Pianta Parlor"}, {"qiz", "Quiz"},            {"sys", "System"},           {"dmo", "Opening Demo"},
    {"dig", "Story Digest"},  {"end", "Ending"},
};

static const AreaData* s_area[AREA_MAX];
static int s_area_n = -1;

static void areas_build(void) {
    if (s_area_n >= 0) {
        return;
    }
    s_area_n = 0;
    for (int a = 0; a < 64 && world_data.areas[a] != NULL && s_area_n < AREA_MAX; a++) {
        const AreaData* ad = world_data.areas[a];
        if (strcmp(ad->areaName, "tst") == 0 || strcmp(ad->areaName, "bti") == 0 || strcmp(ad->areaName, "stg") == 0) {
            continue;
        }
        s_area[s_area_n++] = ad;
    }
}

static const char* area_text(const AreaData* ad) {
    for (unsigned i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (strcmp(k_names[i].code, ad->areaName) == 0) {
            return k_names[i].name;
        }
    }
    return ad->areaName;
}

static int map_count(const AreaData* ad) {
    int n = 0;
    while (ad->maps[n] != NULL) {
        n++;
    }
    return n;
}

static int in_area(const AreaData* ad) {
    return gp != NULL && strncmp(gp->currentMapName, ad->areaName, 3) == 0;
}

/* ---- Warp ---- */

static int warp_count(const int* path, int depth) {
    areas_build();
    if (depth == 0) {
        return 1 + s_area_n;
    }
    return map_count(s_area[path[0] - 1]);
}

static void warp_row(const int* path, int depth, int r, char* label, int ln, char* value, int vn) {
    areas_build();
    if (depth == 0) {
        if (r == 0) {
            snprintf(label, (size_t)ln, "Warping is dangerous.");
            return;
        }
        const AreaData* ad = s_area[r - 1];
        snprintf(label, (size_t)ln, "%s", area_text(ad));
        snprintf(value, (size_t)vn, "%s %d maps%s", ad->areaName, map_count(ad), in_area(ad) ? " *" : "");
        return;
    }
    const AreaData* ad = s_area[path[0] - 1];
    snprintf(label, (size_t)ln, "%s", ad->maps[r]->mapName);
    snprintf(value, (size_t)vn, "%s",
             gp != NULL && strcmp(gp->currentMapName, ad->maps[r]->mapName) == 0 ? "here" : "A: warp");
}

static void warp_title(const int* path, int depth, char* out, int n) {
    areas_build();
    snprintf(out, (size_t)n, "%s", depth == 0 ? "" : area_text(s_area[path[0] - 1]));
}

static int warp_act(const int* path, int depth, int r, int dir, char* note, int n) {
    areas_build();
    if (depth == 0) {
        if (r == 0) {
            snprintf(note, (size_t)n, "A warp can break the save file.");
            return PLAT_TREE_NONE;
        }
        return dir == 0 ? PLAT_TREE_OPEN : PLAT_TREE_NONE;
    }
    if (dir != 0) {
        return PLAT_TREE_NONE;
    }
    const char* map = s_area[path[0] - 1]->maps[r]->mapName;
    snprintf(note, (size_t)n, "Warp to %s", map);
    plat_request_warp(map, NULL);
    return PLAT_TREE_CLOSE;
}

static const char* warp_help(const int* path, int depth, int r) {
    (void)path;
    if (depth == 0 && r == 0) {
        return "A warp can break the save file. The story, the items and the party stay as they are. A star (*) marks "
               "the area you are in.";
    }
    return depth == 0 ? "A opens the maps of the area." : "A warps to the map at its default entrance. B goes back.";
}

const PlatOptTree port_warp_tree = {warp_count, warp_row, warp_title, warp_act, warp_help};

/* ---- Battles ---- */

static const BattleGroupSetup* first_group(const NpcSetupBattleInfo* b) {
    const NpcBattleSelect* s = b->select;
    for (; s != NULL && s->weight != 0; s++) {
        if (s->groupSetup != NULL) {
            return s->groupSetup;
        }
    }
    return NULL;
}

static int battle_total(const AreaData* ad) {
    const NpcSetupBattleInfo* t = ad->btlSetupTbl;
    int n = 0;
    while (t != NULL && t[n].name != NULL) {
        n++;
    }
    return n;
}

static int bt_count(const int* path, int depth) {
    areas_build();
    if (depth == 0) {
        return s_area_n;
    }
    const AreaData* ad = s_area[path[0]];
    return in_area(ad) && ad->btlSetupTbl != NULL ? battle_total(ad) : 1;
}

static void bt_row(const int* path, int depth, int r, char* label, int ln, char* value, int vn) {
    areas_build();
    if (depth == 0) {
        const AreaData* ad = s_area[r];
        snprintf(label, (size_t)ln, "%s", area_text(ad));
        if (in_area(ad) && ad->btlSetupTbl != NULL) {
            snprintf(value, (size_t)vn, "%s here, %d", ad->areaName, battle_total(ad));
        } else {
            snprintf(value, (size_t)vn, "%s", ad->areaName);
        }
        return;
    }
    const AreaData* ad = s_area[path[0]];
    if (!(in_area(ad) && ad->btlSetupTbl != NULL)) {
        snprintf(label, (size_t)ln, "Warp to %s", ad->maps[0]->mapName);
        snprintf(value, (size_t)vn, "A: warp");
        return;
    }
    const NpcSetupBattleInfo* b = &((const NpcSetupBattleInfo*)ad->btlSetupTbl)[r];
    const BattleGroupSetup* g = first_group(b);
    const char* tag = "(none)";
    int enemies = 0;
    if (g != NULL) {
        enemies = (int)g->numEnemies;
        for (int i = 0; i < g->numEnemies && g->enemyData != NULL; i++) {
            const BattleUnitSetup* u = &g->enemyData[i];
            if (u->unitKindParams != NULL && u->unitKindParams->name != NULL && u->alliance != 2) {
                tag = u->unitKindParams->name;
                if (strncmp(tag, "btl_un_", 7) == 0) {
                    tag += 7;
                }
                break;
            }
        }
    }
    snprintf(label, (size_t)ln, "%2d %s", r, tag);
    snprintf(value, (size_t)vn, "x%d%s", enemies, b->bgmName != NULL && strstr(b->bgmName, "BOSS") != NULL ? " boss" : "");
}

static void bt_title(const int* path, int depth, char* out, int n) {
    areas_build();
    snprintf(out, (size_t)n, "%s", depth == 0 ? "" : area_text(s_area[path[0]]));
}

static int bt_act(const int* path, int depth, int r, int dir, char* note, int n) {
    areas_build();
    if (dir != 0) {
        return PLAT_TREE_NONE;
    }
    if (depth == 0) {
        return PLAT_TREE_OPEN;
    }
    const AreaData* ad = s_area[path[0]];
    if (!(in_area(ad) && ad->btlSetupTbl != NULL)) {
        plat_request_warp(ad->maps[0]->mapName, NULL);
        snprintf(note, (size_t)n, "Warp to %s", ad->maps[0]->mapName);
        return PLAT_TREE_CLOSE;
    }
    const char* why = tst_battle_now(r);
    if (why != NULL) {
        snprintf(note, (size_t)n, "%s", why);
        return PLAT_TREE_NONE;
    }
    snprintf(note, (size_t)n, "Battle %d starts", r);
    return PLAT_TREE_CLOSE;
}

static const char* bt_help(const int* path, int depth, int r) {
    (void)r;
    if (depth == 0) {
        return "A opens an area. The area you are in lists its battles; any other area warps to its first map.";
    }
    areas_build();
    const AreaData* ad = s_area[path[0]];
    if (!(in_area(ad) && ad->btlSetupTbl != NULL)) {
        return "The battles of an area are listed while you are in it. A warps to its first map: open this tab there.";
    }
    return "A starts the battle on this map, in the field only. The first NPC of the map stands in for the enemy and "
           "may go if you win.";
}

const PlatOptTree port_battle_tree = {bt_count, bt_row, bt_title, bt_act, bt_help};
