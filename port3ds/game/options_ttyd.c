/* TTYD's player options: the item list for the generic options menu
 * (plat/options_menu.c) and what each setting does in the game's pad layer.
 * The platform stores the values (sdmc:/3ds/ttyd/options.txt); this file is the
 * game data: the labels, the defaults, and the button mapping.
 *
 * Pages (the tabs between the platform's Settings and Debug tabs): Warp and Battles (warpmenu_ttyd.c, tree pages),
 * Cheats (cheats_ttyd.c, switches stored in
 * cheats.txt), Controls (GameCube button
 * remap, C-stick source), Display (3D, bottom screen HUD, texture filter, quality), Sound
 * (master volume), Performance (quality: stored only, and the HUD again). The resolution mode goes on the platform's
 * Settings tab (the general tab) and on Display; it applies after Reboot Game. The PAL game language
 * (os_region.c reads it at start-up) and "Import .gci save" go on the platform's Settings tab. Debug mode, the reboot and the exits
 * are the platform's own rows (plat/menu.c).
 *
 * The settings that only other code reads (3D, quality, language) have their
 * getters in include/plat/options.h (opt_get_stereo3d and friends). */
#include <stdio.h>
#include <string.h>

#include "plat/input.h"
#include "plat/options.h"
#include "plat/plat.h"

void port_pad_set_button_source(int gc_button, uint32_t keys);
void port_pad_set_cstick_dpad(int on);
void port_options_init(void);
int port_cheat_option(const char* key, int32_t value); /* cheats_ttyd.c */
void port_cheats_init_maps(void);
extern const char* const port_cheat_item_names[];
int port_cheat_act_coins(int confirm, char* note, int n);
int port_cheat_act_hp(int confirm, char* note, int n);
int port_cheat_act_fp(int confirm, char* note, int n);
int port_cheat_act_bp(int confirm, char* note, int n);
int port_cheat_act_starpoints(int confirm, char* note, int n);
int port_cheat_act_starpiece(int confirm, char* note, int n);
int port_cheat_act_starpower(int confirm, char* note, int n);
int port_cheat_act_boots(int confirm, char* note, int n);
int port_cheat_act_hammer(int confirm, char* note, int n);
int port_cheat_act_partners(int confirm, char* note, int n);
int port_cheat_act_badges(int confirm, char* note, int n);
int port_cheat_act_keyitems(int confirm, char* note, int n);
int port_cheat_act_fillitems(int confirm, char* note, int n);
int port_cheat_act_spawnitem(int confirm, char* note, int n);
int port_cheat_act_savepos(int confirm, char* note, int n);
int port_cheat_act_loadpos(int confirm, char* note, int n);
int port_cheat_act_endbattle(int confirm, char* note, int n);
int port_card_import(int apply, char* msg, int n); /* card.c */

/* Settings, "Import .gci save": the first A looks for a save to import and says what it found; the second restarts
 * the game, and the import runs at the start, before the game reads the card (card.c port_card_import). */
static int act_import(int confirm, char* note, int n) {
    if (confirm) {
        snprintf(note, (size_t)n, "Restarting to import the save");
        plat_options_reboot_game();
        return 1;
    }
    return port_card_import(0, note, n) > 0;
}

/* Index = the choice value stored in options.txt. */
static const char* const k_src_names[] = {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "START", "none", NULL};
static const uint32_t k_src_keys[] = {PLAT_KEY_A, PLAT_KEY_B, PLAT_KEY_X,  PLAT_KEY_Y,     PLAT_KEY_L,
                                      PLAT_KEY_R, PLAT_KEY_ZL, PLAT_KEY_ZR, PLAT_KEY_START, 0};
enum { SRC_A, SRC_B, SRC_X, SRC_Y, SRC_L, SRC_R, SRC_ZL, SRC_ZR, SRC_START, SRC_NONE };

