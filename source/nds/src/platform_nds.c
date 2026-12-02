/**
 * platform_nds.c — Nintendo DS (ARM9, libnds) implementation of platform.h
 *
 * Phase N0 (bring-up): video mode, input, timing, FAT file system. Mirrors
 * the Dreamcast layer (source/dc/src/platform_dc.c): one pad in slot 0, the
 * same 7-button index space, direction bits at fixed positions, action
 * buttons routed through the per-slot remap table.
 *
 * NOT YET COMPILED against libnds (no devkitARM in the authoring environment).
 * The libnds names used here are the long-stable ones (scanKeys, keysHeld,
 * fatInitDefault, TIMER_*, videoSetMode); fix any drift on the first build.
 */

#include <nds.h>
#include <fat.h>
#include <stdint.h>
#include <string.h>

#include "platform.h"
#include "pad_bits.h"      /* PAD_LEFT / PAD_UP / ... */

/* Globals owned by the shared game code (see source/dc/src/platform_dc.c). */
extern unsigned char g_keyPressState[320];
extern short g_joystickConfigWords[];
extern char g_joystickSlots[4][282];
extern short g_joystickDeviceFlags[8];
extern char g_joystickDeviceNames[4][260];

/* main.c reads the keyboard state from here (platform_sdl.c defines it). The
 * DS has no keyboard; it stays all-zero. */
unsigned char s_keystate[256];

#define MAX_GAMEPADS        4
#define JOY_BUTTONS_PER_SLOT 80
#define JOY_CFG_MAX         32
#define NDS_BUTTONS_PER_PAD 7
#define NDS_PAD_NAME        "Nintendo DS"

/* ---------------------------------------------------------------------
 * Timing: timers 2+3 cascaded, clocked at BUS_CLOCK / 1024 (about
 * 32,728 Hz). Timer 3 counts the overflows of timer 2, so the pair is a
 * 32-bit tick counter that wraps after ~36 hours.
 * --------------------------------------------------------------------- */
#define TICK_TIMER      2
#define TICKS_PER_SEC   32728u   /* 33,513,982 / 1024 = 32,728.5 */

static void tick_timer_start(void)
{
    TIMER_CR(TICK_TIMER)     = 0;
    TIMER_CR(TICK_TIMER + 1) = 0;
    TIMER_DATA(TICK_TIMER)     = 0;
    TIMER_DATA(TICK_TIMER + 1) = 0;
    TIMER_CR(TICK_TIMER + 1) = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(TICK_TIMER)     = TIMER_ENABLE | ClockDivider_1024;
}

