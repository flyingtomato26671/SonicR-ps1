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
#include <string.h>

#include "platform.h"
#include "pad_bits.h"
#include "sonicr_types.h"
#include "sonicr_globals.h"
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

void platform_sleep_ms(int ms)
{
    if (ms <= 0) return;
    const uint32_t start = platform_get_time_ms();
    while ((int32_t)(platform_get_time_ms() - start) < ms) swiWaitForVBlank(); /* one vertical blank = 16.7 ms */
}

/* The game's frame: it ends at frameStartMs + 33 ms (the 30 Hz step), as on the console and the host twin
 * (source/sdl/twin/platform_twin.c). Nothing to yield to: no fiber. */
void platform_frame(uint32_t frameStartMs)
{
    const int elapsed = (int)(platform_get_time_ms() - frameStartMs);
    if (elapsed < 33) {
        platform_pump_events();
        platform_sleep_ms(33 - elapsed);
    }
}

/* ---------------------------------------------------------------------
 * Input: pad 1 as the game's PAD_* bits, through the player's key map (the console's fill_keys, platform_ps1.c).
 * --------------------------------------------------------------------- */
unsigned char s_keystate[256];

static unsigned short pad_bits(void)
{
    scanKeys();
    const uint32_t k = keysHeld();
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
    return b;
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

void platform_pump_events(void) { fill_keys(); }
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
    return 0; /* the hardware is set up in main() */
}

void platform_shutdown(void) {}
const char *platform_base_path(void) { return "."; }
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
    return s_courseArena;
}

/* The stop screen: the message on the bottom screen, then a halt. (The console's is a red screen.) */
void sr_consoleStop(const char *message)
{
    consoleDemoInit();
    iprintf("\x1b[31;1mSonic R stopped\x1b[39;0m\n\n%s\n", message ? message : "?");
    for (;;) swiWaitForVBlank();
}

/* The packs' texels go to texture VRAM once the GX backend exists (phase N1a). */
void sr_consoleVramUpload(const void *data, int x, int y, int w, int h)
{
    (void)data; (void)x; (void)y; (void)w; (void)h;
}

/* ---------------------------------------------------------------------
 * Entry point. The console runs main.c's body on a fiber; here it is the main stack.
 * --------------------------------------------------------------------- */
/* The game's stack. The DS's default main stack is small (DTCM, 16 KB) and the shared logic keeps large locals; the game
 * runs on this one in main RAM instead. A guard word at the low end is checked by sr_ndsStackLeft(). */
#define NDS_STACK_BYTES (256 * 1024)
static uint8_t s_gameStack[NDS_STACK_BYTES] __attribute__((aligned(8)));

static int callOnStack(int (*fn)(int, char **))
{
    int r;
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

static int gameEntry(int argc, char **argv)
{
    (void)argc; (void)argv;
    iprintf("stage 4: game on its own stack\n"); stagePause(); STAGE_HALT(4);
    return sr_game_main(0, NULL);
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
    consoleDemoInit(); /* text on the sub screen: boot stages, and the stop screen */
    STAGE_HALT(10);
    iprintf("Sonic R DS (N0b)\nstage 1: video up\n"); stagePause(); STAGE_HALT(1);

    tick_timer_start();
    iprintf("stage 2: timers up\n"); stagePause(); STAGE_HALT(2);

    if (!fatInitDefault()) {
        sr_consoleStop("No card: fatInitDefault failed. The game data is read from fat:/sonicr.");
    }
    iprintf("stage 3: card ok\n"); stagePause(); STAGE_HALT(3);

    return callOnStack(gameEntry);
}
