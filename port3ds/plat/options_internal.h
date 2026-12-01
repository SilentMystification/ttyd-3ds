/* Shared inside port3ds/plat only: the options menu, the console and the input. */
#ifndef OPTIONS_INTERNAL_H
#define OPTIONS_INTERNAL_H

#include <stdint.h>

#include "plat/options.h"

/* options.c */
const PlatOptMenu* plat_options_menu(void);
void plat_options_tick(void);        /* once per frame: volume to NDSP */
void plat_options_menu_redraw(void); /* paint the open menu again (the screen was used by something else) */

/* options_menu.c: the tabbed list UI on the bottom console (layout at the top of that file). */
void plat_options_menu_open(void);
void plat_options_menu_open_debug(void);     /* open at the Debug tab (ZL + SELECT; Debug mode on only) */
void plat_options_menu_close(void);          /* a row's action closes the menu (warp, reboot) */
void plat_options_menu_status(const char* text); /* one line of feedback on the status row until the next key */
int plat_options_menu_is_open(void);
/* The modal loop: runs until the menu closes, polling input itself. Called
 * from the frame hook, so the game thread (and with it game time) stands still. */
void plat_options_menu_run(void);

/* menu.c: the platform's own rows of the Settings and Debug tabs. value writes the shown value (may be NULL);
 * act runs for Left (-1), Right (1) and A or a touch (0); help is the selected row's explanation. */
typedef struct {
    const char* label;
    const char* help;
    void (*value)(char* out, int n);
    void (*act)(int dir);
} PlatSysRow;
enum { PLAT_SYS_SETTINGS, PLAT_SYS_DEBUG };
const PlatSysRow* plat_sys_rows(int which, int* count);
void plat_sys_tab_entered(int which); /* refresh cached states (supervisor, Homebrew Menu title) */
void plat_sys_disarm(void);           /* the selection moved: a row waiting for a second A forgets it */
/* The status row when no action spoke ("" for nothing): a pending restart ("... applies after Reboot Game"),
 * else on the Debug tab the dev server's address. which: PLAT_SYS_*, or -1 on a game tab. */
const char* plat_sys_status(int which);

void plat_menu_frame(void);
void plat_uptime_text(char* out, int n); /* "uptime 1:23:45" since the app started */ /* from the frame hook: runs the options menu while it is open */
void plat_footer_text(char* out, int n, const char* left); /* left text + the uptime right-aligned (40 columns) */
void plat_console_row(int row, const char* text); /* 1-based row of the 40x30 bottom console, whole line (caller holds the console lock) */
void plat_console_row_color(int row, const char* text, int color); /* the same in an ANSI colour (36 = cyan; 0 = default) */
void plat_console_row_seg(int row, const char* text, int color, int c0, int c1); /* only columns c0..c1-1 (0-based) in the colour */
int plat_console_ready(void);                     /* the bottom console exists */

/* input.c: key source for the modal menu (scripted or real), edge-tracked. */
uint32_t plat_input_modal_poll(void);    /* scans, returns held; scripted steps advance one per call */
void plat_input_menu_closed(void);       /* keys still held at close stay hidden from the game until released */

#endif