static uint32_t tick_timer_read(void)
{
    /* The two halves are read separately: if the low half wrapped in between,
     * the high half changed, so read again. */
    uint32_t hi, lo, hi2;
    do {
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
    if (ms <= 0) {
        return;
    }
    uint32_t start = platform_get_time_ms();
    /* Granularity is one vertical blank (about 16.7 ms). */
    while ((int32_t)(platform_get_time_ms() - start) < ms) {
        swiWaitForVBlank();
    }
}

/* Dreamcast-era shim some shared code still names. */
uint32_t SDL_GetTicks(void)
{
    return platform_get_time_ms();
}

/* ---------------------------------------------------------------------
 * Init / shutdown
 * --------------------------------------------------------------------- */

int platform_init(int width, int height, int fullscreen, const char *title)
{
    (void)width; (void)height; (void)fullscreen; (void)title;

    defaultExceptionHandler();
    irqEnable(IRQ_VBLANK);

    /* Top screen: main engine, 3D. Bottom screen: sub engine, 2D (HUD,
     * touch UI later). */
    lcdMainOnTop();
    videoSetMode(MODE_0_3D);
    videoSetModeSub(MODE_0_2D);

    tick_timer_start();

    /* DATA_DIR is "fat:/sonicr": the game data lives on the flash card. */
    if (!fatInitDefault()) {
        return 1;
    }

    glInit();
    return 0;
}

void platform_shutdown(void)
{
}

/* No co-located-binary concept: main.c falls back to DATA_DIR. */
const char *platform_base_path(void)
{
    return NULL;
}

/* ---------------------------------------------------------------------
 * Input
 * --------------------------------------------------------------------- */

int platform_poll_events(unsigned char *keystateOut, int keystateSize)
{
    if (keystateOut && keystateSize > 0) {
        int n = (keystateSize < 256) ? keystateSize : 256;
        memcpy(keystateOut, s_keystate, n);
    }
    return 0;   /* the DS never asks to quit */
}

void platform_pump_events(void)
{
    scanKeys();
}

int platform_init_gamepads(void)
{
    /* Seed the device flags so SyncJoystickSlots propagates the button count
     * and keeps a mapping loaded from the save instead of resetting it. */
    g_joystickDeviceFlags[0] = (short)NDS_BUTTONS_PER_PAD;
    strcpy(g_joystickDeviceNames[0], NDS_PAD_NAME);
    return 1;
}

/* Index space (same as the Dreamcast's, so the shared defaults apply):
 *   0 = A   1 = B   2 = X   3 = Y   4 = L   5 = R   6 = Start
 * Select is unmapped for now. */
int platform_poll_gamepads(unsigned short *joySlotState, int maxSlots)
{
    if (maxSlots > MAX_GAMEPADS) {
        maxSlots = MAX_GAMEPADS;
    }

    scanKeys();
    uint32_t held = keysHeld();

    for (int s = 0; s < maxSlots; s++) {
        joySlotState[s] = 0;
    }
    memset(g_keyPressState, 0, MAX_GAMEPADS * JOY_BUTTONS_PER_SLOT);

    if (maxSlots < 1) {
        return 0;
    }

    unsigned short bits = 0;

    if (held & KEY_LEFT)  bits |= PAD_LEFT;
    if (held & KEY_RIGHT) bits |= PAD_RIGHT;
    if (held & KEY_UP)    bits |= PAD_UP;
    if (held & KEY_DOWN)  bits |= PAD_DOWN;

    const int pressed[NDS_BUTTONS_PER_PAD] = {
        (held & KEY_A)     != 0,   /* 0 */
        (held & KEY_B)     != 0,   /* 1 */
        (held & KEY_X)     != 0,   /* 2 */
        (held & KEY_Y)     != 0,   /* 3 */
        (held & KEY_L)     != 0,   /* 4 */
        (held & KEY_R)     != 0,   /* 5 */
        (held & KEY_START) != 0,   /* 6 */
    };

    const short *slotCfg = (const short *)&g_joystickSlots[0][0x104];
    unsigned char *pressBase = &g_keyPressState[0];

    for (int b = 0; b < NDS_BUTTONS_PER_PAD; b++) {
        pressBase[b] = pressed[b] ? 0x80 : 0x00;
        if (pressed[b]) {
            if (b < 10) {
                bits |= (unsigned short)slotCfg[b];
            }
            else if (b < JOY_CFG_MAX) {
                bits |= (unsigned short)g_joystickConfigWords[b];
            }
        }
    }

    joySlotState[0] = bits;
    return 1;
}

/* ---------------------------------------------------------------------
 * Audio (real driver: phase N2)
 * --------------------------------------------------------------------- */

int platform_audio_init(void)
{
    return 0;
}

void platform_audio_shutdown(void)
{
}

/* ---------------------------------------------------------------------
 * Display helpers. The GX backend (phase N1) owns the frame flip.
 * --------------------------------------------------------------------- */

void platform_gl_swap(void)
{
}

void platform_get_drawable_size(int *w, int *h)
{
    if (w) *w = 256;
    if (h) *h = 192;
}

/* ---------------------------------------------------------------------
 * Network and region: not available on this port.
 * --------------------------------------------------------------------- */

int platform_net_init(void)
{
    return -1;
}

void platform_net_shutdown(void)
{
}

int platform_net_is_modem(void)
{
    return 0;
}

int platform_get_region(void)
{
    return 0;
}
