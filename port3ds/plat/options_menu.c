/* Player options menu: the generic tabbed list UI (see include/plat/options.h).
 *
 * Tabs, left to right: the platform's Settings tab (plat/menu.c rows: Reboot Game, the exits, Debug mode, then
 * any game item on PLAT_OPT_PAGE_SETTINGS), one tab per page of the game's list, and the platform's Debug tab
 * (plat/menu.c rows, then game items on PLAT_OPT_PAGE_DEBUG), which is there only while Debug mode is on.
 *
 * Bottom console rows (1-based, 40 columns; the menu covers the whole screen
 * while it is open, and the HUD and log come back on close, see plat/menu.c):
 *   1-2      the tab bar over two rows (tabs that do not fit on row 1 go on row 2), the current tab in [brackets]
 *   3        the current tab's full title, [Close] button
 *   4        blank
 *   5-24     the tab's options, one row each (label, value); the selected option in cyan
 *            (20 options visible; scrolls when there are more)
 *   26-28    help for the selected row (platform rows, and game items that have help)
 *   29       status: the result of the last action, else a pending-restart note
 *   30       key help, the uptime on the right ("uptime 1:23:45")
 * A tab can be a tree page (PlatOptTree, include/plat/options.h): the rows are the game's list at the current
 * depth, A may open a row as the next list, B goes up one level (and closes the menu at the first list).
 * Keys: L/R tab, Up/Down move, Left/Right change a value, A changes it too
 * (or runs an action), B or SELECT closes. Touch: tap a tab, tap a row to
 * select and change it (as A), tap [Close] to close.
 *
 * The menu runs as a loop inside the frame hook, so the game thread stands
 * still and game time does not advance; the loop keeps the system alive
 * (HOME, sleep) through plat_frame_poll and holds the watchdog. Closed, it costs nothing.
 */
#include <stdio.h>
#include <string.h>

#include "options_internal.h"
#include "plat/audio.h"
#include "plat/input.h"
#include "plat_internal.h"

#define TITLE_ROW 3  /* rows 1-2: the tab bar */
#define FIRST_ROW 5  /* row 4 stays blank, under the title row */
#define VISIBLE 20   /* options on the screen: rows 5-24, one row each */
#define SEL_COLOR 136 /* bright cyan: printed as 96 (36 + 100 marks the bright variant) */
#define TAB_COLOR 132 /* bright green: the current tab */
#define HELP_ROW 26
#define HELP_ROWS 3
#define STATUS_ROW 29
#define MAX_TAB_ROWS 128 /* a tree list can be long (60 battles in one area) */
#define MAX_TABS 12

enum { ENT_ITEM, ENT_SYS, ENT_TREE };
typedef struct {
    int kind; /* ENT_SYS: a platform row (plat_sys_rows), ENT_ITEM: a game item, ENT_TREE: a row of the tab's tree */
    int idx;
} Entry;

static int s_open;
static int s_tab, s_sel, s_scroll;
static int s_redraw;
static Entry s_ent[MAX_TAB_ROWS]; /* the current tab's rows */
static int s_ent_n;
static char s_note[41];
static int s_path[PLAT_TREE_MAX_DEPTH + 1], s_depth; /* the open tree list: the rows opened to reach it */
static int s_up_sel[PLAT_TREE_MAX_DEPTH + 1], s_up_scroll[PLAT_TREE_MAX_DEPTH + 1]; /* the cursor of each level above */
static int s_item_armed = -1; /* a game ACTION item waiting for its second A (its index in the item list) */
static int s_bar_x0[MAX_TABS], s_bar_x1[MAX_TABS]; /* tab bar columns (0-based, end exclusive) for touch */
static int s_bar_row[MAX_TABS];                    /* tab bar row (1 or 2) for touch */

static int page_count(const PlatOptMenu* m) {
    int n = 0;
    while (m->pages != NULL && m->pages[n] != NULL) {
        n++;
    }
    return n;
}

