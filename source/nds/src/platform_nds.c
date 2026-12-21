/**
 * platform_nds.c — Nintendo DS (ARM9, libnds 2.x / calico) side of the game.
 *
 * The DS builds the game the way the PlayStation console does (plan D4 / D9): the shared logic as SONICR_PS1 +
 * SONICR_PS1_CONSOLE + SR_NODRAW (pools at measured capacities, no floating point, course / racers / sky from
 * host-converted packs), with the twin's null stand-ins for drawing. This file is the DS counterpart of
 * source/ps1/game/platform_ps1.c (platform.h) and of the console hooks of source/ps1/game/sr_console.h.
 *
 * Differences from the console, on purpose:
 *   - no fiber: libfat reads block, so the game runs on the main stack; sr_game_main() is called from main();
 *   - a real clock (two cascaded timers), not the console's virtual one; platform_frame() waits out the 33 ms frame
 *     on vertical blanks;
 *   - pad 1 only, from the DS keys (mapping in docs/nds/controls.md).
 *
 * Not yet run on a DS or an emulator: the libnds names are the long-stable ones (timers, scanKeys, fatInitDefault,
 * consoleDemoInit, iprintf); tools/nds/host_check.sh compiles this file against a shim of exactly those names.
 */

#include <nds.h>
#include <fat.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __BLOCKSDS__
#define iprintf printf /* BlocksDS's picolibc has no iprintf: its printf is the lightweight one */
#endif

#include "platform.h"
#include "pad_bits.h"
#include "sonicr_types.h"
#include <dirent.h>
extern int g_ndsCull; /* world_nds.c */
//extern int g_ndsFarPct;
extern int g_ndsMapDbg[8]; /* sub_nds.c */
extern int g_minimapToggle, g_minimapConfig;
extern unsigned g_ndsShare;
#include "sonicr_globals.h"
#include "nds_gx.h"
extern int g_raceElapsedSec; /* globals_extra.c: seconds since the race timer base */
#include "game/sr_console.h"

/* ---------------------------------------------------------------------
 * Clock: timers 2 + 3 cascaded, timer 2 at BUS_CLOCK / 1024 (33,513,982 Hz / 1024 = 32,728.5 Hz). Timer 3 counts
 * timer 2's overflows: a 32-bit tick counter, wraps after about 36 hours.
 * --------------------------------------------------------------------- */
#define TICK_TIMER    2
#define TICKS_PER_SEC 32728u

static void tick_timer_start(void)
{
    TIMER_CR(TICK_TIMER)       = 0;
    TIMER_CR(TICK_TIMER + 1)   = 0;
    TIMER_DATA(TICK_TIMER)     = 0;
    TIMER_DATA(TICK_TIMER + 1) = 0;
    TIMER_CR(TICK_TIMER + 1)   = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(TICK_TIMER)       = TIMER_ENABLE | ClockDivider_1024;
}

static uint32_t tick_timer_read(void)
{
    uint32_t hi, lo, hi2;
    do { /* the halves are read separately: read again if the high one moved */
        hi  = TIMER_DATA(TICK_TIMER + 1);
        lo  = TIMER_DATA(TICK_TIMER);
        hi2 = TIMER_DATA(TICK_TIMER + 1);
    } while (hi != hi2);
    return (hi << 16) | lo;
}

uint32_t platform_get_time_ms(void)
{
    return (uint32_t)(((uint64_t)tick_timer_read() * 1000u) / TICKS_PER_SEC);
}

uint32_t ndsTicks(void) { return (uint32_t)tick_timer_read(); }

void platform_sleep_ms(int ms)
{
    if (ms <= 0) return;
    const uint32_t start = platform_get_time_ms();
    while ((int32_t)(platform_get_time_ms() - start) < ms) swiWaitForVBlank(); /* one vertical blank = 16.7 ms */
}

