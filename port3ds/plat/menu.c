/* Bottom screen: HUD, the scrolling log and the menus.
 *
 * One 40x30 libctru console (layout at the LOG_FIRST define below): a HUD block on top,
 * the scrolling log in the middle, a build row at the bottom. The HUD refreshes twice a
 * second with trylock only (the game thread never waits); the HUD option (off, FPS only,
 * full) decides what it shows. The Options menu or the
 * updater screen covers the screen; the log keeps collecting in a buffer and the close
 * repaints everything from the buffers, changed lines only, so there is no blank frame.
 * Touching the HUD rows (they show an [Options] label when there is room) opens Options.
 *
 * The Options menu (plat/options_menu.c: tabs Settings, the game's pages, Debug) opens with SELECT or by
 * touching the HUD rows; ZL + SELECT opens it at the Debug tab while Debug mode is on (plat.h plat_debug).
 * The game is paused while it is open. This file has the platform's rows of the Settings and Debug tabs
 * (Reboot Game, the exits, Debug mode; log level, dev server, supervisor, warp), see plat_sys_rows.
 *
 * Test aid: switch shotbottom=N saves the bottom screen as shots/bNNNNN.ppm
 * every N ticks (game frames, and menu polls while the Options menu is open).
 */
#include <stdio.h>
#include <sys/stat.h>
#include <string.h>

#include "options_internal.h"
#include <malloc.h>

#include <3ds.h>

#include "ctrdk/fbtext.h"
#include "ctrdk/supervisor.h"
#include "plat/gpu.h"
#include "plat/hud.h"
#include "plat/input.h"
#include "plat_internal.h"
#include "port3ds_build.h"

extern u32 __ctru_heap_size, __ctru_linear_heap_size;
#define VRAM_TOTAL_KB 6144

static int s_console_up;
static volatile int s_reset_request;
static char s_warp_map[16], s_warp_bero[16];
static volatile int s_warp_pending;
static const char* const* s_maps;
static int s_map_count, s_map_index;
static PlatHudStats s_stats;
static uint32_t s_last_hud_ms, s_last_frames, s_last_presented;
static float s_fps;
static PrintConsole s_console;

/* Screen layout (1-based rows of the 40x30 console):
 *   1-5    HUD: frame rate and frame time, CPU and GPU times, RAM, VRAM, QTM
 *   6-8    blank, a line of '-', blank
 *   9-26   the log (18 rows, scrolling)
 *   27-29  blank, a line of '-', blank
 *   30     the build (version, build number, region) and the uptime on the right
 * HUD off blanks rows 1-5 (the touch label stays on row 1); the separators and row 30 stay. */
#define COLS 40
static void footer_row(void);
#define HUD_ROWS 5
#define LOG_ROWS 28 /* rows of log text kept; the last LOG_VIS are on the screen */
#define LOG_FIRST (HUD_ROWS + 4)
#define LOG_LAST 26
#define LOG_VIS (LOG_LAST - LOG_FIRST + 1)
#define FOOT_FIRST 27

/* The console writes the bottom frame buffer with the CPU (write-back cache). Normally the game's frames flush
 * it (C3D_FrameEnd flushes the whole linear heap), but while the game thread is paused (updater, menus) no frame
 * runs, so a draw stays in the cache and the screen shows the old picture. Flushes the bottom buffer only. */
static void present_bottom(void) {
    u16 w, h;
    u8* fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h);
    GSPGPU_FramebufferFormat fmt = gfxGetScreenFormat(GFX_BOTTOM);
    u32 bpp = fmt == GSP_RGBA8_OES ? 4 : fmt == GSP_BGR8_OES ? 3 : 2;
    if (fb != NULL) {
        GSPGPU_FlushDataCache(fb, (u32)w * h * bpp);
    }
}

static int s_menu_mode;
static volatile int s_console_halted; /* plat_console_halt ran: nothing draws any more */
static int s_upd, s_upd_draw, s_upd_prev_menu; /* the updater screen is up; it is drawing; a menu was open under it */

/* What the screen should show, kept as text so a menu can cover it and the close can
 * repaint it exactly: the HUD's lines and the last LOG_ROWS rows of the log
 * (wrapped at 40 columns; the last one is the row being written). */
static char s_hud_line[HUD_ROWS][COLS + 1];
static char s_log[LOG_ROWS][COLS + 1];
static int s_log_col; /* characters in the last row */
static char s_build_row[COLS + 1];
static char s_map_rows[2][COLS + 1]; /* plat_hud_set_map: rows 6 and 8 */
static char s_notice[COLS + 1]; /* plat_notice: the player's message on row 29, "" when none */
static uint32_t s_notice_until;  /* plat_uptime_ms() when it goes */
static const char k_dashes[] = "----------------------------------------";
/* What is on the screen for rows 1-30 as far as at() knows: a line is rewritten only when it differs. Row 0 of an entry is '\1' when unknown. */
static char s_shadow[30][COLS + 1];

static void log_window(void) {
    consoleSetWindow(&s_console, 1, LOG_FIRST, COLS, LOG_VIS); /* libctru window and cursor coordinates are 1-based */
    s_console.cursorX = s_log_col + 1; /* the next text continues the last row, at the bottom */
    s_console.cursorY = LOG_VIS;
}

static unsigned char s_shadow_col[30]; /* the colour each row was written in (0 = the default) */
static unsigned short s_shadow_seg[30]; /* the coloured column range of the row (start | end << 8), 0 = whole row */

static void ansi_col(int col) {
    if (col >= 100) {
        printf("\x1b[%dm", col - 100 + 60); /* bright: 90-97 (libctru CONSOLE_COLOR_FG_BRIGHT) */
    } else {
        printf("\x1b[%dm", col);
    }
}

