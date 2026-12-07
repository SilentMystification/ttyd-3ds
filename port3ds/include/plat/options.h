/* Player options: a generic settings store and bottom-screen menu (plat/options.c,
 * plat/options_menu.c). The menu engine knows nothing about any game: the game
 * hands it a list of items (port3ds/game/options_ttyd.c for TTYD), and the
 * values live in sdmc:/3ds/ttyd/options.txt, never in the save file.
 *
 * The file is text, one "key=value" per line (integers; a choice stores its
 * index), written through a temp file and a rename. A missing, truncated or
 * corrupt file gives the defaults and a log line.
 *
 * Opening the menu: SELECT, or a touch on the "Options" button on the bottom
 * screen (ZL + SELECT opens it at the Debug tab while Debug mode is on). The
 * game is paused while it is open.
 *
 * Tabs (L/R): the platform's Settings tab first (Reboot Game, the exits, Debug
 * mode), then one tab per page of the game's list, then the platform's Debug
 * tab (shown only while Debug mode is on). A game item can also go on the
 * platform tabs: page PLAT_OPT_PAGE_SETTINGS or PLAT_OPT_PAGE_DEBUG. */
#ifndef PLAT_OPTIONS_H
#define PLAT_OPTIONS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Item list (the game's data) ---- */
enum {
    PLAT_OPT_CHOICE = 0, /* value is an index into names[] (0..count-1) */
    PLAT_OPT_RANGE = 1,  /* value min..max in steps of step, shown with suffix */
    PLAT_OPT_RESET = 2,  /* action: every item on the same page returns to its default */
    PLAT_OPT_ACTION = 3  /* action: the item's action function, after a second A (see action below) */
};

typedef struct {
    const char* key;          /* file key, <= 23 chars; NULL for PLAT_OPT_RESET */
    const char* label;        /* shown in the menu, <= 18 chars */
    int32_t kind;             /* PLAT_OPT_* */
    int32_t page;             /* index into the menu's page titles, or PLAT_OPT_PAGE_SETTINGS / _DEBUG */
    int32_t def;              /* default value */
    int32_t min, max, step;   /* RANGE only (a CHOICE counts its names) */
    const char* const* names; /* CHOICE: the value names, NULL-terminated */
    const char* suffix;       /* RANGE: unit text, may be NULL */
    const char* help;         /* shown under the list while the row is selected; may be NULL */
    /* ACTION: called on A with confirm 0: writes a status line to note (40 characters) and returns 1 when there is
     * something to do, which arms the row ("A again"); the second A calls it with confirm 1 to do it. */
    int (*action)(int confirm, char* note, int n);
} PlatOptItem;

/* Pages of the platform's own tabs, for a game item that belongs there. An item may appear on more than one
 * tab: list it once per tab with the same key (the value is the same; the first one gives the default). */
#define PLAT_OPT_PAGE_SETTINGS (-1)
#define PLAT_OPT_PAGE_DEBUG (-2)

/* ---- Tree pages (a page made of nested lists: TTYD's Warp and Battles tabs) ----
 * A tab whose page has a tree shows the rows of the tree's current list. The game numbers the rows; path[0..depth)
 * are the rows opened to reach the list (depth 0 is the first list). A on a row, or Left or Right, calls act; the
 * answer opens the row as a list one level deeper, closes the menu, or does nothing. B goes up one level, and at
 * depth 0 closes the menu. L/R and a tab touch leave the tree and return to depth 0 when it is entered again. */
#define PLAT_TREE_MAX_DEPTH 6
enum {
    PLAT_TREE_NONE = 0,  /* nothing more (the note, if set, shows on the status row) */
    PLAT_TREE_OPEN = 1,  /* open the row as a list: count/row/title are asked with the longer path */
    PLAT_TREE_CLOSE = 2  /* close the menu (a warp or a battle has started) */
};
typedef struct {
    int (*count)(const int* path, int depth);                   /* rows of the list, at most 128 are shown */
    /* label and value text of row r (the menu shows 21 and 16 characters; both are NUL-terminated) */
    void (*row)(const int* path, int depth, int r, char* label, int ln, char* value, int vn);
    void (*title)(const int* path, int depth, char* out, int n); /* the list's name after the tab title, "" for none */
    /* dir: 0 for A or a touch, -1 Left, 1 Right. note: a status line to show (40 characters). */
    int (*act)(const int* path, int depth, int r, int dir, char* note, int n);
    const char* (*help)(const int* path, int depth, int r);      /* may be NULL, and may return NULL */
} PlatOptTree;

typedef struct {
    const char* const* pages; /* page titles, NULL-terminated, <= 12 chars each */
    const PlatOptItem* items; /* in display order */
    int32_t item_count;
    /* Called with an item's key and value when it changes, and once per item
     * after the file is read, so the game applies its settings right away. */
    void (*on_change)(const char* key, int32_t value);
    /* Short page titles for the tab bar (40 columns with "Settings" and "Debug"), NULL-terminated like pages;
     * NULL: the page titles. */
    const char* const* tabs;
    /* A second store for a group of keys (TTYD: the cheats): a key that starts with aux_prefix lives in the file
     * aux_file (same format as options.txt), not in options.txt. Both NULL: one store. */
    const char* aux_prefix;
    const char* aux_file;
    /* One entry per page (the same order as pages): the page's tree, or NULL for a page of items. The array may
     * be NULL when no page is a tree. */
    const PlatOptTree* const* trees;
} PlatOptMenu;