extern uint32_t g_ndsMusicWorst, g_ndsMusicTotal, g_ndsMixWorst;
uint32_t g_ndsLogic[24];        /* ticks per block of the logic tick this frame (main.c LP()) */
static uint32_t s_logicWorst[24]; /* worst frame of each block since the page was drawn */
#define TENTHS_P(t) ((int)(((uint32_t)(t) * 3055u) / 10000u))
static unsigned s_frames; /* game frames run (counted by platform_frame; the debug boot script is keyed on it) */

/* The game's frame: it ends at frameStartMs + 33 ms (the 30 Hz step), as on the console and the host twin
 * (source/sdl/twin/platform_twin.c). Nothing to yield to: no fiber. */
extern void ndsMusicPump(void); /* music_nds.c: keeps the streaming ring full from the card */

extern void ndsFrontDraw(void); /* front_nds.c: the menus' frame (nothing in a race) */

static int sr_ndsStackLeft(void);

/* Ring buffer of 60 flags, one a vblank, set in the blank a frame finished in */
static volatile uint32_t s_vblanks;
static unsigned s_fps60;
static void onVBlank(void) { s_vblanks++; }

static void fpsTick(void)
{
    static uint8_t ring[60];
    static unsigned pos;
    static uint32_t last;
    const uint32_t now = s_vblanks;
    uint32_t d = now - last;
    last = now;
    if (d > 60) d = 60;
    for (uint32_t k = 0; k < d; k++) {
        pos = pos == 59 ? 0 : pos + 1;
        s_fps60 -= ring[pos];
        ring[pos] = k == d - 1;
        s_fps60 += ring[pos];
    }
}