/* Writes one padded line of the 30-row screen without disturbing the log's
 * window or cursor, unless it is already there. Caller holds the console lock. row is 1-based.
 * col: 0 = the default colour, else an ANSI foreground colour code (e.g. 36 = cyan; +100 = the bright one).
 * c0..c1 (0-based columns, end exclusive): only that part in the colour; c0 == c1 == 0: the whole row. */
static void at_seg(int row, const char* text, int col, int c0, int c1) {
    if (s_console_halted) {
        return; /* plat_quit: GSP closes soon, no write to the frame buffer */
    }
    if (s_upd && !s_upd_draw) {
        return; /* the updater screen owns the rows */
    }
    char buf[COLS + 1];
    snprintf(buf, sizeof(buf), "%-40.40s", text);
    if (c1 > COLS) {
        c1 = COLS;
    }
    if (c0 < 0 || c0 >= c1) {
        c0 = c1 = 0;
    }
    unsigned short seg = (unsigned short)(c0 | c1 << 8);
    if (strcmp(buf, s_shadow[row - 1]) == 0 && s_shadow_col[row - 1] == (unsigned char)col && s_shadow_seg[row - 1] == seg) {
        return;
    }
    memcpy(s_shadow[row - 1], buf, sizeof(buf));
    s_shadow_col[row - 1] = (unsigned char)col;
    s_shadow_seg[row - 1] = seg;
    int wx = s_console.windowX, wy = s_console.windowY, ww = s_console.windowWidth, wh = s_console.windowHeight;
    int cx = s_console.cursorX, cy = s_console.cursorY;
    consoleSetWindow(&s_console, 1, 1, COLS, 30);
    s_console.cursorX = 1;
    s_console.cursorY = row;
    if (col == 0) {
        fputs(buf, stdout);
    } else if (seg == 0) {
        ansi_col(col);
        fputs(buf, stdout);
        fputs("\x1b[0m", stdout);
    } else {
        fwrite(buf, 1, (size_t)c0, stdout);
        ansi_col(col);
        fwrite(buf + c0, 1, (size_t)(c1 - c0), stdout);
        fputs("\x1b[0m", stdout);
        fputs(buf + c1, stdout);
    }
    consoleSetWindow(&s_console, wx, wy, ww, wh);
    s_console.cursorX = cx;
    s_console.cursorY = cy;
}

static void at_col(int row, const char* text, int col) { at_seg(row, text, col, 0, 0); }

static void at(int row, const char* text) { at_col(row, text, 0); }

/* The whole normal screen from the buffers, changed lines only; the log window is set again.
 * Caller holds the console lock. */
static void repaint(int force) {
    if (force) {
        memset(s_shadow, 1, sizeof(s_shadow)); /* every row is written, whatever at() believes is there */
    }
    for (int r = 0; r < HUD_ROWS; r++) {
        at(1 + r, s_hud_line[r]);
    }
    at(HUD_ROWS + 1, s_map_rows[0]);
    at(HUD_ROWS + 2, k_dashes);
    at(HUD_ROWS + 3, s_map_rows[1]);
    for (int r = LOG_FIRST; r <= LOG_LAST; r++) {
        at(r, s_log[LOG_ROWS - 1 - (LOG_LAST - r)]);
    }
    at(FOOT_FIRST, "");
    at(FOOT_FIRST + 1, k_dashes);
    at(FOOT_FIRST + 2, s_notice);
    footer_row();
    log_window();
    for (int r = LOG_FIRST - 1; r < LOG_LAST; r++) {
        s_shadow[r][0] = 1; /* the log scrolls again */
    }
}

/* "<left>   uptime 1:23:45": the left text and the uptime right-aligned in 40 columns (every bottom screen's
 * last row). */
void plat_footer_text(char* out, int n, const char* left) {
    char up[24];
    plat_uptime_text(up, (int)sizeof(up));
    int ul = (int)strlen(up);
    snprintf(out, (size_t)n, "%-*.*s%s", COLS - ul, COLS - ul - 1, left, up);
}

/* Row 30 of the normal screen: the build row and the uptime. Caller holds the console lock. */
static void footer_row(void) {
    char row[COLS + 8];
    plat_footer_text(row, (int)sizeof(row), s_build_row);
    at(FOOT_FIRST + 3, row);
}

void plat_console_init(void) {
    if (s_console_up) {
        return;
    }
    consoleInit(GFX_BOTTOM, &s_console);
    {
        /* "v<version> #<n> <region>": the version without its "+<hash>" part, the build number without the hash
         * (owner: the version number is the useful part). The uptime is added on the right by footer_row(). */
        const char* b = plat_build_string();
        int n = 0;
        while (b[n] != '\0' && b[n] != ' ') {
            n++;
        }
        const char* v = PORT3DS_VERSION;
        int vn = 0;
        while (v[vn] != '\0' && v[vn] != '+') {
            vn++;
        }
#ifndef PORT3DS_REGION_NAME
#define PORT3DS_REGION_NAME "?"
#endif
        snprintf(s_build_row, sizeof(s_build_row), "v%.*s %.*s %s", vn, v, n, b, PORT3DS_REGION_NAME);
    }
    memset(s_shadow, 1, sizeof(s_shadow));
    s_console_up = 1;
    s_log_col = 0;
    repaint(0);
    s_console.cursorY = 1; /* boot lines fill the window from its top */
    plat_log_console_ready();
}

/* plat_quit, before the GPU goes down: the log writer thread must not print to the console after gfxExit (every
 * printed line ends in gfxFlushBuffers, an IPC call on the closed GSP session; Azahar logged six "svc 0x32" errors
 * on Reboot Game, where no menu covered the screen). Log lines still go to the row buffer, the file and the socket.
 * Waits at most 0.2 s for a print in progress. */
void plat_console_halt(void) {
    for (int i = 0; i < 40 && !plat_console_trylock(); i++) {
        svcSleepThread(5000000LL);
        if (i == 39) {
            s_console_halted = 1; /* the lock holder is stuck: stop new prints anyway */
            return;
        }
    }
    s_console_halted = 1;
    plat_console_unlock();
}

