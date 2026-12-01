/* Scene list in one boot (tests; docs/PORT_3DS_TESTING.md, "Scene list and live changes").
 *
 *   scenes=<scene>;<scene>;...   scenedwell=F (frames per scene, default 300)
 *
 * A scene is <map>[,<bero>] or "battle" (the battle of setup 1 on gon_02, as the hw_baseline scene "battle") or
 * "battle:<map>:<setup>". The first scene is entered by the switch warp (vi.c warp_switch: the map= switch is replaced by
 * the first scene, story= and party= apply as for map=). Each later scene is entered the way the map= warp and the debug
 * menu enter a map: seqSetSeq(SEQ_MAP_CHANGE) from the field (a battle is ended first, with BATTLE_SEQ_END as the sweep
 * does). For a battle scene add btlauto=perfect (the tools do).
 *
 * Log lines (the parser, tools/port3ds/hw_baseline.py parse_scenes, reads them):
 *   scene K/N: <scene> at game frame F       the warp to scene K was started (frame F)
 *   scene K/N: up at game frame F            scene K is running (map in SEQ_GAME, or the battle set up): the dwell counts from here
 *   scenes: done at game frame F             the last dwell is over; the game stays where it is
 *   scene K/N: <scene> did not come up ...   a warning; the list goes on after 900 frames
 *
 * Cost when the switch is off: one load and a branch per game frame. */
#include <stdio.h>
#include <string.h>

#include "battle/battle.h"
#include "driver/seqdrv.h"
#include "mario/mariost.h"
#include "plat/plat.h"
#include "test_mode.h"

#define SCENES_MAX 24
#define SCENE_LEN 24
#define UP_TIMEOUT 900
#define END_TIMEOUT 900

typedef struct {
    char text[SCENE_LEN]; /* as written, for the log */
    char map[16];
    char bero[16];
    char battle[16]; /* "" or the setup word */
} Scene;

static Scene s_scene[SCENES_MAX];
static int s_n, s_k;       /* scenes, index of the current one */
static int s_state = -1;   /* -1 unread, 0 off, 1 first warp pending (vi.c), 2 waiting for up, 3 dwelling, 4 ending a battle, 5 done */
static u32 s_since;        /* frame the current state began */
static u32 s_dwell = 300;
static int s_btl_asked;

static void parse_scene(Scene* sc, const char* t) {
    memset(sc, 0, sizeof(*sc));
    snprintf(sc->text, sizeof(sc->text), "%.23s", t);
    if (strncmp(t, "battle", 6) == 0 && (t[6] == '\0' || t[6] == ':')) {
        snprintf(sc->map, sizeof(sc->map), "gon_02");
        snprintf(sc->battle, sizeof(sc->battle), "1");
        if (t[6] == ':') { /* battle:<map>:<setup> */
            const char* m = t + 7;
            const char* c = strchr(m, ':');
            size_t n = c != NULL ? (size_t)(c - m) : strlen(m);
            if (n > 0 && n < sizeof(sc->map)) {
                memcpy(sc->map, m, n);
                sc->map[n] = '\0';
            }
            if (c != NULL && c[1] != '\0') {
                snprintf(sc->battle, sizeof(sc->battle), "%.15s", c + 1);
            }
        }
        return;
    }
    {
        const char* comma = strchr(t, ',');
        size_t n = comma != NULL ? (size_t)(comma - t) : strlen(t);
        if (n >= sizeof(sc->map)) {
            n = sizeof(sc->map) - 1;
        }
        memcpy(sc->map, t, n);
        sc->map[n] = '\0';
        if (comma != NULL) {
            snprintf(sc->bero, sizeof(sc->bero), "%.15s", comma + 1);
        }
    }
}

static void scenes_read(void) {
    char v[256];
    char* p;
    s_state = 0;
    if (!plat_switch_value("scenes", v, sizeof(v)) || v[0] == '\0') {
        return;
    }
    s_dwell = (u32)plat_switch_int("scenedwell", 300);
    if (s_dwell < 60) {
        s_dwell = 60;
    }
    for (p = v; *p != '\0' && s_n < SCENES_MAX;) {
        char* semi = strchr(p, ';');
        if (semi != NULL) {
            *semi = '\0';
        }
        if (p[0] != '\0') {
            parse_scene(&s_scene[s_n++], p);
        }
        p = semi != NULL ? semi + 1 : p + strlen(p);
    }
    if (s_n > 0) {
        s_state = 1;
        PLOG_I("scenes: %d scenes, %lu frames each", s_n, (unsigned long)s_dwell);
    }
}