static const char* const k_cstick_names[] = {"C-stick nub", "D-pad", NULL};
static const char* const k_onoff_names[] = {"off", "on", NULL};
static const char* const k_hud_names[] = {"off", "FPS only", "full", NULL};
static const char* const k_texfilter_names[] = {"game", "linear", "mip", "nearest", NULL};
static const char* const k_quality_names[] = {"auto", "high", "fast", NULL};
/* Index = PLAT_OPT_RES_* (plat/options.h); the platform reads it at boot (plat_gpu_init). */
static const char* const k_res_names[] = {"GC Native", "GC Wide", "3DS Native", "3DS Wide", "Performance", NULL};
#define RES_HELP                                                                                                  \
    "GC Native: 608x480, 4:3. GC Wide: 800x480, wider view. 3DS Native: 304x240, 4:3, faster. 3DS Wide: 400x240, " \
    "wider view, faster. Performance: 4:3 at 400x304, for 60 fps. Applies after Reboot Game."
#ifdef VERSION_G8MP01
/* 0: the 3DS system language (os_region.c), 1..5: OS_LANG_ENGLISH..OS_LANG_ITALIAN + 1 */
static const char* const k_lang_names[] = {"System", "English", "Deutsch", "Francais", "Espanol", "Italiano", NULL};
#endif

/* Warp and Battles are tree pages (warpmenu_ttyd.c): the rows are made there, not listed in k_items. */
extern const PlatOptTree port_warp_tree, port_battle_tree;
static const char* const k_pages[] = {"Controls", "Display", "Sound", "Performance", "Cheats", "Warp", "Battles", NULL};
static const char* const k_tabs[] = {"Ctrl", "Display", "Sound", "Perf", "Cheats", "Warp", "Battles", NULL}; /* the tab bar's short titles */
static const PlatOptTree* const k_trees[] = {NULL, NULL, NULL, NULL, NULL, &port_warp_tree, &port_battle_tree};
enum { PAGE_CONTROLS, PAGE_DISPLAY, PAGE_SOUND, PAGE_PERF, PAGE_CHEATS, PAGE_WARP, PAGE_BATTLES };

/* Pad button keys, in the order of the pad layer's GC button enum (pad.c). */
static const char* const k_pad_keys[8] = {"pad_a", "pad_b", "pad_x", "pad_y", "pad_z", "pad_l", "pad_r", "pad_start"};

#define PAD_ITEM(k, label, def_src) \
    {k, label, PLAT_OPT_CHOICE, PAGE_CONTROLS, def_src, 0, 0, 0, k_src_names, NULL, NULL, NULL}

#define CHEAT_SW(k, label, help) {k, label, PLAT_OPT_CHOICE, PAGE_CHEATS, 0, 0, 0, 0, k_onoff_names, NULL, help, NULL}
#define CHEAT_ACT(label, help, fn) {NULL, label, PLAT_OPT_ACTION, PAGE_CHEATS, 0, 0, 0, 0, NULL, NULL, help, fn}

