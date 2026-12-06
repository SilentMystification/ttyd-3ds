/* The map line of the bottom screen (plat/menu.c rows 6 and 8): the current area and map, and during a map change
 * the area and map it leaves and the one it enters, with the entrance name.
 *
 *   row 6   "Rogueport - gor_01"            (in a map change: "Rogueport -> Rogueport Underground")
 *   row 8   ""                              (in a map change: "gor_01 -> tik_01 (entrance w_bero)")
 *
 * port_maphud_frame runs once per game frame (vi.c frame hooks). Its per-frame cost is a few short string
 * compares: the text is built and handed to the screen only when the map, the next map or the entrance changed,
 * so the console is not touched on any other frame. The area names are written here (by the area prefix of
 * the map id); a prefix that is not in the table shows the map id only. Debug mode does not matter. */
#include <stdio.h>
#include <string.h>

#include "driver/seqdrv.h"
#include "mario/mariost.h"
#include "plat/hud.h"

extern char _next_map[0x20];  /* src/sequence/seq_mapchange.c: the map the change goes to */
extern char _next_bero[0x20]; /* ... and its entrance */
void port_maphud_frame(void);

typedef struct {
    const char* prefix;
    const char* name;
} AreaName;

static const AreaName k_areas[] = {
    {"gor", "Rogueport"},
    {"tik", "Rogueport Underground"},
    {"hei", "Petal Meadows"},
    {"nok", "Petalburg"},
    {"gon", "Hooktail Castle"},
    {"win", "Boggly Woods"},
    {"mri", "Great Tree"},
    {"tou", "Glitzville"},
    {"usu", "Twilight Town"},
    {"gra", "Twilight Trail"},
    {"jin", "Creepy Steeple"},
    {"muj", "Keelhaul Key"},
    {"dou", "Pirate's Grotto"},
    {"rsh", "Excess Express"},
    {"eki", "Riverside Station"},
    {"hom", "Riverside Platforms"},
    {"pik", "Poshley Heights"},
    {"bom", "Fahr Outpost"},
    {"moo", "Moon"},
    {"aji", "X-Naut Fortress"},
    {"las", "Palace of Shadow"},
    {"jon", "Pit of 100 Trials"},
    {"kpa", "Bowser"},
    {"yuu", "Pianta Parlor"},
    {"qiz", "Quiz"},
    {"aaa", "Mario's House"},
    {"sys", "System"},
    {"dmo", "Opening Demo"},
    {"dig", "Story Digest"},
    {"end", "Ending"},
    {"tst", "Test Maps"},
    {"stg", "Stage Sets"},
    {"bti", "Battle Test"},
};

static const char* area_name(const char* map) {
    if (strcmp(map, "title") == 0) {
        return "Title Screen";
    }
    if (map[0] == '\0') {
        return "";
    }
    for (unsigned i = 0; i < sizeof(k_areas) / sizeof(k_areas[0]); i++) {
        if (strncmp(map, k_areas[i].prefix, 3) == 0 && map[3] == '_') {
            return k_areas[i].name;
        }
    }
    return "";
}

/* "<area> - <map>", or only the map when the area is not known. */
static void area_and_map(char* out, size_t n, const char* map) {
    const char* a = area_name(map);
    if (a[0] != '\0' && strcmp(a, map) != 0) {
        snprintf(out, n, "%s - %s", a, map);
    } else {
        snprintf(out, n, "%s", map);
    }
}

void port_maphud_frame(void) {
    static char s_cur[16], s_next[16], s_bero[16];
    static int s_sent = 0;
    if (gp == NULL) {
        return;
    }
    char cur[16], next[16] = "", bero[16] = "";
    memcpy(cur, gp->currentMapName, sizeof(cur));
    cur[sizeof(cur) - 1] = '\0';
    static char s_from[16]; /* the last map seen outside a map change: currentMapName already holds the new map mid-load */
    if (seqGetSeq() == SEQ_MAP_CHANGE && _next_map[0] != '\0') {
        memcpy(cur, s_from, sizeof(cur));
        snprintf(next, sizeof(next), "%.15s", _next_map);
        snprintf(bero, sizeof(bero), "%.15s", _next_bero);
    } else {
        memcpy(s_from, cur, sizeof(s_from));
    }
    if (s_sent && strcmp(cur, s_cur) == 0 && strcmp(next, s_next) == 0 && strcmp(bero, s_bero) == 0) {
        return; /* nothing changed: no work */
    }
    char row1[96], row2[96] = "";
    if (next[0] != '\0') {
        const char* fa = area_name(cur);
        const char* ta = area_name(next);
        snprintf(row1, sizeof(row1), "%s -> %s", fa[0] != '\0' ? fa : cur[0] != '\0' ? cur : "-", ta[0] != '\0' ? ta : next);
        snprintf(row2, sizeof(row2), "%s -> %s (entrance %s)", cur[0] != '\0' ? cur : "-", next, bero[0] != '\0' ? bero : "-");
    } else {
        area_and_map(row1, sizeof(row1), cur);
    }
    if (plat_hud_set_map(row1, row2)) { /* 0: the console was busy; the same text is sent again next frame */
        s_sent = 1;
        memcpy(s_cur, cur, sizeof(s_cur));
        memcpy(s_next, next, sizeof(s_next));
        memcpy(s_bero, bero, sizeof(s_bero));
    }
}