void platform_frame(uint32_t frameStartMs)
{
    static int s_vblStarted;
    if (!s_vblStarted) s_vblStarted = 1, irqSet(IRQ_VBLANK, onVBlank), irqEnable(IRQ_VBLANK);
    static int s_subStarted;
    if (!s_subStarted) s_subStarted = 1, ndsSubToGraphics(); /* the bottom screen starts as graphics; a touch shows the statistics */
    ndsMusicPump();
    ndsFrontDraw();
    /* Heartbeat on the sub screen (row 22): frames run and the game's clock; proves the loop is alive. */
#ifndef NDS_ANY_WEATHER
    /* the test builds race in clear weather by day (rain and snow change the sky and the course pages) */
    { extern int g_weatherType, g_timeOfDay; g_weatherType = 0; g_timeOfDay = 1; }
#endif
    ++s_frames;
    {   /* frames a second and the time the frame's work took (before the wait for the 33 ms step): worst of the second */
        const int work = (int)(platform_get_time_ms() - frameStartMs);
        static uint32_t t0, n;
        static int worst, shownFps, shownWork;
        g_ndsGx.workMs = work;
        for (int i = 1; i < 21; i++) { if (g_ndsLogic[i] > s_logicWorst[i]) s_logicWorst[i] = g_ndsLogic[i]; g_ndsLogic[i] = 0; }
        if (work > worst) worst = work;
        n++;
        const uint32_t now = platform_get_time_ms();
        if (now - t0 >= 1000) {
            shownFps = (int)(n * 1000u / (now - t0)), shownWork = worst;
            t0 = now, n = 0, worst = 0;
        }
        /* the touch screen flips the statistics page; the page is redrawn every 8 frames */
        static int page, wasTouch;
        const int touch = (keysHeld() & KEY_TOUCH) != 0;
        /* graphics (the minimap and the ladder) -> statistics page 1 -> 2 -> 3 -> 4 (racers) -> graphics */
        if (touch && !wasTouch) {
            if (ndsSubIsGraphics()) page = 0, ndsSubToConsole();
            else if (page == 4) ndsSubToGraphics();
            else page++;
            s_frames |= 7u, s_frames++; /* redraw at once */
        }
        wasTouch = touch;
        if (!ndsSubIsGraphics() && page == 0) /* update every frame for fps/poly/vtx counters */
            iprintf("\x1b[s\x1b[17;0H[1/4] FPS %2u/60 work %2dms   \x1b[u", s_fps60, shownWork);
        if (!ndsSubIsGraphics() && (s_frames & 7u) == 0) {
            const Player *p = g_playerBase;
            char l[7][32];
            if (page == 0) {
                snprintf(l[0], 32, "[1/4] FPS %2u/60 work %2dms", s_fps60, shownWork);
                snprintf(l[1], 32, "racers %d faces %d", g_ndsGx.racers, g_ndsGx.racerFaces);
                snprintf(l[2], 32, "trk f%d mrg%d strip%d", g_ndsGx.faces, g_ndsGx.stripFaces, g_ndsGx.strips);
                snprintf(l[3], 32, "parts %d skip %d far %d%%", g_ndsGx.parts, g_ndsGx.skipped, g_ndsGx.farPct);
                snprintf(l[4], 32, "ram pol%d vtx%d kept%d%%", g_ndsGx.polyRam, g_ndsGx.vtxRam, (int)(g_ndsShare * 100 / 256));
                snprintf(l[5], 32, "tex %dK/512 fail%d", g_ndsGx.texKb, g_ndsGx.texFail);
                snprintf(l[6], 32, "skip v%d p%d t%d cull %s", g_ndsGx.skipV, g_ndsGx.skipP, g_ndsGx.skipT, g_ndsCull == 0 ? "off" : g_ndsCull == 1 ? "back" : "front");
            } else if (page == 4) { /* every texture page: owner, bits, KiB, h = halved */
                snprintf(l[0], 32, "[5/5] pages %d/512K pal %d", g_ndsGx.texKb, g_ndsGx.pals);
                for (int r = 1; r < 7; r++) l[r][0] = 0;
                for (int i = 0; i < g_ndsPageN; i++) {
                    const struct NdsPageInfo *pi = &g_ndsPageInfo[i];
                    char *ln = l[1 + i / 4];
                    const int o = (int)strlen(ln);
                    snprintf(ln + o, 32 - o, "%c%d:%d%s ", pi->role, pi->bits, pi->kb, pi->half == 1 ? "h" : pi->half == 2 ? "t" : "");
                }
            } else if (page == 3) {
                snprintf(l[0], 32, "[4/5] racers: chr L/n f noTex p1");
                for (int i = 0; i < 3; i++) { /* two racers a line: character, faces, faces without texture */
                    const struct NdsRacerDbg *a = &g_ndsRacerDbg[2 * i], *b = &g_ndsRacerDbg[2 * i + 1];
                    l[1 + i][0] = 0;
                    int o = 0;
                    if (a->chr) o = snprintf(l[1 + i], 32, "c%d f%d nt%d p1 %d", a->chr - 1, a->faces, a->noTex, a->page1);
                    if (b->chr && o < 20) snprintf(l[1 + i] + o, 32 - o, " c%d f%d nt%d", b->chr - 1, b->faces, b->noTex);
                }
                snprintf(l[4], 32, "pg 4b%d 8b%d need%dK half%d", g_ndsGx.pg4, g_ndsGx.pg8, g_ndsGx.needKb, g_ndsGx.shrunk);
                l[5][0] = 0;
                for (int i = 0; i < g_ndsGx.texFail && i < 6; i++) { /* the pages left out: slot column : row : depth */
                    const unsigned k = g_ndsGx.failPg[i];
                    const int o = (int)strlen(l[5]);
                    if (o < 25) snprintf(l[5] + o, 32 - o, "%u:%u:%c ", k & 15, (k >> 4) & 1, (k >> 5) & 1 ? '8' : '4');
                }
                snprintf(l[6], 32, "tex %dK fail%d slots %d/%d", g_ndsGx.texKb, g_ndsGx.texFail, g_ndsRacerSlots[0], g_ndsRacerSlots[1]);
            } else if (page == 2) {
                const int *q = g_ndsGx.prof;
#define TENTHS(t) (((t) * 3055) / 10000) /* ticks of 30.5 us -> tenths of a ms */
                snprintf(l[0], 32, "[3/4] w%d d%d c%d (ms/10)", shownWork * 10, TENTHS(q[7]), TENTHS(q[1]));
                snprintf(l[1], 32, "ground %d q%d", TENTHS(q[2] - q[1]), g_ndsGx.fifoAvg[2]);
                snprintf(l[2], 32, "racers %d q%d", TENTHS(q[3] - q[2]), g_ndsGx.fifoAvg[3]);
                snprintf(l[3], 32, "track  %d q%d", TENTHS(q[4] - q[3]), g_ndsGx.fifoAvg[4]);
                snprintf(l[4], 32, "decos  %d q%d", TENTHS(q[5] - q[4]), g_ndsGx.fifoAvg[5]);
                snprintf(l[5], 32, "objects %d q%d", TENTHS(q[6] - q[5]), g_ndsGx.fifoAvg[6]);
                snprintf(l[6], 32, "hud %d q%d 2d:%dq %dsp 3d:%d", TENTHS(q[7] - q[6]), g_ndsGx.fifoAvg[7], (int)g_ndsHud2dQuads, (int)g_ndsHud2dSprites, (int)g_ndsHud2dFallback);
            } else {
                const uint32_t *w = s_logicWorst;
                snprintf(l[0], 32, "[2/4] bmove%d bphys%d ai%d", TENTHS_P(w[14]), TENTHS_P(w[13]), TENTHS_P(w[12]));
                snprintf(l[1], 32, "mv+cam%d bcol%d hum%d", TENTHS_P(w[4]), TENTHS_P(w[11]), TENTHS_P(w[2]));
                snprintf(l[2], 32, "collect%d wall%d ground%d", TENTHS_P(w[15]), TENTHS_P(w[16]), TENTHS_P(w[17]));
                snprintf(l[3], 32, "normal%d position%d loop%d", TENTHS_P(w[18]), TENTHS_P(w[19]), TENTHS_P(w[20]));
                snprintf(l[4], 32, "trkobj%d obj+rings%d", TENTHS_P(w[6]), TENTHS_P(w[10]));
                snprintf(l[5], 32, "music%d mix%d stk%d", TENTHS_P(g_ndsMusicWorst), TENTHS_P(g_ndsMixWorst), (int)sr_ndsStackLeft());
                snprintf(l[6], 32, "map g1:%d tg%d cf%d call%d lit%d", g_ndsMapDbg[1], g_minimapToggle, g_minimapConfig, g_ndsMapDbg[7], g_ndsMapDbg[3]);
                for (int i = 1; i < 21; i++) s_logicWorst[i] = 0;
                g_ndsMusicWorst = 0, g_ndsMixWorst = 0;
            }
            iprintf("\x1b[s");
            for (int r = 0; r < 7; r++) iprintf("\x1b[%d;0H%-31s", 17 + r, l[r]);
            iprintf("\x1b[u");
        }
    }
    ndsSubEndFrame();
    /* The 30 Hz step is two vertical blanks (33.43 ms). Waiting "33 ms since the frame began" in whole vertical blanks
     * landed on a third one whenever the work took more than a few ms (the menus ran at 21 fps with 4 ms of work), so
     * the frames are paced on a deadline that advances 33.43 ms a frame and the wait ends at the nearest vertical
     * blank. A frame that runs late restarts the deadline. */
    static int32_t deadline; /* hundredths of a ms */
    int32_t now = (int32_t)(platform_get_time_ms() * 100u);
    if (deadline == 0) deadline = now;
    deadline += 3343;
    if (now > deadline + 3343) deadline = now;
    platform_pump_events();
    while ((now = (int32_t)(platform_get_time_ms() * 100u)) + 800 < deadline) swiWaitForVBlank();
    ndsHud2dEndFrame(); /* the frame's sprites to OAM, right after a vertical blank */
    fpsTick();
}