/* The console writer (plat/log.c) hands every log text here, under the console lock.
 * It always goes into the row buffer; it reaches the screen only when no menu covers it. */
void plat_console_log(const char* s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\r') {
            continue;
        }
        if (c == '\n' || s_log_col >= COLS) {
            memmove(s_log[0], s_log[1], sizeof(s_log) - sizeof(s_log[0]));
            s_log[LOG_ROWS - 1][0] = '\0';
            s_log_col = 0;
            if (c == '\n') {
                continue;
            }
        }
        s_log[LOG_ROWS - 1][s_log_col++] = (c >= 32 && c < 127) ? c : '?';
        s_log[LOG_ROWS - 1][s_log_col] = '\0';
    }
    if (!s_menu_mode && !s_console_halted) {
        fwrite(s, 1, n, stdout);
        fflush(stdout);
        for (int r = LOG_FIRST - 1; r < LOG_LAST; r++) {
            s_shadow[r][0] = 1; /* the console scrolled: the screen text is no longer known */
        }
        if (s_upd) {
            present_bottom(); /* no game frame flushes it while the updater has the game paused */
        }
    }
}

/* A menu opens (on): it covers the whole screen and the log goes to the buffer only.
 * Closed (off): the screen is repainted from the buffers, changed lines only.
 * Caller holds the console lock. */
void plat_console_menu_mode(int on) {
    if (!s_console_up || s_menu_mode == on) {
        return;
    }
    if (s_upd) {
        s_upd_prev_menu = on; /* the updater screen stays; the menu state returns with the old screen */
        return;
    }
    s_menu_mode = on;
    if (!on) {
        repaint(0);
    }
}

/* A HUD line: remembered, and drawn unless a menu covers the screen. */
static void hud_line(int row, const char* text) {
    snprintf(s_hud_line[row - 1], sizeof(s_hud_line[0]), "%-40.40s", text);
    if (!s_menu_mode && !s_upd) {
        at(row, text);
    }
}

/* The map rows (game/maphud_ttyd.c): remembered, and drawn unless a menu covers the screen. The game thread calls
 * this when the text changes; the console lock is only tried. */
int plat_hud_set_map(const char* row6, const char* row8) {
    if (!s_console_up || !plat_console_trylock()) {
        return 0;
    }
    snprintf(s_map_rows[0], sizeof(s_map_rows[0]), "%.40s", row6);
    snprintf(s_map_rows[1], sizeof(s_map_rows[1]), "%.40s", row8);
    if (!s_menu_mode && !s_upd) {
        at(HUD_ROWS + 1, s_map_rows[0]);
        at(HUD_ROWS + 3, s_map_rows[1]);
    }
    plat_console_unlock();
    return 1;
}

#define NOTICE_MS 120000u

/* The notice row: remembered, and drawn unless a menu covers the screen. Caller holds the console lock. */
static void notice_row(void) {
    if (s_console_up && !s_menu_mode && !s_upd) {
        at(FOOT_FIRST + 2, s_notice);
    }
}

void plat_notice(const char* text) {
    PLOG_I("notice: %s", text);
    if (s_console_halted) {
        return;
    }
    int locked = s_console_up;
    if (locked) {
        plat_console_lock();
    }
    snprintf(s_notice, sizeof(s_notice), "%s", text);
    s_notice_until = plat_uptime_ms() + NOTICE_MS;
    notice_row();
    if (locked) {
        plat_console_unlock();
    }
}

/* The console lock, but bounded: the updater must not depend on a thread that holds it (one that crashed or
 * hangs). 0 = not taken after 200 ms; the caller goes on without it. */
static int console_lock_bounded(void) {
    for (int i = 0; i < 200; i++) {
        if (plat_console_trylock()) {
            return 1;
        }
        svcSleepThread(1000000LL);
    }
    return 0;
}

/* What the updater view has on the screen (text and kind per row), so a redraw writes changed rows only. */
static char s_upd_rows[30][COLS + 1];
static uint8_t s_upd_kinds[30];
static int s_upd_valid;

/* The updater screen (devupdate) owns the whole bottom screen while on: it is cleared, and the log, the HUD
 * and a menu only fill their buffers (s_menu_mode, at() refuses rows). The view is drawn by the CPU straight
 * into the frame buffer (ctrdk fbtext: no stdio lock, no GSP call). Off repaints exactly what was there
 * before from the buffers. Called from the updater thread. */
void plat_updater_screen(int on) {
    if (!s_console_up || s_console_halted) {
        return;
    }
    int locked = console_lock_bounded();
    if (on && !s_upd) {
        s_upd_prev_menu = s_menu_mode;
        s_menu_mode = 1; /* the log goes to its buffer only */
        s_upd = 1;
        s_upd_valid = 0;
        FbText t;
        if (fbtext_begin(CTRDK_FB_BOTTOM, &t)) {
            fbtext_clear(&t);
            fbtext_flush(&t);
        }
    } else if (!on && s_upd) {
        s_upd = 0;
        s_menu_mode = s_upd_prev_menu;
        if (!s_menu_mode) {
            repaint(1);
        } else {
            for (int r = 0; r < 30; r++) {
                s_shadow[r][0] = 1; /* the menu draws itself again */
            }
        }
        present_bottom();
    }
    if (locked) {
        plat_console_unlock();
    }
    if (!on && s_menu_mode) {
        plat_options_menu_redraw();
    }
}