static int tab_count(const PlatOptMenu* m) {
    int n = page_count(m) + 2;
    return n > MAX_TABS ? MAX_TABS : n;
}
static int debug_tab(const PlatOptMenu* m) { return tab_count(m) - 1; }
static int tab_visible(const PlatOptMenu* m, int t) { return t != debug_tab(m) || plat_debug(); }

/* The game page of a tab, or PLAT_OPT_PAGE_SETTINGS / _DEBUG for the platform's tabs. */
static int tab_page(const PlatOptMenu* m, int t) {
    return t == 0 ? PLAT_OPT_PAGE_SETTINGS : t == debug_tab(m) ? PLAT_OPT_PAGE_DEBUG : t - 1;
}

static const char* tab_title(const PlatOptMenu* m, int t) {
    int p = tab_page(m, t);
    return p == PLAT_OPT_PAGE_SETTINGS ? "Settings" : p == PLAT_OPT_PAGE_DEBUG ? "Debug" : m->pages[p];
}

static const PlatOptTree* tab_tree(const PlatOptMenu* m, int t) {
    int p = tab_page(m, t);
    return p >= 0 && m->trees != NULL ? m->trees[p] : NULL;
}

static void build_tab(const PlatOptMenu* m) {
    s_ent_n = 0;
    int page = tab_page(m, s_tab);
    const PlatOptTree* tree = tab_tree(m, s_tab);
    if (tree != NULL) {
        int n = tree->count(s_path, s_depth);
        for (int i = 0; i < n && s_ent_n < MAX_TAB_ROWS; i++) {
            s_ent[s_ent_n++] = (Entry){ENT_TREE, i};
        }
    }
    if (page < 0) {
        int n = 0;
        plat_sys_rows(page == PLAT_OPT_PAGE_SETTINGS ? PLAT_SYS_SETTINGS : PLAT_SYS_DEBUG, &n);
        for (int i = 0; i < n && s_ent_n < MAX_TAB_ROWS; i++) {
            s_ent[s_ent_n++] = (Entry){ENT_SYS, i};
        }
    }
    for (int i = 0; i < m->item_count && s_ent_n < MAX_TAB_ROWS; i++) {
        if (m->items[i].page == page) {
            s_ent[s_ent_n++] = (Entry){ENT_ITEM, i};
        }
    }
    if (s_sel >= s_ent_n) {
        s_sel = s_ent_n ? s_ent_n - 1 : 0;
    }
}

static void enter_tab(const PlatOptMenu* m, int t) {
    s_tab = t;
    s_sel = 0;
    s_scroll = 0;
    s_depth = 0;
    s_note[0] = '\0';
    plat_sys_disarm();
    s_item_armed = -1;
    int page = tab_page(m, t);
    if (page < 0) {
        plat_sys_tab_entered(page == PLAT_OPT_PAGE_SETTINGS ? PLAT_SYS_SETTINGS : PLAT_SYS_DEBUG);
    }
    build_tab(m);
}

static int count_names(const PlatOptItem* it) {
    int n = 0;
    while (it->names != NULL && it->names[n] != NULL) {
        n++;
    }
    return n;
}

static void open_at(int debug) {
    const PlatOptMenu* m = plat_options_menu();
    if (m == NULL) {
        PLOG_W("options: no option list registered");
        return;
    }
    s_open = 1;
    s_redraw = 1;
    int t = debug ? debug_tab(m) : s_tab; /* else the tab of the last visit */
    if (t < 0 || t >= tab_count(m) || !tab_visible(m, t)) {
        t = 0;
    }
    enter_tab(m, t);
}

void plat_options_menu_open(void) { open_at(0); }
void plat_options_menu_open_debug(void) { open_at(1); }
void plat_options_menu_close(void) { s_open = 0; }
void plat_options_menu_status(const char* text) { snprintf(s_note, sizeof(s_note), "%s", text); }
int plat_options_menu_is_open(void) { return s_open; }
void plat_options_menu_redraw(void) { s_redraw = 1; }

static void put_color(int row, const char* text, int color) {
    plat_console_row_color(row, text, color);
    if (text[0] != '\0') {
        PLOG_D("options: screen row %2d |%s|", row, text); /* loglevel=3: the menu as drawn, for tests without a capture */
    }
}

