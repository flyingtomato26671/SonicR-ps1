/*
 * sub_nds.c — the bottom screen: graphics (the default) or the statistics console (a touch).
 *
 * Graphics, all on the DS's 2D hardware (user, 2026-12-20): the sub engine's BG3 shows the background picture (the mode-select
 * screen's waving picture, taken once) as a 128 x 96 8-bit bitmap in bank H that the engine scales 2x, and the sub engine's
 * sprites, in bank I, show the minimap (the game's 96 x 80 texels at 1x, centred), the racers' dots (centred where the game puts
 * them, at the picture's own size) and the position ladder (the console's pixels). The CPU only builds the sprites' pictures,
 * once, from the PlayStation VRAM shadow (hud2d_nds.c; tex_nds.c ndsTexel), and writes a few OAM entries a frame.
 * game/hud.c tags the quads (SrHudQuad.group); the main screen's HUD skips the tagged ones.
 *
 * Console: consoleInit again on bank H (the bitmap overwrote it); the statistics are rewritten by platform_nds.c.
 */
#include <nds.h>
#include <stdint.h>
#include <string.h>
#include "nds_gx.h"
#include "game/hud.h"

#define BG_W 128 /* the background bitmap: 128 x 96 in a 128 x 128 bitmap, scaled 2x by the engine */
#define BG_H 96
#define MAP_W 96
#define MAP_H 80
#define MAP_X ((256 - MAP_W) / 2)
#define MAP_Y ((192 - MAP_H) / 2)
#define BG_LEVELS 64
#define BG_BASE (256 - BG_LEVELS) /* background palette indices 192..255 */

static uint8_t s_bg[BG_W * BG_H] __attribute__((aligned(4)));  /* the background (index 0 where there is none yet) */
static uint16_t s_bgPal[BG_LEVELS]; /* the background's colours (the waving picture's CLUT thinned to 64 steps, 70 %) */
static int s_graphics;
static int s_drawn;     /* a race frame drew the sprites */
static int s_bgDone;
int g_ndsMapDbg[8]; /* statistics page 2: [0] map quads seen, [1] group-1 quads (any size), [2] last size w<<8|h, [3] lit texels (unused), [4] reads (unused), [5] drawn, [6] not drawn yet, [7] calls */

static PrintConsole s_cons;

/* the background into the screen's memory and palette */
static void uploadBg(void)
{
    if (!s_bgDone) return;
    for (int i = 0; i < BG_LEVELS; i++) BG_PALETTE_SUB[BG_BASE + i] = s_bgPal[i];
    for (int y = 0; y < BG_H; y++) {
        const uint32_t *src = (const uint32_t *)&s_bg[y * BG_W];
        volatile uint32_t *dst = (volatile uint32_t *)((uint8_t *)BG_GFX_SUB + y * BG_W);
        for (int i = 0; i < BG_W / 4; i++) dst[i] = src[i];
    }
}

/* The mode-select screen's waving picture (the tint page: 8-bit texels over a CLUT that is a ramp from black to the
 * screen's colour, green there) as the background, 256 x 256 squeezed to 128 x 96, dimmed to 70 %. Taken once, the first time
 * the front end draws that picture (front.c RenderWavingMenuBackground offers its page and CLUT). */
void ndsSubCaptureBackground(unsigned tpage, unsigned clut)
{
    if (s_bgDone) return;
    if (ndsTexIndex(tpage, 0, 0) < 0) return; /* not an 8-bit page in the shadow: try again later */
    s_bgDone = 1;
    for (int i = 0; i < BG_LEVELS; i++) {
        const unsigned c = ndsClutColour(clut, i * 255 / (BG_LEVELS - 1));
        const unsigned r = (c & 31) * 7 / 10, g = ((c >> 5) & 31) * 7 / 10, b = ((c >> 10) & 31) * 7 / 10;
        s_bgPal[i] = (uint16_t)(r | g << 5 | b << 10 | 0x8000u);
    }
    for (int y = 0; y < BG_H; y++)
        for (int x = 0; x < BG_W; x++) {
            const int idx = ndsTexIndex(tpage, x * 2 + 1, y * 256 / BG_H + 1);
            s_bg[y * BG_W + x] = (uint8_t)(BG_BASE + (idx < 0 ? 0 : idx * (BG_LEVELS - 1) / 255));
        }
    if (s_graphics) uploadBg();
}