static const PlatOptItem k_items[] = {
    PAD_ITEM("pad_a", "GC A button", SRC_A),
    PAD_ITEM("pad_b", "GC B button", SRC_B),
    PAD_ITEM("pad_x", "GC X button", SRC_X),
    PAD_ITEM("pad_y", "GC Y button", SRC_Y),
    PAD_ITEM("pad_z", "GC Z button", SRC_ZR),
    PAD_ITEM("pad_l", "GC L trigger", SRC_L),
    PAD_ITEM("pad_r", "GC R trigger", SRC_R),
    PAD_ITEM("pad_start", "GC Start", SRC_START),
    {"cstick", "C-stick is", PLAT_OPT_CHOICE, PAGE_CONTROLS, 0, 0, 0, 0, k_cstick_names, NULL, NULL, NULL},
    {NULL, "Reset to defaults", PLAT_OPT_RESET, PAGE_CONTROLS, 0, 0, 0, 0, NULL, NULL, NULL, NULL},

    {PLAT_OPT_KEY_STEREO3D, "3D effect", PLAT_OPT_CHOICE, PAGE_DISPLAY, 0, 0, 0, 0, k_onoff_names, NULL, NULL, NULL},
    {PLAT_OPT_KEY_HUD, "Bottom screen HUD", PLAT_OPT_CHOICE, PAGE_DISPLAY, PLAT_OPT_HUD_FULL, 0, 0, 0, k_hud_names, NULL, NULL, NULL},

    {PLAT_OPT_KEY_TEXFILTER, "Texture filter", PLAT_OPT_CHOICE, PAGE_DISPLAY, PLAT_OPT_TEXFILTER_GAME, 0, 0, 0,
     k_texfilter_names, NULL, NULL, NULL},
    {PLAT_OPT_KEY_QUALITY, "Quality", PLAT_OPT_CHOICE, PAGE_DISPLAY, PLAT_OPT_QUALITY_AUTO, 0, 0, 0, k_quality_names, NULL, NULL, NULL},

    {PLAT_OPT_KEY_VOLUME, "Master volume", PLAT_OPT_RANGE, PAGE_SOUND, 100, 0, 100, 10, NULL, "%", NULL, NULL},

    /* Quality and the HUD again (the same keys and values as on Display): they decide the frame rate too. */
    {PLAT_OPT_KEY_QUALITY, "Quality mode", PLAT_OPT_CHOICE, PAGE_PERF, PLAT_OPT_QUALITY_AUTO, 0, 0, 0, k_quality_names, NULL, NULL, NULL},
    {PLAT_OPT_KEY_HUD, "FPS / perf HUD", PLAT_OPT_CHOICE, PAGE_PERF, PLAT_OPT_HUD_FULL, 0, 0, 0, k_hud_names, NULL, NULL, NULL},
    /* the general tab (the platform's Settings tab), and Display */
    {PLAT_OPT_KEY_RESMODE, "Resolution", PLAT_OPT_CHOICE, PLAT_OPT_PAGE_SETTINGS, PLAT_OPT_RES_GC, 0, 0, 0, k_res_names,
     NULL, RES_HELP, NULL},
    {PLAT_OPT_KEY_RESMODE, "Resolution", PLAT_OPT_CHOICE, PAGE_DISPLAY, PLAT_OPT_RES_GC, 0, 0, 0, k_res_names, NULL,
     RES_HELP, NULL},
    /* Cheats (cheats_ttyd.c): the switches live in cheats.txt (not options.txt, never in the save), all off. */
    CHEAT_SW("cheat_hp", "Infinite HP", "Mario's and the partners' HP stay full, in the field and in battle."),
    CHEAT_SW("cheat_fp", "Infinite FP", "Mario's FP stays full."),
    CHEAT_SW("cheat_sp", "Infinite star power", "Star power stays full."),
    CHEAT_SW("cheat_nobattle", "No battles", "Touching an enemy starts no battle."),
    CHEAT_SW("cheat_speed", "Speed x2", "Mario walks and runs at twice the speed."),
    CHEAT_SW("cheat_action", "Perfect action cmds", "Every action command and guard succeeds (the Auto Command badge's effect)."),
    CHEAT_SW("cheat_moon", "Moon jump", "Hold A in a jump to keep rising. Let go to fall."),
    {"cheat_item", "Item (fill/spawn)", PLAT_OPT_CHOICE, PAGE_CHEATS, 0, 0, 0, 0, port_cheat_item_names, NULL,
     "The item for Fill items and Spawn item.", NULL},
    CHEAT_ACT("Coins to 999", "Sets the coins to 999. Field only.", port_cheat_act_coins),
    CHEAT_ACT("Max HP +5", "Raises max HP by 5 (up to 99) and refills. Saved if you save.", port_cheat_act_hp),
    CHEAT_ACT("Max FP +5", "Raises max FP by 5 (up to 99) and refills. Saved if you save.", port_cheat_act_fp),
    CHEAT_ACT("Max BP +3", "Raises the badge points by 3 (up to 99). Saved if you save.", port_cheat_act_bp),
    CHEAT_ACT("Star points +10", "Adds 10 star points (up to 99).", port_cheat_act_starpoints),
    CHEAT_ACT("Star piece +1", "Adds one star piece.", port_cheat_act_starpiece),
    CHEAT_ACT("All star powers", "Gives every crystal star's power and fills the star power.", port_cheat_act_starpower),
    CHEAT_ACT("Ultra Boots", "Gives the Ultra Boots.", port_cheat_act_boots),
    CHEAT_ACT("Ultra Hammer", "Gives the Ultra Hammer.", port_cheat_act_hammer),
    CHEAT_ACT("All partners", "Every partner joins.", port_cheat_act_partners),
    CHEAT_ACT("All badges", "Gives every badge you lack.", port_cheat_act_badges),
    CHEAT_ACT("All key items", "Gives every key item. Can upset story events.", port_cheat_act_keyitems),
    CHEAT_ACT("Fill items", "Fills the item slots with the chosen item.", port_cheat_act_fillitems),
    CHEAT_ACT("Spawn item", "Drops the chosen item over Mario.", port_cheat_act_spawnitem),
    CHEAT_ACT("Save position", "Remembers Mario's spot on this map.", port_cheat_act_savepos),
    CHEAT_ACT("Load position", "Puts Mario on the saved spot (same map).", port_cheat_act_loadpos),
    CHEAT_ACT("End battle", "Ends the fight at once, no rewards. Battle only.", port_cheat_act_endbattle),
    {NULL, "Reset cheats (all off)", PLAT_OPT_RESET, PAGE_CHEATS, 0, 0, 0, 0, NULL, NULL, NULL, NULL},
#ifdef VERSION_G8MP01
    {PLAT_OPT_KEY_LANGUAGE, "Game language", PLAT_OPT_CHOICE, PLAT_OPT_PAGE_SETTINGS, 0, 0, 0, 0, k_lang_names, NULL,
     "The language of the game's text. System: the 3DS language (English if the game does not have it). Applies "
     "after Reboot Game.",
     NULL},
#endif
    {NULL, "Import .gci save", PLAT_OPT_ACTION, PLAT_OPT_PAGE_SETTINGS, 0, 0, 0, 0, NULL, NULL,
     "Loads a .gci save put in sdmc:/3ds/ttyd/ and restarts. The old save is copied to sdmc:/3ds/ttyd/backup/.",
     act_import},
};