static void put(int row, const char* text) {
    plat_console_row(row, text);
    if (text[0] != '\0') {
        PLOG_D("options: screen row %2d |%s|", row, text); /* loglevel=3: the menu as drawn, for tests without a capture */
    }
}

/* Rows 1-2: " Settings Ctrl Display ...", the current tab between '[' and ']' (the separators); tabs that do
 * not fit on row 1 continue on row 2. */
static void draw_tabs(const PlatOptMenu* m) {
    char line[2][41];
    memset(line, ' ', sizeof(line));
    line[0][40] = line[1][40] = '\0';
    int r = 0, x = 0, prev_cur = 0;
    for (int t = 0; t < tab_count(m); t++) {
        s_bar_x0[t] = s_bar_x1[t] = -1;
        s_bar_row[t] = 0;
        if (!tab_visible(m, t)) {
            continue;
        }
        const char* name = tab_title(m, t); /* full names: the bar has two rows */
        int len = (int)strlen(name);
        if (x + 1 + len > 39 && r == 0) { /* keep a column for the closing ']' */
            if (prev_cur && x < 40) {
                line[0][x] = ']';
            }
            r = 1;
            x = 0;
            prev_cur = 0;
        }
        if (x + 1 + len > 40) {
            break; /* no room on two rows: the tab is reached with L/R only */
        }
        line[r][x] = t == s_tab ? '[' : prev_cur ? ']' : ' ';
        memcpy(line[r] + x + 1, name, (size_t)len);
        s_bar_x0[t] = x;
        s_bar_x1[t] = x + 1 + len;
        s_bar_row[t] = r + 1;
        x += 1 + len;
        prev_cur = t == s_tab;
    }
    if (prev_cur && x < 40) {
        line[r][x] = ']';
    }
    for (int rr = 0; rr < 2; rr++) {
        int c0 = 0, c1 = 0;
        if (s_tab < MAX_TABS && s_bar_row[s_tab] == rr + 1) {
            c0 = s_bar_x0[s_tab];
            c1 = s_bar_x1[s_tab] + 1; /* the name and its closing ']' */
        }
        plat_console_row_seg(rr + 1, line[rr], c1 > c0 ? TAB_COLOR : 0, c0, c1);
        if (line[rr][0] != '\0') {
            PLOG_D("options: screen row %2d |%s|", rr + 1, line[rr]);
        }
    }
}

static void row_text(const PlatOptMenu* m, const Entry* e, int selected, char* line, int n) {
    char val[24] = "";
    char lab[24];
    const char* label;
    if (e->kind == ENT_TREE) {
        lab[0] = val[0] = '\0';
        tab_tree(m, s_tab)->row(s_path, s_depth, e->idx, lab, (int)sizeof(lab), val, (int)sizeof(val));
        label = lab;
    } else if (e->kind == ENT_SYS) {
        int cnt = 0;
        const PlatSysRow* r = &plat_sys_rows(tab_page(m, s_tab) == PLAT_OPT_PAGE_SETTINGS ? PLAT_SYS_SETTINGS
                                                                                          : PLAT_SYS_DEBUG,
                                             &cnt)[e->idx];
        label = r->label;
        if (r->value != NULL) {
            r->value(val, (int)sizeof(val));
        }
    } else {
        const PlatOptItem* it = &m->items[e->idx];
        label = it->label;
        if (it->kind == PLAT_OPT_CHOICE) {
            snprintf(val, sizeof(val), "< %s >", it->names[plat_opt_get(it->key, it->def)]);
        } else if (it->kind == PLAT_OPT_RANGE) {
            snprintf(val, sizeof(val), "< %d%s >", plat_opt_get(it->key, it->def), it->suffix ? it->suffix : "");
        } else if (it->kind == PLAT_OPT_ACTION && s_item_armed == e->idx) {
            snprintf(val, sizeof(val), "A again");
        }
    }
    snprintf(line, (size_t)n, "%c %-21.21s %-16.16s", selected ? '>' : ' ', label, val);
}