void plat_updater_lines(const char* lines, const uint8_t* kinds, int rows, int recovery) {
    static int s_was_recovery;
    if (s_console_halted) {
        return;
    }
    if (recovery && !s_was_recovery) {
        s_was_recovery = 1;
        s_upd_valid = 0; /* the crash screen drew the bottom */
    }
    if (!recovery && (!s_console_up || !s_upd)) {
        return;
    }
    FbText t;
    if (!fbtext_begin(CTRDK_FB_BOTTOM, &t)) {
        return;
    }
    if (rows > 30) {
        rows = 30;
    }
    for (int r = 0; r < rows; r++) {
        const char* text = lines + r * (COLS + 1);
        if (s_upd_valid && s_upd_kinds[r] == kinds[r] && strcmp(s_upd_rows[r], text) == 0) {
            continue;
        }
        snprintf(s_upd_rows[r], sizeof(s_upd_rows[r]), "%s", text);
        s_upd_kinds[r] = kinds[r];
        fbtext_line(&t, r, text, kinds[r]);
    }
    s_upd_valid = 1;
    fbtext_flush(&t);
    if (!recovery) {
        plat_menu_shot_tick(); /* test aid: shotbottom=N also counts the updater's redraws */
    }
}

void plat_console_row(int row, const char* text) { at(row, text); }
void plat_console_row_color(int row, const char* text, int color) { at_col(row, text, color); }
void plat_console_row_seg(int row, const char* text, int color, int c0, int c1) { at_seg(row, text, color, c0, c1); }
int plat_console_ready(void) { return s_console_up; }

int plat_reset_requested(void) {
    if (s_reset_request) {
        s_reset_request--; /* held for a few frames, as a button press is */
        return 1;
    }
    return 0;
}

void plat_set_map_list(const char* const* maps, int count) {
    s_maps = maps;
    s_map_count = count;
}

void plat_request_warp(const char* map, const char* bero) {
    snprintf(s_warp_map, sizeof(s_warp_map), "%s", map);
    snprintf(s_warp_bero, sizeof(s_warp_bero), "%s", bero != NULL ? bero : "");
    __atomic_store_n(&s_warp_pending, 1, __ATOMIC_RELEASE);
    PLOG_I("menu: warp to %s %s", s_warp_map, s_warp_bero);
}

int plat_take_warp_request(char* map, uint32_t map_size, char* bero, uint32_t bero_size) {
    if (!__atomic_exchange_n(&s_warp_pending, 0, __ATOMIC_ACQ_REL)) {
        return 0;
    }
    snprintf(map, map_size, "%s", s_warp_map);
    snprintf(bero, bero_size, "%s", s_warp_bero);
    return 1;
}

/* ---- The platform's rows of the Options menu's Settings and Debug tabs (plat/options_menu.c draws them) ----
 *
 * Reboot Game: the GameCube reset button. The menu holds the reset button for a few frames (plat_reset_requested,
 * read by PADRead as OSGetResetButtonState), so the game's own reset path runs (mariost.c: press and release set
 * resetType; L_gcResetCheck blanks the screen, stops sound and the disc thread and waits for the memory card),
 * then OSResetSystem (game/os.c) relaunches this title through plat_exit_now(REBOOT_GAME) (the chainloader to self: the CIA
 * starts again; a 3dsx goes back to the Homebrew Launcher, which may start it again). As on the GameCube, the game
 * ignores the button where it does so itself (battleDisableHResetCheck). The relaunch reads options.txt again, so a
 * setting that needs a restart (Debug mode, Dev server) applies.
 * Exit to Home Screen: options saved, the card queue drained, then the normal exit (plat_quit: render thread, GPU,
 * update server, SD writes, log, then exit() and the APT teardown). A CIA returns to the HOME Menu; a 3dsx can only
 * return to the Homebrew Launcher that started it.
 * Exit to Homebrew Menu: a 3dsx does the normal exit (back to the Homebrew Launcher); a CIA jumps to the Homebrew
 * Launcher loader title when it is installed (aptSetChainloader, done by aptExit at the exit), else the row says
 * "not available". */
static int s_armed = -1; /* the Settings row waiting for its second A */
static int s_hb_state = -1; /* CIA: 1 the Homebrew Launcher title is installed, 0 not; -1 not looked yet */
static u64 s_hb_tid;
/* Titles that start the Homebrew Launcher (installed CIAs, SD card). */
static const u64 k_hb_titles[] = {
    0x000400000D921E00ULL, /* "Homebrew Launcher" loader (hblauncher_loader) */
};
static CtrdkSvStatus s_sv; /* the supervisor's state when the Debug tab was entered or after an install */
static int s_sv_known;

void plat_sys_disarm(void) { s_armed = -1; }

/* Settings rows that end the game: a first A arms the row (it shows "A again"), the second runs it. */
static int confirm(int row, int dir) {
    if (dir != 0) {
        return 0;
    }
    if (s_armed == row) {
        s_armed = -1;
        return 1;
    }
    s_armed = row;
    plat_options_menu_status("Press A again to confirm, B to cancel");
    return 0;
}

static void hb_lookup(void) {
    if (s_hb_state >= 0 || envIsHomebrew()) {
        return;
    }
    s_hb_state = 0;
    if (R_FAILED(amInit())) {
        return;
    }
    for (unsigned i = 0; i < sizeof(k_hb_titles) / sizeof(k_hb_titles[0]) && !s_hb_state; i++) {
        AM_TitleEntry e;
        u64 tid = k_hb_titles[i];
        if (R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, &tid, &e))) {
            s_hb_state = 1;
            s_hb_tid = tid;
        }
    }
    amExit();
}

/* The clean exit: what a HOME Menu close does, after the options and any save in progress are written.
 * chain_tid: a title for APT to start when this one has ended (0: none). Does not return. */
static void leave(u64 chain_tid, const char* what) {
    PLOG_I("menu: %s", what);
    plat_options_save();
    for (int i = 0; i < 1000 && plat_save_busy(); i++) {
        svcSleepThread(10000000LL); /* the card thread finishes the write in progress: up to 10 s */
    }
    if (chain_tid != 0) {
        /* the exit controller sets the chainloader in its last state (E9) */
        plat_exit_now(PLAT_EXIT_CHAINLOAD, PLAT_EXIT_RESTART, PLAT_EXIT_T_TITLE, chain_tid, NULL);
    }
    plat_exit_now(PLAT_EXIT_HOME_EXIT, PLAT_EXIT_HAPPY, PLAT_EXIT_T_NONE, 0, NULL);
}