static void on_change(const char* key, int32_t value) {
    if (port_cheat_option(key, value)) {
        return;
    }
    static int32_t applied[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    for (int i = 0; i < 8; i++) {
        if (strcmp(key, k_pad_keys[i]) == 0) {
            port_pad_set_button_source(i, k_src_keys[value]);
            if (applied[i] != value) { /* PADInit may run more than once */
                /* The first pass over the 8 buttons is one boot line; a later change is its own line. */
                static char first[160];
                static int first_done, first_n;
                if (!first_done) {
                    size_t n = strlen(first);
                    snprintf(first + n, sizeof(first) - n, " %s<-%s", k_pad_keys[i] + 4, k_src_names[value]);
                    applied[i] = value;
                    if (++first_n == 8) {
                        first_done = 1;
                        plat_log(PLAT_LOG_INFO, "options: GC buttons <- 3DS:%s", first);
                    }
                } else {
                    plat_log(PLAT_LOG_INFO, "options: GC %s <- 3DS %s", k_pad_keys[i] + 4, k_src_names[value]);
                    applied[i] = value;
                }
            }
            return;
        }
    }
    if (strcmp(key, "cstick") == 0) {
        port_pad_set_cstick_dpad(value == 1);
    }
    /* volume: applied by the platform (plat_options_tick); 3D, HUD, quality and
     * language are read through their opt_get_* getters. */
}

static const PlatOptMenu k_menu = {k_pages, k_items, (int32_t)(sizeof(k_items) / sizeof(k_items[0])), on_change, k_tabs,
                                   "cheat_", "cheats.txt", k_trees};

/* PADInit calls this: registers the list, which also applies the stored values. */
void port_options_init(void) {
    plat_options_register(&k_menu);
    port_cheats_init_maps();
}