/* The help text in up to HELP_ROWS lines, broken at spaces. */
static void draw_help(const char* text) {
    const char* p = text != NULL ? text : "";
    for (int r = 0; r < HELP_ROWS; r++) {
        char line[41];
        while (*p == ' ') {
            p++;
        }
        int len = (int)strlen(p);
        if (len > 40) {
            len = 40;
            while (len > 0 && p[len] != ' ') {
                len--;
            }
            if (len == 0) {
                len = 40;
            }
        }
        memcpy(line, p, (size_t)len);
        line[len] = '\0';
        put(HELP_ROW + r, line);
        p += len;
    }
}

static void draw(const PlatOptMenu* m) {
    if (!plat_console_ready() || !plat_console_trylock()) {
        return; /* try again next loop */
    }
    s_redraw = 0;
    plat_console_menu_mode(1);
    char line[48];
    draw_tabs(m);
    memset(line, ' ', 40);
    line[40] = '\0';
    char buf[48];
    snprintf(buf, sizeof(buf), " %s", tab_title(m, s_tab));
    if (tab_tree(m, s_tab) != NULL) {
        char sub[32] = "";
        tab_tree(m, s_tab)->title(s_path, s_depth, sub, (int)sizeof(sub));
        if (sub[0] != '\0') {
            snprintf(buf, sizeof(buf), " %s > %s", tab_title(m, s_tab), sub);
        }
    }
    memcpy(line, buf, strlen(buf) < 30 ? strlen(buf) : 30);
    memcpy(line + 31, "[ Close ]", 9);
    put(TITLE_ROW, line);
    put(FIRST_ROW - 1, "");
    for (int r = 0; r < VISIBLE; r++) {
        int k = s_scroll + r, row = FIRST_ROW + r;
        if (k >= s_ent_n) {
            put(row, "");
            continue;
        }
        row_text(m, &s_ent[k], k == s_sel, line, (int)sizeof(line));
        put_color(row, line, k == s_sel ? SEL_COLOR : 0);
    }
    put(FIRST_ROW + VISIBLE, "");
    const char* help = NULL;
    if (s_sel < s_ent_n && s_ent[s_sel].kind == ENT_TREE) {
        const PlatOptTree* tr = tab_tree(m, s_tab);
        help = tr->help != NULL ? tr->help(s_path, s_depth, s_ent[s_sel].idx) : NULL;
    } else if (s_sel < s_ent_n && s_ent[s_sel].kind == ENT_SYS) {
        int cnt = 0;
        help = plat_sys_rows(tab_page(m, s_tab) == PLAT_OPT_PAGE_SETTINGS ? PLAT_SYS_SETTINGS : PLAT_SYS_DEBUG,
                             &cnt)[s_ent[s_sel].idx]
                   .help;
    } else if (s_sel < s_ent_n) {
        help = m->items[s_ent[s_sel].idx].help;
    }
    draw_help(help);
    int page = tab_page(m, s_tab);
    put(STATUS_ROW, s_note[0] != '\0' ? s_note
                    : plat_sys_status(page == PLAT_OPT_PAGE_SETTINGS ? PLAT_SYS_SETTINGS
                                      : page == PLAT_OPT_PAGE_DEBUG  ? PLAT_SYS_DEBUG
                                                                     : -1));
    {
        char foot[48];
        plat_footer_text(foot, (int)sizeof(foot), "L/R Up/Dn </> A B close"); /* the uptime at the bottom right */
        put(30, foot);
    }
    plat_console_unlock();
}

/* A row of the tab's tree: ask the game; it can open the row as the next list or close the menu. */
static void step_tree(const PlatOptMenu* m, const Entry* e, int dir) {
    s_note[0] = '\0';
    int r = tab_tree(m, s_tab)->act(s_path, s_depth, e->idx, dir, s_note, (int)sizeof(s_note));
    if (r == PLAT_TREE_CLOSE) {
        s_open = 0;
    } else if (r == PLAT_TREE_OPEN && s_depth < PLAT_TREE_MAX_DEPTH) {
        s_up_sel[s_depth] = s_sel;
        s_up_scroll[s_depth] = s_scroll;
        s_path[s_depth++] = e->idx;
        s_sel = 0;
        s_scroll = 0;
        build_tab(m);
    }
}