/* ---------------------------------------------------------------------
 * Input: pad 1 as the game's PAD_* bits, through the player's key map (the console's fill_keys, platform_ps1.c).
 * --------------------------------------------------------------------- */
unsigned char s_keystate[256];

/* N1b debug boot (plan D10): the menu presses that take the game from the title to a Grand Prix race on Resort Island
 * with Sonic, the PlayStation test logs' script (tests/ps1/inputs/basic_idle.txt: Start at frame 400, Jump at 500, 580
 * and 720; the race loop begins near frame 752). Real pad input is added on top, so the player takes over from the
 * countdown. Build with -DNDS_AUTOSTART (and the course menu on the bottom screen) for that; the normal build plays the game's own menus. */
static int s_course = 1; /* the track chosen on the bottom screen's menu (1-4) */

#ifdef NDS_AUTOSTART
static unsigned short autoStartBits(void)
{
    /* title -> Grand Prix -> character -> course: Start, Jump, Jump, then the cursor moves right once for each course
     * after the first (the console's tests/ps1/inputs/race_course2.txt does the same) and Jump confirms */
    unsigned f = s_frames;
    if (f >= 400 && f < 404) return PAD_START;
    if ((f >= 500 && f < 504) || (f >= 580 && f < 584)) return PAD_JUMP;
    for (int k = 0; k < s_course - 1; k++)
        if (f >= 700u + 24u * (unsigned)k && f < 704u + 24u * (unsigned)k) return PAD_RIGHT;
    const unsigned jump = 720u + 24u * (unsigned)(s_course - 1);
    if (f >= jump && f < jump + 4) return PAD_JUMP;
    return 0;
}