static const char* debug_mode_name(void) {
    if (PLAT_RETAIL_BUILD) {
        return "off";
    }
    static const char* const k_names[] = {"auto", "on", "off"};
    int v = plat_opt_get(PLAT_OPT_KEY_DEBUGMODE, PLAT_OPT_DEBUG_AUTO);
    return k_names[v >= 0 && v <= 2 ? v : 0];
}
/* The Debug mode asked for differs from the one this launch booted in: the rest of it applies at the next start. */
static int debug_pending(void) { return !PLAT_RETAIL_BUILD && plat_debug_wanted() == plat_retail_booted(); }
static int devupdate_pending(void) { return plat_debug() && plat_devupdate_wanted() != plat_devupdate_enabled(); }
/* the Resolution option differs from the mode in force and the change cannot apply at run time (GC Wide from another
 * boot mode, or the other way; the switch resmode= wins over the option) */
static int resmode_pending(void) {
    return !plat_switch_has("resmode") && plat_gpu_resmode_needs_reboot(plat_opt_get(PLAT_OPT_KEY_RESMODE, PLAT_OPT_RES_GC));
}

static void v_reboot(char* o, int n) {
    snprintf(o, (size_t)n, "%s",
             s_armed == 0                             ? "A again"
             : debug_pending() || devupdate_pending() || resmode_pending() ? "needed"
                                                      : "");
}
void plat_options_reboot_game(void) {
    PLOG_I("menu: Reboot Game (the reset button)");
    s_reset_request = 4;
    plat_options_menu_close();
}
static void a_reboot(int dir) {
    if (confirm(0, dir)) {
        plat_options_reboot_game();
    }
}
static void v_exit_home(char* o, int n) {
    snprintf(o, (size_t)n, "%s", s_armed == 1 ? "A again" : envIsHomebrew() ? "via hbmenu" : "");
}
static void a_exit_home(int dir) {
    if (confirm(1, dir)) {
        leave(0, "exit to the HOME Menu");
    }
}
static void v_exit_hb(char* o, int n) {
    hb_lookup();
    snprintf(o, (size_t)n, "%s",
             !envIsHomebrew() && s_hb_state != 1 ? "not available"
             : s_armed == 2                      ? "A again"
                                                 : "");
}
static void a_exit_hb(int dir) {
    hb_lookup();
    if (!envIsHomebrew() && s_hb_state != 1) {
        if (dir == 0) {
            plat_options_menu_status("Homebrew Launcher title not installed");
        }
        return;
    }
    if (confirm(2, dir)) {
        leave(envIsHomebrew() ? 0 : s_hb_tid, "exit to the Homebrew Menu");
    }
}
static void v_debug(char* o, int n) { snprintf(o, (size_t)n, "< %s >", debug_mode_name()); }
static void a_debug(int dir) {
    if (PLAT_RETAIL_BUILD) {
        plat_options_menu_status("Retail build: Debug mode is always off");
        return;
    }
    int v = plat_opt_get(PLAT_OPT_KEY_DEBUGMODE, PLAT_OPT_DEBUG_AUTO);
    plat_opt_set(PLAT_OPT_KEY_DEBUGMODE, (v + (dir < 0 ? 2 : 1)) % 3); /* plat_debug_option_changed: off at once */
    if (plat_debug_forced()) {
        plat_options_menu_status("Stored; a debug= switch decides now");
    }
}

static void v_logsd(char* o, int n) {
    snprintf(o, (size_t)n, "< %s >%s", plat_opt_get(PLAT_OPT_KEY_LOGSD, 0) ? "on" : "off",
             (plat_opt_get(PLAT_OPT_KEY_LOGSD, 0) != 0) != plat_log_sd_on() ? " (next start)" : "");
}
static void a_logsd(int dir) {
    (void)dir;
    plat_opt_set(PLAT_OPT_KEY_LOGSD, !plat_opt_get(PLAT_OPT_KEY_LOGSD, 0));
    plat_options_save(); /* the next start reads it */
    if (plat_switch_has("logsd")) {
        plat_options_menu_status("Stored; the logsd switch decides now");
    }
}

static const char* const s_level_names[] = {"error", "warn", "info", "debug"};
static void v_loglevel(char* o, int n) { snprintf(o, (size_t)n, "< %s >", s_level_names[plat_log_level() & 3]); }
static void a_loglevel(int dir) { plat_log_set_level((plat_log_level() + (dir < 0 ? 3 : 1)) % 4); }
static void v_screenlog(char* o, int n) { snprintf(o, (size_t)n, "< %s >", s_level_names[plat_log_screen_level() & 3]); }
static void a_screenlog(int dir) {
    plat_log_set_screen_level((plat_log_screen_level() + (dir < 0 ? 3 : 1)) % 4);
    plat_opt_set(PLAT_OPT_KEY_SCREENLOG, plat_log_screen_level());
    plat_options_save();
    if (plat_switch_has("screenlog")) {
        plat_options_menu_status("Stored; the screenlog switch decides at the next start");
    }
}
static void v_hudfull(char* o, int n) {
    snprintf(o, (size_t)n, "< %s >", opt_get_hud_mode() == PLAT_OPT_HUD_FULL ? "on" : "off");
}
static void a_hudfull(int dir) {
    (void)dir;
    plat_opt_set(PLAT_OPT_KEY_HUD, opt_get_hud_mode() == PLAT_OPT_HUD_FULL ? PLAT_OPT_HUD_FPS : PLAT_OPT_HUD_FULL);
}
static void v_devserver(char* o, int n) { snprintf(o, (size_t)n, "< %s >", plat_devupdate_wanted() ? "on" : "off"); }
static void a_devserver(int dir) {
    (void)dir;
    plat_opt_set(PLAT_OPT_KEY_DEVUPDATE, !plat_devupdate_wanted());
    plat_options_save(); /* now: the next start (a HOME Menu start too) reads it */
}