/* B in a tree list: up one level, the cursor back on the row that was opened. 1 when it did. */
static int tree_up(const PlatOptMenu* m) {
    if (tab_tree(m, s_tab) == NULL || s_depth == 0) {
        return 0;
    }
    s_depth--;
    s_note[0] = '\0';
    build_tab(m);
    s_sel = s_up_sel[s_depth] < s_ent_n ? s_up_sel[s_depth] : 0;
    s_scroll = s_up_scroll[s_depth];
    return 1;
}

static void step_value(const PlatOptMenu* m, const Entry* e, int dir) {
    if (e->kind == ENT_TREE) {
        step_tree(m, e, dir);
        return;
    }
    if (e->kind == ENT_SYS) {
        int cnt = 0;
        const PlatSysRow* r = &plat_sys_rows(tab_page(m, s_tab) == PLAT_OPT_PAGE_SETTINGS ? PLAT_SYS_SETTINGS
                                                                                          : PLAT_SYS_DEBUG,
                                             &cnt)[e->idx];
        s_note[0] = '\0';
        if (r->act != NULL) {
            r->act(dir); /* may set the status line or close the menu */
        }
        return;
    }
    const PlatOptItem* it = &m->items[e->idx];
    if (it->kind == PLAT_OPT_ACTION) {
        if (dir != 0 || it->action == NULL) {
            return; /* A or a touch only */
        }
        s_note[0] = '\0';
        if (s_item_armed == e->idx) {
            s_item_armed = -1;
            it->action(1, s_note, (int)sizeof(s_note)); /* may close the menu (a restart) */
        } else if (it->action(0, s_note, (int)sizeof(s_note))) {
            s_item_armed = e->idx;
        }
        return;
    }
    if (it->kind == PLAT_OPT_RESET) {
        if (dir >= 0) {
            for (int i = 0; i < m->item_count; i++) {
                const PlatOptItem* o = &m->items[i];
                if (o->page == it->page && o->key != NULL) {
                    plat_opt_set(o->key, o->def);
                }
            }
            snprintf(s_note, sizeof(s_note), "%s: defaults restored", tab_title(m, s_tab));
        }
        return;
    }
    s_note[0] = '\0';
    int v = plat_opt_get(it->key, it->def);
    if (it->kind == PLAT_OPT_CHOICE) {
        int n = count_names(it);
        v = (v + (dir < 0 ? n - 1 : 1)) % n;
    } else {
        int st = it->step > 0 ? it->step : 1;
        if (dir == 0) { /* A: forward, wrapping */
            v = v + st > it->max ? it->min : v + st;
        } else {
            v += dir * st;
            v = v < it->min ? it->min : v > it->max ? it->max : v;
        }
    }
    plat_opt_set(it->key, v);
}

static void select_row(int row) {
    if (row < 0 || row >= s_ent_n) {
        return;
    }
    if (row != s_sel) {
        plat_sys_disarm();
        s_item_armed = -1;
        s_note[0] = '\0';
    }
    s_sel = row;
    if (s_sel < s_scroll) {
        s_scroll = s_sel;
    }
    if (s_sel >= s_scroll + VISIBLE) {
        s_scroll = s_sel - VISIBLE + 1;
    }
}

/* The next visible tab in direction dir (the Debug tab is skipped while Debug mode is off). */
static void turn_tab(const PlatOptMenu* m, int dir) {
    int n = tab_count(m), t = s_tab;
    for (int i = 0; i < n; i++) {
        t = (t + n + dir) % n;
        if (tab_visible(m, t)) {
            break;
        }
    }
    enter_tab(m, t);
}