/* the track menu on the bottom screen (the text console): Up / Down choose, A or Start go */
static void pickCourse(void)
{
    static const char *const names[4] = {"Resort Island", "Radical City", "Regal Ruin", "Reactive Factory"};
    int redraw = 1;
    for (;;) {
        if (redraw) {
            iprintf("\x1b[2J\x1b[1;1H");
            iprintf("  SONIC R  (Nintendo DS)\n\n  Elige la pista:\n\n");
            for (int i = 0; i < 4; i++) iprintf("   %c %s\n", i + 1 == s_course ? '>' : ' ', names[i]);
            iprintf("\n  Arriba/Abajo: elegir\n  A o Start: correr\n  (o toca el nombre)\n");
            redraw = 0;
        }
        swiWaitForVBlank();
        scanKeys();
        const uint32_t d = keysDown();
        if ((d & KEY_UP) && s_course > 1) s_course--, redraw = 1;
        if ((d & KEY_DOWN) && s_course < 4) s_course++, redraw = 1;
        if (d & KEY_TOUCH) { /* the four names sit on text rows 5-8 (1-based) of the 24, 8 pixels each */
            touchPosition t;
            touchRead(&t);
            const int row = t.py / 8 - 3;
            if (row >= 1 && row <= 4) { s_course = row; redraw = 1; break; }
        }
        if (d & (KEY_A | KEY_START)) break;
    }
    iprintf("\x1b[2J\x1b[1;1H");
}
#else
static unsigned short autoStartBits(void) { return 0; }
static void pickCourse(void) {}
#endif

static unsigned short pad_bits(void)
{
    scanKeys();
    const uint32_t k = keysHeld();
    {   /* L + R held, Y pressed: the face culling mode (off / back / front), see world_nds.c */
        static int wasY;
        const int y = (k & KEY_L) && (k & KEY_R) && (k & KEY_Y);
        if (y && !wasY) g_ndsCull = (g_ndsCull + 1) % 3;
        wasY = y;
        //static int wasU, wasD; /* L + R + Up / Down: the track and scenery distance +5 / -5 % of the PC's */
        //const int u = (k & KEY_L) && (k & KEY_R) && (k & KEY_UP), d = (k & KEY_L) && (k & KEY_R) && (k & KEY_DOWN);
        //if (u && !wasU && g_ndsFarPct < 100) g_ndsFarPct += 5;
        //if (d && !wasD && g_ndsFarPct > 15) g_ndsFarPct -= 5;
        //wasU = u, wasD = d;
    }
    unsigned short b = 0;
    if (k & KEY_LEFT)   b |= PAD_LEFT;
    if (k & KEY_RIGHT)  b |= PAD_RIGHT;
    if (k & KEY_UP)     b |= PAD_UP;
    if (k & KEY_DOWN)   b |= PAD_DOWN;
    if (k & KEY_A)      b |= PAD_JUMP;
    if (k & (KEY_B | KEY_Y)) b |= PAD_ACCEL;
    if (k & KEY_L)      b |= PAD_DRIFTL;
    if (k & KEY_R)      b |= PAD_DRIFTR;
    if (k & KEY_X)      b |= PAD_CAMERA;
    if (k & KEY_START)  b |= PAD_START;
    return b | autoStartBits();
}