/* The ctr-devkit supervisor (docs/archive/CTR_DEVKIT_PLAN.md "Supervisor"), the Luma module that restarts the game for
 * the PC: A installs (or updates) it from the CIA put in the queue folder with `devupdate.py files put`, or removes
 * it. The boot switch svinstall does the same install without the console (plat/boot.c). */
#define SV_CIA "sdmc:/3ds/ttyd/queue/ctrdk-supervisor.cia"
static void sv_refresh(void) {
    ctrdk_supervisor_status(&s_sv); /* AM and PM calls: on entry to the tab and after an action, not every draw */
    s_sv_known = 1;
}
static void v_supervisor(char* o, int n) {
    if (!s_sv_known && !plat_supervisor_link()) {
        /* Opt-in (switch supervisor): no AM, PM or process-list call just for drawing this row */
        snprintf(o, (size_t)n, "off (switch supervisor)");
        return;
    }
    if (!s_sv_known) {
        sv_refresh();
    }
    /* boot safety (ctr-devkit "Supervisor: boot safety"): blocked after a start that never returned or a
     * failed preflight; "no route" when only a NAND title (not used without sv_nand) or an SD file without
     * Luma's external-modules option is there */
    snprintf(o, (size_t)n, "%s",
             s_sv.blocked ? "blocked" : s_sv.running ? "running" : s_sv.installed ? "installed"
             : (s_sv.sd_cxi || s_sv.nand_installed) ? "no route" : "not installed");
}
static void a_supervisor(int dir) {
    if (dir != 0) {
        return;
    }
    CtrdkSvResult res;
    u64 tid = 0;
    sv_refresh();
    int was = s_sv.installed || s_sv.sd_cxi || s_sv.nand_installed; /* remove also clears a block */
    APT_GetProgramID(&tid);
    if (was) {
        ctrdk_supervisor_uninstall(&res);
    } else {
        ctrdk_supervisor_install(SV_CIA, tid, 0, &res);
        if (res.stage == NULL && plat_supervisor_link()) {
            ctrdk_supervisor_ensure(); /* opted in (switch supervisor): enable and start it */
        }
    }
    char msg[41];
    snprintf(msg, sizeof(msg), "%s: %s %08lx%s", was ? "remove" : "install", res.stage ? res.stage : "ok",
             (unsigned long)res.result, res.reboot_needed ? " (reboot)" : "");
    plat_options_menu_status(msg);
    PLOG_I("menu: supervisor %s", msg);
    sv_refresh();
}
/* The supervisor's power-on start (ctr-devkit "Power-on start": a Luma3DS ExHeader override of the HOME Menu;
 * default off; escapes: SELECT at boot, L+R at boot, sdmc:/3ds/ctrdk/noautostart). */
static int s_as_state = -2; /* -2 not read yet */
static void v_autostart(char* o, int n) {
    if (s_as_state == -2) {
        char why[160];
        s_as_state = plat_supervisor_link() ? ctrdk_supervisor_autostart(-1, why, sizeof(why)) : -1;
    }
    snprintf(o, (size_t)n, "< %s >", s_as_state == 1 ? "on" : s_as_state == 0 ? "off" : "n/a");
}
static void a_autostart(int dir) {
    (void)dir;
    if (!plat_supervisor_link()) {
        return;
    }
    char why[200];
    int want = s_as_state == 1 ? 0 : 1;
    int r = ctrdk_supervisor_autostart(want, why, sizeof(why));
    s_as_state = r < 0 ? ctrdk_supervisor_autostart(-1, why + 100, 100) : r;
    plat_options_menu_status(r < 0 ? "autostart refused (see the log)" : want ? "autostart on" : "autostart off");
    PLOG_I("menu: supervisor autostart %s: %d %s", want ? "on" : "off", r, why);
}
static void v_warpto(char* o, int n) {
    snprintf(o, (size_t)n, "%s", s_map_count ? s_maps[s_map_index] : "(no list yet)");
}
static void a_warpto(int dir) {
    if (s_map_count) {
        s_map_index = (s_map_index + (dir < 0 ? s_map_count - 1 : 1)) % s_map_count;
    }
}
static void a_warpnow(int dir) {
    if (dir == 0 && s_map_count) {
        snprintf(s_warp_map, sizeof(s_warp_map), "%s", s_maps[s_map_index]);
        s_warp_bero[0] = '\0';
        __atomic_store_n(&s_warp_pending, 1, __ATOMIC_RELEASE);
        plat_options_menu_close();
        PLOG_I("menu: warp to %s", s_warp_map);
    }
}
static void a_relaunch(int dir) {
    if (dir == 0) {
        plat_relaunch();
    }
}