/* One frame of menu input. down: PLAT_KEY_* pressed this frame (with repeats). */
static void handle(const PlatOptMenu* m, uint32_t down) {
    if ((down & PLAT_KEY_B) && !(down & PLAT_KEY_SELECT) && tree_up(m)) {
        s_redraw = 1;
        return;
    }
    if (down & (PLAT_KEY_B | PLAT_KEY_SELECT)) {
        s_open = 0;
        return;
    }
    if (down & PLAT_KEY_L) {
        turn_tab(m, -1);
    }
    if (down & PLAT_KEY_R) {
        turn_tab(m, 1);
    }
    if (down & PLAT_KEY_DUP) {
        select_row(s_sel > 0 ? s_sel - 1 : s_ent_n - 1);
    }
    if (down & PLAT_KEY_DDOWN) {
        select_row(s_sel + 1 < s_ent_n ? s_sel + 1 : 0);
    }
    if (s_ent_n > 0) {
        Entry e = s_ent[s_sel];
        if (down & PLAT_KEY_DLEFT) {
            step_value(m, &e, -1);
        }
        if (down & PLAT_KEY_DRIGHT) {
            step_value(m, &e, 1);
        }
        if (down & PLAT_KEY_A) {
            step_value(m, &e, 0);
        }
    }
    s_redraw = 1;
}

static void handle_touch(const PlatOptMenu* m) {
    touchPosition tp;
    hidTouchRead(&tp);
    int row = tp.py / 8 + 1; /* console row, 1-based */
    int col = tp.px / 8;     /* 0-based */
    if (row == 1 || row == 2) {
        for (int t = 0; t < tab_count(m); t++) {
            if (s_bar_row[t] == row && s_bar_x0[t] >= 0 && col >= s_bar_x0[t] && col <= s_bar_x1[t]) {
                enter_tab(m, t);
                s_redraw = 1;
                break;
            }
        }
    } else if (row == TITLE_ROW) {
        if (col >= 30) {
            s_open = 0;
        }
    } else if (row >= FIRST_ROW && row < FIRST_ROW + VISIBLE) {
        int k = s_scroll + (row - FIRST_ROW);
        if (k < s_ent_n) {
            select_row(k);
            Entry e = s_ent[k];
            step_value(m, &e, 0);
            s_redraw = 1;
        }
    }
}

void plat_options_menu_run(void) {
    const PlatOptMenu* m = plat_options_menu();
    if (m == NULL || !s_open) {
        s_open = 0;
        return;
    }
    PLOG_I("options: menu open (game paused), tab %s", tab_title(m, s_tab));
    plat_set_phase("options menu");
    plat_pause_begin();
    uint32_t prev = plat_input_modal_poll(); /* the opening key may still be down */
    int rep[4] = {0, 0, 0, 0};
    static const uint32_t rep_keys[4] = {PLAT_KEY_DUP, PLAT_KEY_DDOWN, PLAT_KEY_DLEFT, PLAT_KEY_DRIGHT};
    int polls = 0;
    while (s_open) {
        if (!tab_visible(m, s_tab)) {
            enter_tab(m, 0); /* Debug mode went off */
            s_redraw = 1;
        }
        if (++polls % 60 == 0) {
            s_redraw = 1; /* once a second: the uptime, and the platform tabs' live states (server address, supervisor) */
        }
        if (s_redraw) {
            draw(m);
        }
        svcSleepThread(16666667);
        if (!plat_frame_poll()) {
            plat_options_save();
            plat_shutdown();
        }
        uint32_t held = plat_input_modal_poll();
        uint32_t down = held & ~prev;
        prev = held;
        for (int i = 0; i < 4; i++) {
            if (held & rep_keys[i]) {
                rep[i]++;
                if (rep[i] > 20 && rep[i] % 4 == 0) {
                    down |= rep_keys[i];
                }
            } else {
                rep[i] = 0;
            }
        }
        if (down) {
            handle(m, down);
        }
        if (hidKeysDown() & KEY_TOUCH) {
            handle_touch(m);
        }
        plat_options_tick();
    }
    plat_sys_disarm();
    s_item_armed = -1;
    plat_options_save();
    plat_input_menu_closed();
    plat_pause_end();
    PLOG_I("options: menu closed");
}