static void fill_keys(void)
{
    static const unsigned short bits[10] = {PAD_START, PAD_LEFT,  PAD_RIGHT,  PAD_UP,     PAD_DOWN,
                                            PAD_JUMP,  PAD_ACCEL, PAD_DRIFTL, PAD_DRIFTR, PAD_CAMERA};
    memset(s_keystate, 0, sizeof(s_keystate));
    const unsigned short pad = pad_bits();
    for (int b = 0; b < 10; b++) {
        if (pad & bits[b]) s_keystate[g_keyMappingData[b] & 0xFF] = 0x80;
    }
    /* Select is the PC's ESC (DIK_ESCAPE): the remap pages and the network screens read it */
    if (keysHeld() & KEY_SELECT) s_keystate[0x01] = 0x80;
}

int platform_poll_events(unsigned char *keystateOut, int keystateSize)
{
    fill_keys();
    memcpy(keystateOut, s_keystate, keystateSize < 256 ? (size_t)keystateSize : 256);
    return 0;
}

void platform_pump_events(void) { fill_keys(); ndsMusicPump(); }
int platform_init_gamepads(void) { return 0; }

int platform_poll_gamepads(unsigned short *joySlotState, int maxSlots)
{
    for (int i = 0; i < maxSlots; i++) joySlotState[i] = 0;
    return 0;
}

/* ---------------------------------------------------------------------
 * Init and the rest of platform.h (the console's values)
 * --------------------------------------------------------------------- */
int platform_init(int width, int height, int fullscreen, const char *title)
{
    (void)width; (void)height; (void)fullscreen; (void)title;
    pickCourse();
    iprintf("platform_init: data dir ok\n"); /* reached only after chdir(the data folder) and the SONICR.BIT probe */
    return 0; /* the hardware is set up in main() */
}

void platform_shutdown(void) {}
/* the card folder with the user's Sonic R data. A DS (or a DSi in DS mode) mounts the card as fat:, a DSi program (Twilight Menu,
 * hiyaCFW) as sd:, so each name is tried, then the default device (user, 2026-12-19: a DSi through Twilight Menu did not find
 * fat:/sonicr). The first that opens as a folder is the one used. */
const char *platform_base_path(void)
{
    static const char *const cand[] = {"sd:/sonicr", "fat:/sonicr", "/sonicr", "sd:/SonicR", "fat:/SonicR"};
    static const char *chosen;
    if (chosen) return chosen;
    for (unsigned i = 0; i < sizeof cand / sizeof cand[0]; i++) {
        DIR *d = opendir(cand[i]);
        if (d) { closedir(d); chosen = cand[i]; return chosen; }
    }
    iprintf("data folder not found; tried:\n");
    for (unsigned i = 0; i < sizeof cand / sizeof cand[0]; i++) iprintf(" %s\n", cand[i]);
    return cand[1]; /* none opens: main() reports the folder it tried */
}
int platform_audio_init(void) { return 0; }
void platform_audio_shutdown(void) {}
void platform_gl_swap(void) {}
void platform_get_drawable_size(int *w, int *h) { *w = 640; *h = 480; } /* the game's own frame size; the backend scales (N1) */
int platform_net_init(void) { return 0; }
void platform_net_shutdown(void) {}
int platform_net_is_modem(void) { return 0; }
int platform_get_region(void) { return 0; }