/* The game registers its list once, early (before the first pad read).
 * Applies the stored values through on_change. */
void plat_options_register(const PlatOptMenu* menu);

/* Restarts the game as the Settings tab's Reboot Game does (the reset button; the game finishes a save in progress),
 * and closes the menu. For an ACTION item whose result needs a fresh start. */
void plat_options_reboot_game(void);

/* ---- Generic access ---- */
/* The value of key: the stored one when valid, else the registered default,
 * else fallback. Reads the file on the first call. */
int plat_opt_get(const char* key, int fallback);
/* Sets a value (menu or code): applies it, marks the file for writing. */
void plat_opt_set(const char* key, int value);
/* Writes options.txt now if anything changed (the menu does so when it closes). */
void plat_options_save(void);

/* ---- Getters for everyone else ---- */
#define PLAT_OPT_HUD_OFF 0
#define PLAT_OPT_HUD_FPS 1
#define PLAT_OPT_HUD_FULL 2
#define PLAT_OPT_QUALITY_AUTO 0
#define PLAT_OPT_QUALITY_HIGH 1
#define PLAT_OPT_QUALITY_FAST 2
/* Texture filtering (key "texfilter"): GX's own filters as the game sets them, bilinear forced,
 * bilinear plus mip levels (GX's own, else generated at upload), or point sampling. */
#define PLAT_OPT_TEXFILTER_GAME 0
#define PLAT_OPT_TEXFILTER_LINEAR 1
#define PLAT_OPT_TEXFILTER_MIP 2
#define PLAT_OPT_TEXFILTER_NEAREST 3

/* Keys the platform itself acts on or that library users read. A game's list
 * should use them for these settings. */
#define PLAT_OPT_KEY_STEREO3D "stereo3d"
#define PLAT_OPT_KEY_HUD "hud"
#define PLAT_OPT_KEY_DEVUPDATE "devupdate" /* Options, Debug tab "Dev server": update server on(1)/off(0); unset = on in Debug mode */
/* Debug mode (Options, Settings tab): the master switch of every debug and background facility (the Options Debug tab,
 * log, update server, supervisor heartbeat, watchdog, debug switches; plat.h plat_debug).
 * PLAT_OPT_DEBUG_*: auto (default) is on in development builds and off in tagged releases, on always, off never.
 * The switch debug=0/1 (or retail=1) wins over the setting. */
#define PLAT_OPT_KEY_LOGSD "logsd" /* Debug tab "Log to SD card": latest.log on the card (default off; the switch logsd=0/1 wins) */
#define PLAT_OPT_KEY_SCREENLOG "screenlog" /* Debug tab "Screen log level": 0 error .. 3 debug, default 1 warn; the switch screenlog= wins */
#define PLAT_OPT_KEY_DEBUGMODE "debugmode"
#define PLAT_OPT_DEBUG_AUTO 0
#define PLAT_OPT_DEBUG_ON 1
#define PLAT_OPT_DEBUG_OFF 2
#define PLAT_OPT_KEY_VOLUME "volume"
#define PLAT_OPT_KEY_QUALITY "quality"
#define PLAT_OPT_KEY_LANGUAGE "language"
#define PLAT_OPT_KEY_TEXFILTER "texfilter"
/* Resolution mode (Options, Settings tab "Resolution"): read at boot by plat_gpu_init (the EFB zones of the VRAM table
 * are laid for it); a change applies at the end of the next frame (the EFB's rows move inside the zones, the texture
 * tier's arenas follow; plat_gpu_resmode_request), except GC Wide from another boot mode and the other way, and entering
 * Performance from another mode, which apply after Reboot Game. The switch resmode=0..4 wins over the setting (test tools pin resmode=0). GC Native is the reference for picture identity; the others change only the picture. */
#define PLAT_OPT_KEY_RESMODE "resmode"
#define PLAT_OPT_RES_GC 0        /* GC Native: the game's 608x480 EFB, 4:3, pillarboxed (default) */
#define PLAT_OPT_RES_GC_WIDE 1   /* GC Wide: 800x480, Hor+ (more world at the sides), fills the top screen */
#define PLAT_OPT_RES_3DS 2       /* 3DS Native: 304x240, 4:3, pillarboxed */
#define PLAT_OPT_RES_3DS_WIDE 3  /* 3DS Wide: 400x240, Hor+, fills the top screen */
#define PLAT_OPT_RES_FAST 4      /* Performance: the GC Native picture in a 400x304 EFB, 60 fps mode */
#define PLAT_OPT_KEY_RETAIL "retail" /* old key (retail mode = Debug mode off): 1 reads as off under auto */

/* 1 when the player wants stereoscopic 3D (default 1; the 3D slider still
 * decides the depth). */
int opt_get_stereo3d(void);
/* PLAT_OPT_HUD_* (default full). The bottom-screen status lines. */
int opt_get_hud_mode(void);
/* Master volume 0..100 (default 100). The platform applies it to NDSP itself. */
int opt_get_volume(void);
/* PLAT_OPT_QUALITY_* (default auto). Performance features read this. */
int opt_get_quality(void);
/* Language index, PAL only (default 0). The game side maps it to its languages (TTYD: 0 = the system language). */
int opt_get_language(void);
/* PLAT_OPT_TEXFILTER_* (default game). The debug switch texfilter= overrides it in the GX texture code. */
int opt_get_texfilter(void);

#ifdef __cplusplus
}
#endif

#endif