/* vi.c warp_switch: the first scene stands in for map=<map>[,<bero>]. 0 if there is no scene list. */
int tst_scenes_first(const char** map, const char** bero) {
    if (s_state < 0) {
        scenes_read();
    }
    if (s_state != 1) {
        return 0;
    }
    *map = s_scene[0].map;
    *bero = s_scene[0].bero;
    return 1;
}

static int scene_up(const Scene* sc) {
    if (gp == NULL) {
        return 0;
    }
    if (sc->battle[0] != '\0') {
        return seqGetSeq() == SEQ_BATTLE && _battleWorkPointer != NULL && gp->inBattle;
    }
    return seqGetSeq() == SEQ_GAME && strcmp(gp->currentMapName, sc->map) == 0;
}

static void begin_wait(u32 frame) {
    s_state = 2;
    s_since = frame;
    s_btl_asked = 0;
}

/* Once per game frame (vi.c frame_hooks, after warp_switch); warped: the switch warp has been issued. */
void tst_scenes_frame(u32 frame, int warped) {
    Scene* sc;
    if (__builtin_expect(s_state <= 0, 1)) {
        if (s_state == 0) {
            return;
        }
        scenes_read();
        if (s_state <= 0) {
            return;
        }
    }
    if (s_state == 5) {
        return;
    }
    if (s_state == 1) {
        if (!warped) {
            return;
        }
        s_k = 0;
        PLOG_I("scene 1/%d: %s at game frame %lu", s_n, s_scene[0].text, (unsigned long)frame);
        begin_wait(frame);
    }
    sc = &s_scene[s_k];
    if (s_state == 2) {
        if (sc->battle[0] != '\0' && !s_btl_asked && seqGetSeq() == SEQ_GAME && strcmp(gp->currentMapName, sc->map) == 0) {
            tst_battle_request(sc->battle, 60); /* test_gallery.c: the battle starts after 60 frames on the map */
            s_btl_asked = 1;
        }
        if (scene_up(sc)) {
            PLOG_I("scene %d/%d: up at game frame %lu", s_k + 1, s_n, (unsigned long)frame);
            s_state = 3;
            s_since = frame;
        } else if (frame - s_since > UP_TIMEOUT) {
            PLOG_W("scene %d/%d: %s did not come up in %d frames (sequence %d); going on", s_k + 1, s_n, sc->text, UP_TIMEOUT,
                   (int)seqGetSeq());
            s_state = 3;
            s_since = frame - s_dwell; /* no dwell for a scene that never came up */
        }
        return;
    }
    if (s_state == 3) {
        int over = frame - s_since >= s_dwell;
        if (sc->battle[0] != '\0' && seqGetSeq() != SEQ_BATTLE && frame - s_since > 2) {
            over = 1; /* the battle ended by itself */
        }
        if (!over) {
            return;
        }
        if (s_k + 1 >= s_n) {
            PLOG_I("scenes: done at game frame %lu", (unsigned long)frame);
            s_state = 5;
            return;
        }
        s_state = 4;
        s_since = frame;
    }
    if (s_state == 4) { /* leave a battle, then warp */
        int seq = seqGetSeq();
        if (seq == SEQ_BATTLE) {
            if (_battleWorkPointer != NULL && gp->inBattle && frame - s_since > 1) {
                _battleWorkPointer->flags |= BATTLE_SEQ_END; /* the flag the game sets itself when BattleMain finishes */
            }
            if (frame - s_since < END_TIMEOUT) {
                return;
            }
            PLOG_W("scene %d/%d: the battle did not end in %d frames; stopping the list", s_k + 1, s_n, END_TIMEOUT);
            s_state = 5;
            return;
        }
        if (seq != SEQ_GAME) {
            if (frame - s_since < END_TIMEOUT) {
                return;
            }
            PLOG_W("scene %d/%d: not in the field after %d frames (sequence %d); stopping the list", s_k + 1, s_n, END_TIMEOUT, seq);
            s_state = 5;
            return;
        }
        s_k++;
        sc = &s_scene[s_k];
        /* seed hook: the rngseed branch's `seed=` re-seeds the game's random generator here, the same call as at the first
         * warp, so every scene starts from the same generator state */
        PLOG_I("scene %d/%d: %s at game frame %lu", s_k + 1, s_n, sc->text, (unsigned long)frame);
        seqSetSeq(SEQ_MAP_CHANGE, sc->map, sc->bero[0] != '\0' ? sc->bero : NULL);
        begin_wait(frame);
    }
}