/* The oracle's silent mixer (oracle/sdl_fake.c) reads its clock and writes its log through these. */
uint32_t oracle_now_ms(void) { return platform_get_time_ms(); }
void oracle_sound_log(const char *fmt, ...) { (void)fmt; }
void oracle_frame_end(const uint32_t *fb, int w, int h) { (void)fb; (void)w; (void)h; }

/* ---------------------------------------------------------------------
 * Console hooks (game/sr_console.h) the shared code and sr_course.c call
 * --------------------------------------------------------------------- */

/* The course arena: the course pack (largest CRS3, 559,104 bytes with the texture and sky packs read before it
 * through the same arena) is read whole into it (sr_course.c). Plan: docs/ps1/memory-model.md, 546 KiB. */
#define NDS_COURSE_ARENA_BYTES (576u * 1024u)
static uint8_t s_courseArena[NDS_COURSE_ARENA_BYTES] __attribute__((aligned(32)));

uint8_t *sr_consoleCourseArena(uint32_t *bytes)
{
    if (bytes) *bytes = NDS_COURSE_ARENA_BYTES;
    iprintf("course arena requested\n");
    return s_courseArena;
}

/* The loading screen: the course load reads a few MB from the card in one call, so the top screen goes black first (the
 * menus' textures are overwritten by the course's) and the bottom screen says what is happening. The race's first frame
 * (ndsLoadingEnd, from the world renderer's bind) clears the message. */
static int s_loadGfx;
void ndsLoadingBegin(void)
{
    glClearColor(0, 0, 0, 31);
    glFlush(0);
    swiWaitForVBlank();
    swiWaitForVBlank();
    s_loadGfx = ndsSubIsGraphics();
    ndsSubToConsole();
    iprintf("\x1b[s\x1b[9;9H\x1b[37;1mLOADING...\x1b[39;0m\x1b[10;5Hplease wait, reading the card\x1b[u");
    swiWaitForVBlank();
}

void ndsLoadingEnd(void)
{
    iprintf("\x1b[s\x1b[9;0H                                \x1b[10;0H                                \x1b[u");
    ndsSubInvalidate();
    if (s_loadGfx) ndsSubToGraphics();
    s_loadGfx = 0;
}

/* The stop screen: the message on the bottom screen, then a halt. (The console's is a red screen.) */
/* The sub screen's text console is 32 columns by 24 rows: break a long message at spaces and slashes. */
static void printWrapped(const char *s)
{
    char line[33];
    while (*s) {
        int n = 0, brk = -1;
        while (s[n] && n < 32) {
            if (s[n] == ' ' || s[n] == '/' || s[n] == ':') brk = n;
            n++;
        }
        if (s[n] && brk > 0) n = brk + 1; /* a break point inside the line: cut after it */
        memcpy(line, s, (size_t)n);
        line[n] = 0;
        iprintf("%s\n", line);
        s += n;
        while (*s == ' ') s++;
    }
}

void sr_consoleStop(const char *message)
{
    consoleDemoInit();
    iprintf("\x1b[31;1mSonic R stopped\x1b[39;0m\n\n");
    printWrapped(message ? message : "?");
    for (;;) swiWaitForVBlank();
}

/* The packs' texels: kept in a shadow of the PlayStation's VRAM, converted to DS textures at the course bind (tex_nds.c). */
void sr_consoleVramUpload(const void *data, int x, int y, int w, int h)
{
    ndsVramStore(data, x, y, w, h);
}

/* ---------------------------------------------------------------------
 * Entry point. The console runs main.c's body on a fiber; here it is the main stack.
 * --------------------------------------------------------------------- */
/* The game's stack. The DS's default main stack is small (DTCM, 16 KB) and the shared logic keeps large locals; the game
 * runs on this one in main RAM instead. A guard word at the low end is checked by sr_ndsStackLeft(). */
#define NDS_STACK_BYTES (256 * 1024)
static uint8_t s_gameStack[NDS_STACK_BYTES] __attribute__((aligned(8)));