static const PlatSysRow k_settings_rows[] = {
    {"Reboot Game",
     "As the GameCube reset button: the game finishes a save in progress and starts again. Settings marked "
     "'needed' apply then.",
     v_reboot, a_reboot},
    {"Exit to Home Screen",
     "Saves the options and closes the game, as the HOME Menu's Close does. A 3dsx returns to the Homebrew Menu.",
     v_exit_home, a_exit_home},
    {"Exit to Homebrew Menu",
     "3dsx: closes the game. CIA: closes it and starts the Homebrew Launcher title, when it is installed.", v_exit_hb,
     a_exit_hb},
    {"Debug mode",
     "auto: on in development builds. Off: no log, dev server, supervisor link, watchdog, test switches or Debug tab.",
     v_debug, a_debug},
};
static const PlatSysRow k_debug_rows[] = {
    {"Log level", "What latest.log and the live log keep: error, warn, info or debug.", v_loglevel,
     a_loglevel},
    {"Screen log level",
     "What the bottom screen log shows (default warn): error, warn, info or debug. The log files and live log keep the Log level.",
     v_screenlog, a_screenlog},
    {"Log to SD card",
     "Writes latest.log on the card (default off). The log always goes to RAM and the live log; the PC reads the RAM "
     "log over devupdate. A crash writes crash.txt and crashlog.txt either way. Applies at the next start.",
     v_logsd, a_logsd},
    {"HUD full stats", "The HUD's full view: frame times, heap, VRAM and QTM rows (the HUD setting 'full').", v_hudfull,
     a_hudfull},
    {"Dev server",
     "Unattended access (devupdate, TCP 5050), kept in options.txt, so a HOME Menu start has it too.", v_devserver,
     a_devserver},
    {"Luma module",
     "ctr-devkit supervisor (SD file, Luma external modules on). A: install from queue/ctrdk-supervisor.cia, or "
     "remove (also clears a block). Boot switches svinstall, svuninstall, svclear.",
     v_supervisor, a_supervisor},
    {"Luma module autostart",
     "Start the supervisor at power-on (default off). Needs a HOME Menu ExHeader dump. Escapes: SELECT or L+R at "
     "power-on, sdmc:/3ds/ctrdk/noautostart.",
     v_autostart, a_autostart},
    {"Warp to", "The map for Warp now. Warping can break the story: not in a save you care about.", v_warpto,
     a_warpto},
    {"Warp now", "Goes to the map above at once.", NULL, a_warpnow},
    {"Relaunch now", "Restarts at once with the current switches (as devupdate.py restart).", NULL, a_relaunch},
};

const PlatSysRow* plat_sys_rows(int which, int* count) {
    if (which == PLAT_SYS_SETTINGS) {
        *count = (int)(sizeof(k_settings_rows) / sizeof(k_settings_rows[0]));
        return k_settings_rows;
    }
    *count = (int)(sizeof(k_debug_rows) / sizeof(k_debug_rows[0]));
    return k_debug_rows;
}

void plat_sys_tab_entered(int which) {
    if (which == PLAT_SYS_DEBUG) {
        s_sv_known = 0; /* looked up again at the first draw */
        s_as_state = -2;
    }
}

const char* plat_sys_status(int which) {
    static char s_line[41];
    if (debug_pending() && !plat_debug_forced()) {
        return which == PLAT_SYS_SETTINGS ? "Debug mode applies after Reboot Game" : "";
    }
    if (devupdate_pending()) {
        return which >= 0 ? "Dev server applies after Reboot Game" : "";
    }
    if (resmode_pending()) {
        return which >= 0 ? "Resolution applies after Reboot Game" : "";
    }
    if (which == PLAT_SYS_DEBUG && plat_devupdate_enabled()) {
        char addr[24];
        plat_devupdate_address(addr, sizeof(addr));
        snprintf(s_line, sizeof(s_line), "Dev server: %s", addr[0] ? addr : "no network address");
        return s_line;
    }
    return "";
}

int plat_menu_input(uint32_t held, uint32_t down) {
    if (plat_options_menu_is_open()) {
        return 1; /* opened this frame; the frame hook runs it */
    }
    int open = 0, debug_tab = 0;
    if (down & PLAT_KEY_TOUCH) {
        touchPosition tp;
        hidTouchRead(&tp);
        open = tp.py < 8 * HUD_ROWS; /* the HUD rows */
    }
    if (down & PLAT_KEY_SELECT) {
        open = 1;
        debug_tab = plat_debug() && (held & PLAT_KEY_ZL); /* ZL + SELECT: straight to the Debug tab */
    }
    if (!open) {
        return 0;
    }
    if (debug_tab) {
        plat_options_menu_open_debug();
    } else {
        plat_options_menu_open();
    }
    return plat_options_menu_is_open();
}

/* "uptime 1:23:45": time since the app started (svcGetSystemTick, plat_uptime_ms). For the HUD (refreshed twice a
 * second, so no work of its own per frame) and the Options menu's title row. */
void plat_uptime_text(char* out, int n) {
    uint32_t s = plat_uptime_ms() / 1000u;
    snprintf(out, (size_t)n, "uptime %lu:%02lu:%02lu", (unsigned long)(s / 3600u), (unsigned long)(s / 60u % 60u),
             (unsigned long)(s % 60u));
}