void ndsSubHud(const struct SrHudQuad *q, int n)
{
    if (!s_graphics) return;
    g_ndsMapDbg[7]++;
    ndsSub2dBegin();
    int mapX0 = 0, mapY0 = 0, haveMap = 0;
    for (int i = 0; i < n; i++) {
        if (q[i].group == 1) g_ndsMapDbg[1]++, g_ndsMapDbg[2] = (q[i].w << 8) | q[i].h;
        if (q[i].group != 1 || q[i].w != MAP_W || q[i].h != MAP_H) continue;
        g_ndsMapDbg[0]++;
        if (ndsSub2dPlace(&q[i], MAP_X, MAP_Y, q[i].w, q[i].h)) g_ndsMapDbg[5]++;
        else g_ndsMapDbg[6]++;
        mapX0 = q[i].x0, mapY0 = q[i].y0, haveMap = 1;
    }
    if (haveMap)
        for (int i = 0; i < n; i++) { /* the dots: centred where the game put them (at the picture's size) */
            if (q[i].group != 2) continue;
            const int cx = MAP_X + (q[i].x0 + q[i].x1) / 2 - mapX0, cy = MAP_Y + (q[i].y0 + q[i].y1) / 2 - mapY0;
            int dw = q[i].x1 - q[i].x0, dh = q[i].y1 - q[i].y0; /* the size the game drew it at */
            if (dw < 1) dw = q[i].w;
            if (dh < 1) dh = q[i].h;
            (void)ndsSub2dPlace(&q[i], cx - dw / 2, cy - dh / 2, dw, dh);
        }
    for (int i = 0; i < n; i++) { /* the ladder: the console's pixels */
        if (q[i].group != 3) continue;
        (void)ndsSub2dPlace(&q[i], q[i].x0, q[i].y0, q[i].w, q[i].h);
    }
    ndsSub2dEnd();
    s_drawn = 1;
}

/* the frame is over: this screen's sprites to OAM (nothing when no race drew them: they are hidden) */
void ndsSubEndFrame(void)
{
    if (s_graphics) ndsSub2dFlip();
    s_drawn = 0;
}

int ndsSubIsGraphics(void) { return s_graphics; }

/* a new course's HUD art is in the shadow: read the sprites again (called once per race load; reading the shadow's
 * change counter every frame cost more than the screen: the water and other animated textures change it all the time) */
void ndsSubInvalidate(void) { ndsHud2dInvalidate(); }

void ndsSubToGraphics(void)
{
    if (s_graphics) return;
    videoSetModeSub(MODE_5_2D | DISPLAY_SPR_ACTIVE | DISPLAY_SPR_1D_LAYOUT);
    vramSetBankH(VRAM_H_SUB_BG);
    vramSetBankI(VRAM_I_SUB_SPRITE);
    videoBgEnableSub(3);
    REG_BG3CNT_SUB = BG_BMP8_128x128 | BG_BMP_BASE(0) | BG_PRIORITY(0);
    REG_BG3PA_SUB = 1 << 7, REG_BG3PB_SUB = 0, REG_BG3PC_SUB = 0, REG_BG3PD_SUB = 1 << 7; /* 0.5 a screen pixel: 2x */
    REG_BG3X_SUB = 0, REG_BG3Y_SUB = 0;
    s_graphics = 1;
    memset((void *)BG_GFX_SUB, 0, BG_W * 128);
    ndsSub2dInit();
    uploadBg();
}

void ndsSubToConsole(void)
{
    if (!s_graphics) return;
    s_graphics = 0;
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(&s_cons, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
}