/* bytes of the game's stack never touched (painted at start): the low-water mark of its use */
static int sr_ndsStackLeft(void)
{
    const uint32_t *w = (const uint32_t *)s_gameStack;
    unsigned n = 0;
    while (n < NDS_STACK_BYTES / 4 && w[n] == 0xA5A5A5A5u) n++;
    return (int)(n * 4);
}

static int callOnStack(int (*fn)(int, char **))
{
    int r;
    memset(s_gameStack, 0xA5, NDS_STACK_BYTES);
#ifndef __arm__
    r = fn(0, NULL); /* host check only */
#else
    uint8_t *top = s_gameStack + NDS_STACK_BYTES;
    __asm__ volatile(
        "mov r4, sp\n\t"
        "mov sp, %1\n\t"
        "mov r0, #0\n\t"
        "mov r1, #0\n\t"
        "blx %2\n\t"
        "mov sp, r4\n\t"
        "mov %0, r0\n\t"
        : "=r"(r)
        : "r"(top), "r"(fn)
        : "r0", "r1", "r2", "r3", "r4", "r12", "lr", "memory", "cc");
#endif
    return r;
}

/* Boot stages stay readable for about a second before the next step (a crash screen replaces the text). */
static void stagePause(void)
{
    for (volatile unsigned i = 0; i < 12000000u; i++) { }
}

/* Bisection aid: make EXTRA_CFLAGS=-DNDS_HALT_AFTER=N stops the boot after stage N (0 = before stage 1) and idles. */
#ifdef NDS_HALT_AFTER
#define STAGE_HALT(n) do { if ((n) == NDS_HALT_AFTER) { if ((n) > 0 && (n) < 5) iprintf("halted after stage %d\n", (n)); for (;;) { } } } while (0)
#else
#define STAGE_HALT(n) do { } while (0)
#endif

/* The game ends with exit() / a return: keep the screen (its messages) instead of letting the console shut down. */
static void holdAtExit(void)
{
    iprintf("\n[exit] game ended;\nholding the screen.\n");
    for (;;) swiWaitForVBlank();
}

static int gameEntry(int argc, char **argv)
{
    (void)argc; (void)argv;
    iprintf("stage 4: game on its own stack\n"); stagePause(); STAGE_HALT(4);
    int r = sr_game_main(0, NULL);
    iprintf("\nsr_game_main returned %d\n", r);
    return r;
}

int main(void)
{
    STAGE_HALT(0);
    defaultExceptionHandler();
    STAGE_HALT(5); /* silent halts 5-9: which early call dies */
    irqEnable(IRQ_VBLANK);
    STAGE_HALT(6);

    lcdMainOnTop();
    STAGE_HALT(7);
    videoSetMode(MODE_0_3D);
    STAGE_HALT(8);
    videoSetModeSub(MODE_0_2D);
    STAGE_HALT(9);
#ifdef __BLOCKSDS__
    /* text on the sub screen: boot stages, and the stop screen. Bank H (32 KiB) holds it, so that banks A-E can be
     * the 3D engine's texture and palette memory (consoleDemoInit takes bank C) */
    vramSetBankH(VRAM_H_SUB_BG);
    static PrintConsole s_console;
    consoleInit(&s_console, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
#else
    consoleDemoInit();
#endif
    STAGE_HALT(10);
    ndsGxInit();
    ndsHud2dInit(); /* the HUD of the top screen: sprites over the 3D layer */
#ifdef __BLOCKSDS__
    consoleDebugInit(DebugDevice_CONSOLE); /* the game's stderr messages go to this screen */
#endif
    atexit(holdAtExit);
    iprintf("Sonic R DS (N0b)\nstage 1: video up\n"); stagePause(); STAGE_HALT(1);

    tick_timer_start();
    iprintf("stage 2: timers up\n"); stagePause(); STAGE_HALT(2);

    if (!fatInitDefault()) {
        sr_consoleStop("No card: fatInitDefault failed. The game data is read from fat:/sonicr (sd:/sonicr on a DSi).");
    }
    iprintf("stage 3: card ok\n"); stagePause(); STAGE_HALT(3);

    return callOnStack(gameEntry);
}