void plat_hud_frame(const PlatHudStats* stats) {
    s_stats = *stats;
    plat_set_map_name(stats->map);
    uint32_t now = plat_uptime_ms();
    if (now - s_last_hud_ms < 500) {
        return;
    }
    uint32_t dt = now - s_last_hud_ms;
    s_fps = dt ? (float)(stats->frames - s_last_frames) * 1000.0f / (float)dt : 0.0f;
    uint32_t presented = plat_gpu_present_count();
    float drawn_fps = dt ? (float)(presented - s_last_presented) * 1000.0f / (float)dt : 0.0f;
    s_last_presented = presented;
    s_last_hud_ms = now;
    s_last_frames = stats->frames;
    if (!s_console_up || !plat_console_trylock()) {
        return;
    }
    int mode = opt_get_hud_mode();
    if (mode == PLAT_OPT_HUD_FULL && plat_retail()) {
        mode = PLAT_OPT_HUD_FPS; /* retail mode: no heap walk (mallinfo), VRAM probe or timing rows */
    }
    char l[HUD_ROWS][96] = {"", "", "", "", ""};
    if (mode != PLAT_OPT_HUD_OFF) {
        snprintf(l[0], sizeof(l[0]), "%4.1f fps  %4.1f ms", (double)s_fps, s_fps > 0.0f ? 1000.0 / (double)s_fps : 0.0);
        if (mode == PLAT_OPT_HUD_FULL) {
            size_t n = strlen(l[0]);
            snprintf(l[0] + n, sizeof(l[0]) - n, " drawn %4.1f", (double)drawn_fps);
            PlatGpuPace pace;
            plat_gpu_pace(&pace); /* Debug mode: images that reached the screen (plat/gpu.c "pace" line) */
            if (pace.vblanks != 0) {
                n = strlen(l[0]);
                snprintf(l[0] + n, sizeof(l[0]) - n, " shown %4.1f",
                         (double)((float)pace.shown * 59.83f / (float)pace.vblanks));
            }
        }
    }
    if (mode == PLAT_OPT_HUD_FULL) {
        snprintf(l[1], sizeof(l[1]), "cpu %5.1fms gpu %5.1fms rnd %4.1fms", (double)s_stats.frame_us / 1000.0,
                 (double)s_stats.gpu_us / 1000.0, (double)s_stats.render_us / 1000.0);
        {
            PlatGpuPace pace;
            plat_gpu_pace(&pace);
            if (pace.vblanks != 0) { /* game frame end to the screen, ms */
                size_t n = strlen(l[1]);
                snprintf(l[1] + n, sizeof(l[1]) - n, " lat%3lu", (unsigned long)(pace.lat_avg_us / 1000u));
            }
        }
        static unsigned long heap_u, lin_u;
        static uint32_t s_heap_ms;
        if (!s_heap_ms || now - s_heap_ms >= 4000) {
            struct mallinfo mi = mallinfo();
            heap_u = (unsigned long)mi.uordblks >> 20;
            lin_u = (__ctru_linear_heap_size - linearSpaceFree()) >> 20;
            s_heap_ms = now;
        }
        unsigned long heap_t = __ctru_heap_size >> 20, lin_t = __ctru_linear_heap_size >> 20;
        snprintf(l[2], sizeof(l[2]), "heap%3lu/%luM%3lu%% lin%3lu/%luM%3lu%%", heap_u, heap_t,
                 heap_t ? heap_u * 100 / heap_t : 0, lin_u, lin_t, lin_t ? lin_u * 100 / lin_t : 0);
        uint32_t qused, qtotal, qpool;
        plat_qtm_usage_live(&qused, &qtotal, &qpool); /* live textures, not the reserved pool */
        if (qtotal) {
            snprintf(l[4], sizeof(l[4]), "QTM %lu/%lu KiB %lu%%", (unsigned long)(qused >> 10), (unsigned long)(qtotal >> 10),
                     (unsigned long)((uint64_t)qused * 100 / qtotal));
        } else {
            snprintf(l[4], sizeof(l[4]), "QTM: off");
        }
        unsigned long vfree = vramSpaceFree() / 1024, vused = VRAM_TOTAL_KB - vfree;
        static unsigned long s_big;
        static uint32_t s_big_ms;
        if (now - s_big_ms >= 4000) {
            s_big = plat_gpu_vram_largest_kb(); /* probes with vramAlloc: not every refresh */
            s_big_ms = now;
        }
        snprintf(l[3], sizeof(l[3]), "vram%5lu/%luK%3lu%% big %luK", vused, (unsigned long)VRAM_TOTAL_KB,
                 vused * 100 / VRAM_TOTAL_KB, s_big);
    }
    /* the touch hint on row 1, where the line leaves room */
    if (strlen(l[0]) <= 30) {
        char head[sizeof(l[0])];
        memcpy(head, l[0], sizeof(head));
        snprintf(l[0], sizeof(l[0]), "%-31.31s[Options]", head);
    }
    for (int r = 0; r < HUD_ROWS; r++) {
        hud_line(1 + r, l[r]);
    }
    if (!s_menu_mode && !s_upd) {
        footer_row(); /* the uptime at the bottom right (a menu draws its own last row) */
    }
    if (s_notice[0] != '\0' && (int32_t)(now - s_notice_until) >= 0) {
        s_notice[0] = '\0'; /* plat_notice: its time is up */
        notice_row();
    }
    plat_console_unlock();
}

static void clear_menu(void) {
    if (!s_console_up) {
        return;
    }
    plat_console_lock(); /* the repaint must happen: wait for the log writer */
    plat_console_menu_mode(0);
    plat_console_unlock();
}

/* From the frame hook (plat/input.c): the Options menu runs here, so the
 * game thread (and game time) stands still while it is open. Closed: one flag test. */
void plat_menu_frame(void) {
    if (!plat_options_menu_is_open()) {
        return;
    }
    plat_options_menu_run();
    clear_menu();
    s_last_hud_ms = 0;
}

/* shotbottom=N: the bottom framebuffer as a PPM, every N ticks, at most 60. */
void plat_menu_shot_tick(void) {
    static int every = -1, ticks, taken;
    if (every < 0) {
        every = plat_switch_int("shotbottom", 0);
    }
    if (every <= 0 || !s_console_up || ++ticks % every != 0 || taken >= 60) {
        return;
    }
    u16 w, h;
    u8* fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h); /* column major, bottom row first */
    int bpp = gfxGetScreenFormat(GFX_BOTTOM) == GSP_BGR8_OES ? 3 : 2;
    char path[48];
    snprintf(path, sizeof(path), "shots/b%05d.ppm", ticks);
    mkdir("shots", 0777);
    FILE* f = fb ? fopen(path, "wb") : NULL;
    if (f == NULL) {
        return;
    }
    plat_console_lock();
    fprintf(f, "P6\n%u %u\n255\n", (unsigned)h, (unsigned)w);
    for (unsigned y = 0; y < w; y++) {
        for (unsigned x = 0; x < h; x++) {
            const u8* px = fb + ((size_t)x * w + (w - 1 - y)) * (size_t)bpp;
            unsigned r, g, b;
            if (bpp == 3) {
                b = px[0]; g = px[1]; r = px[2];
            } else {
                unsigned c = px[0] | (px[1] << 8);
                r = ((c >> 11) & 31) * 255 / 31; g = ((c >> 5) & 63) * 255 / 63; b = (c & 31) * 255 / 31;
            }
            fputc((int)r, f); fputc((int)g, f); fputc((int)b, f);
        }
    }
    plat_console_unlock();
    fclose(f);
    taken++;
    plat_pause_dump(ticks);
    PLOG_I("shotbottom: %s menu=%d", path, s_menu_mode);
}
