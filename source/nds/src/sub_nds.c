/*
 * sub_nds.c — the bottom screen: graphics (the default) or the statistics console (a touch).
 *
 * Graphics: the DS's 2D engine (sub BG3) shows a 256 x 192 8-bit bitmap in banks H + I (the console's bank and the 16 KiB
 * after it). The engine does the display; the CPU only writes the pixels, and only what changed: the background (the
 * mode-select screen's waving picture, taken once) and the minimap (the game's 96 x 80 texels at 1x, centred) are
 * composed once; each race frame puts back the rectangles the last frame's sprites covered and draws the new ones (the
 * racers' dots at the size the game gives them, the position ladder at the console's pixels), and copies only those
 * rectangles to video memory. The texels come from the PlayStation VRAM shadow (tex_nds.c ndsTexel); colours get palette
 * indices on first use (index 0 = transparent), the background has 128 steps at the top of the palette.
 * game/hud.c tags the quads (SrHudQuad.group); the main screen's HUD skips the tagged ones.
 *
 * Console: consoleInit again on bank H (the bitmap overwrote it); the statistics are rewritten by platform_nds.c.
 */
#include <nds.h>
#include <stdint.h>
#include <string.h>
#include "nds_gx.h"
#include "game/hud.h"

#define FB_W 256
#define FB_H 192
#define MAP_W 96
#define MAP_H 80
#define MAP_X ((FB_W - MAP_W) / 2)
#define MAP_Y ((FB_H - MAP_H) / 2)
#define BG_LEVELS 64
#define BG_BASE (256 - BG_LEVELS) /* palette indices 192..255: the background's 64 steps; 1..191 are the sprites' */

static uint8_t s_fb[FB_W * FB_H] __attribute__((aligned(4)));  /* what the screen shows */
static uint8_t s_bg[FB_W * FB_H] __attribute__((aligned(4)));  /* the background (index 0 where there is none yet) */
static uint16_t s_pal[256];
static uint16_t s_bgPal[BG_LEVELS]; /* the background's colours (the waving picture's CLUT thinned to 128 steps) */
static uint8_t s_idx[32768];
static unsigned s_nPal;
static int s_palDirty;
static int s_graphics;
static int s_drawn;     /* a race frame drew the picture */
static int s_valid;     /* s_fb holds a composed picture (with s_mapShown) */
static int s_mapShown;
static int s_bgDone;

static uint8_t s_map[MAP_H][MAP_W];
static int s_mapOk;
int g_ndsMapDbg[8]; /* statistics page 2: [0] map quads seen, [1] group-1 quads (any size), [2] last size w<<8|h, [3] lit texels of the last read, [4] reads, [5] ok, [6] retries, [7] calls */
static int s_mapEmpty, s_mapRetry; /* the last read had no pixels; frames since the first empty read */
static uint16_t s_mapClut;
static uint8_t s_mapU, s_mapV;

/* the sprites read from the shadow: a pool of pixels (a quad up to 64 x 64 is kept; a bigger one up to 128 x 64 is read again
 * each frame it is drawn, they are the pause menu's) */
#define NSPR 128
#define POOL 24576
#define TMP_MAX 8192
static struct { uint16_t tpage, clut; uint8_t u, v, w, h; uint16_t off; } s_spr[NSPR];
static uint8_t s_pool[POOL];
static uint8_t s_tmp[TMP_MAX];
static unsigned s_nSpr, s_poolUsed;

struct Rect { int x0, y0, x1, y1; };
#define NRECT 192
static struct Rect s_prev[NRECT], s_cur[NRECT];
static int s_nPrev, s_nCur;

static PrintConsole s_cons;

static int palIndex(uint32_t t)
{
    if (!(t & 0x80000000u)) return 0;
    const unsigned c = t & 0x7FFFu;
    if (s_idx[c]) return s_idx[c];
    if (s_nPal >= BG_BASE - 1) { /* the range is full: the nearest colour already in it */
        int best = 1, bd = 1 << 30;
        for (unsigned k = 1; k <= s_nPal; k++) {
            const int dr = (int)(c & 31) - (int)(s_pal[k] & 31), dg = (int)((c >> 5) & 31) - (int)((s_pal[k] >> 5) & 31),
                      db = (int)((c >> 10) & 31) - (int)((s_pal[k] >> 10) & 31);
            const int d = dr * dr + dg * dg + db * db;
            if (d < bd) bd = d, best = (int)k;
        }
        s_idx[c] = (uint8_t)best;
        return best;
    }
    s_nPal++;
    s_idx[c] = (uint8_t)s_nPal;
    s_pal[s_nPal] = (uint16_t)(c | 0x8000u);
    s_palDirty = 1;
    return (int)s_nPal;
}

static void bgPalette(void)
{
    for (int i = 0; i < BG_LEVELS; i++) s_pal[BG_BASE + i] = s_bgPal[i];
}

/* a new set of uploads: start the sprites' palette and every cached picture again */
static void resetCaches(void)
{
    memset(s_idx, 0, sizeof s_idx);
    memset(s_pal, 0, sizeof s_pal);
    s_nPal = 0;
    s_nSpr = 0;
    s_poolUsed = 0;
    s_mapOk = 0;
    s_mapEmpty = s_mapRetry = 0;
    s_valid = 0;
    palIndex(0x80007FFFu);
    bgPalette();
    s_palDirty = 1;
}

static void readRect(unsigned tpage, unsigned clut, int u, int v, int w, int h, uint8_t *out, int stride)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) out[y * stride + x] = (uint8_t)palIndex(ndsTexel(tpage, clut, u + x, v + y));
}

/* the pixels of a quad's texels, stride = its width */
static const uint8_t *sprite(const struct SrHudQuad *q)
{
    const unsigned n = (unsigned)q->w * q->h;
    if (!n || n > TMP_MAX) return 0;
    if (n > 4096) { readRect(q->tpage, q->clut, q->u, q->v, q->w, q->h, s_tmp, q->w); return s_tmp; }
    for (unsigned i = 0; i < s_nSpr; i++)
        if (s_spr[i].tpage == q->tpage && s_spr[i].clut == q->clut && s_spr[i].u == q->u && s_spr[i].v == q->v &&
            s_spr[i].w == q->w && s_spr[i].h == q->h)
            return &s_pool[s_spr[i].off];
    if (s_nSpr == NSPR || s_poolUsed + n > POOL) s_nSpr = 0, s_poolUsed = 0; /* the pictures of a whole race fit; start again */
    s_spr[s_nSpr].tpage = q->tpage, s_spr[s_nSpr].clut = q->clut, s_spr[s_nSpr].u = q->u, s_spr[s_nSpr].v = q->v;
    s_spr[s_nSpr].w = (uint8_t)q->w, s_spr[s_nSpr].h = (uint8_t)q->h;
    s_spr[s_nSpr].off = (uint16_t)s_poolUsed;
    readRect(q->tpage, q->clut, q->u, q->v, q->w, q->h, &s_pool[s_poolUsed], q->w);
    s_poolUsed += n;
    return &s_pool[s_spr[s_nSpr++].off];
}

/* the sprite at dw x dh (nearest texel), transparent where its index is 0; the rectangle it covers is noted */
static void blit(const uint8_t *pix, int sw, int sh, int dx, int dy, int dw, int dh)
{
    const int same = dw == sw && dh == sh; /* the usual case: no scaling, no divisions */
    for (int y = 0; y < dh; y++) {
        const int yy = dy + y;
        if (yy < 0 || yy >= FB_H) continue;
        const uint8_t *row = pix + (same ? y : y * sh / dh) * sw;
        if (same) {
            const int a = dx < 0 ? -dx : 0, b = dx + dw > FB_W ? FB_W - dx : dw;
            uint8_t *d = &s_fb[yy * FB_W + dx];
            for (int x = a; x < b; x++)
                if (row[x]) d[x] = row[x];
            continue;
        }
        for (int x = 0; x < dw; x++) {
            const int xx = dx + x;
            const uint8_t p = row[x * sw / dw];
            if (p && xx >= 0 && xx < FB_W) s_fb[yy * FB_W + xx] = p;
        }
    }
    if (s_nCur < NRECT) {
        struct Rect *r = &s_cur[s_nCur++];
        r->x0 = dx < 0 ? 0 : dx, r->y0 = dy < 0 ? 0 : dy;
        r->x1 = dx + dw > FB_W ? FB_W : dx + dw, r->y1 = dy + dh > FB_H ? FB_H : dy + dh;
    }
}

/* the picture without sprites: background, then the map over its rectangle */
static void baseRow(int y, int x0, int x1)
{
    memcpy(&s_fb[y * FB_W + x0], &s_bg[y * FB_W + x0], (size_t)(x1 - x0));
    if (s_mapShown && y >= MAP_Y && y < MAP_Y + MAP_H) {
        const int a = x0 > MAP_X ? x0 : MAP_X, b = x1 < MAP_X + MAP_W ? x1 : MAP_X + MAP_W;
        for (int x = a; x < b; x++) { /* the map's transparent texels show the background */
            const uint8_t m = s_map[y - MAP_Y][x - MAP_X];
            if (m) s_fb[y * FB_W + x] = m;
        }
    }
}

/* rows y0..y1 and columns x0..x1 (rounded out to words) of s_fb to the screen's memory */
static void uploadRect(int x0, int y0, int x1, int y1)
{
    x0 &= ~3, x1 = (x1 + 3) & ~3;
    if (x1 > FB_W) x1 = FB_W;
    if (y1 > FB_H) y1 = FB_H;
    for (int y = y0; y < y1; y++) {
        const uint32_t *src = (const uint32_t *)&s_fb[y * FB_W + x0];
        volatile uint32_t *dst = (volatile uint32_t *)((uint8_t *)BG_GFX_SUB + y * FB_W + x0);
        for (int i = 0; i < (x1 - x0) / 4; i++) dst[i] = src[i];
    }
}

static void fullDraw(void)
{
    for (int y = 0; y < FB_H; y++) baseRow(y, 0, FB_W);
    if (s_palDirty) memcpy(BG_PALETTE_SUB, s_pal, sizeof s_pal), s_palDirty = 0;
    uploadRect(0, 0, FB_W, FB_H);
    s_nPrev = 0;
    s_valid = 1;
}

/* The mode-select screen's waving picture (the tint page: 8-bit texels over a CLUT that is a ramp from black to the
 * screen's colour, green there) as the background, 256 x 256 squeezed to 256 x 192, dimmed to 70 %. Taken once, the first time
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
    for (int y = 0; y < FB_H; y++)
        for (int x = 0; x < FB_W; x++) {
            const int idx = ndsTexIndex(tpage, x, y * 256 / FB_H);
            s_bg[y * FB_W + x] = (uint8_t)(BG_BASE + (idx < 0 ? 0 : idx * (BG_LEVELS - 1) / 255));
        }
    bgPalette();
    s_palDirty = 1;
    if (s_graphics) fullDraw();
}

void ndsSubHud(const struct SrHudQuad *q, int n)
{
    if (!s_graphics) return;
    /* the bottom screen runs at 15 frames a second (user, 2026-12-19): every other race frame leaves it as it is */
    static unsigned s_odd;
    if (s_valid && s_mapShown && (++s_odd & 1)) { s_drawn = 1; return; }
    int mapX0 = 0, mapY0 = 0, haveMap = 0, redraw = !s_valid;
    g_ndsMapDbg[7]++;
    for (int i = 0; i < n; i++) {
        if (q[i].group == 1) g_ndsMapDbg[1]++, g_ndsMapDbg[2] = (q[i].w << 8) | q[i].h;
        if (q[i].group != 1 || q[i].w != MAP_W || q[i].h != MAP_H) continue;
        g_ndsMapDbg[0]++;
        if (!s_mapOk || s_mapClut != q[i].clut || s_mapU != q[i].u || s_mapV != q[i].v) {
            /* a picture read before the course's HUD page reached the shadow is all transparent: it is read again every 8th frame
             * (up to 75 times) and nothing is redrawn until it has pixels; a read costs 7680 texel lookups, a redraw the whole 48 KB */
            if (!s_mapEmpty || s_mapRetry++ % 8 == 0) {
                readRect(q[i].tpage, q[i].clut, q[i].u, q[i].v, MAP_W, MAP_H, &s_map[0][0], MAP_W);
                s_mapClut = q[i].clut, s_mapU = q[i].u, s_mapV = q[i].v;
                unsigned lit = 0;
                for (int y = 0; y < MAP_H; y++)
                    for (int x = 0; x < MAP_W; x++) lit += s_map[y][x] != 0;
                s_mapEmpty = lit < 64;
                g_ndsMapDbg[3] = (int)lit, g_ndsMapDbg[4]++, g_ndsMapDbg[6] = s_mapRetry;
                if (!s_mapEmpty || s_mapRetry > 600) g_ndsMapDbg[5] = 1, s_mapOk = 1, s_mapEmpty = 0, redraw = 1;
            }
        }
        mapX0 = q[i].x0, mapY0 = q[i].y0, haveMap = 1;
    }
    if (haveMap != s_mapShown) redraw = 1;
    s_mapShown = haveMap;
    if (redraw) fullDraw();
    /* put back what the last frame's sprites covered */
    for (int i = 0; i < s_nPrev; i++)
        for (int y = s_prev[i].y0; y < s_prev[i].y1; y++) baseRow(y, s_prev[i].x0, s_prev[i].x1);
    s_nCur = 0;
    if (haveMap)
        for (int i = 0; i < n; i++) { /* the dots: centred where the game put them, at the size it gave them */
            if (q[i].group != 2) continue;
            const uint8_t *s = sprite(&q[i]);
            if (!s) continue;
            const int dw = q[i].x1 - q[i].x0, dh = q[i].y1 - q[i].y0;
            const int cx = MAP_X + (q[i].x0 + q[i].x1) / 2 - mapX0, cy = MAP_Y + (q[i].y0 + q[i].y1) / 2 - mapY0;
            blit(s, q[i].w, q[i].h, cx - dw / 2, cy - dh / 2, dw, dh);
        }
    for (int i = 0; i < n; i++) { /* the ladder: the console's pixels */
        if (q[i].group != 3) continue;
        const uint8_t *s = sprite(&q[i]);
        if (s) blit(s, q[i].w, q[i].h, q[i].x0, q[i].y0, q[i].w, q[i].h);
    }
#ifdef NDS_HUD_BELOW /* the rest of the HUD on this screen instead of the top one (the top screen then lays out no HUD pages) */
    for (int i = 0; i < n; i++) { /* the rest of the HUD (counters, ring, timer, lap, the pause menu): one PlayStation pixel
                                   * = one DS pixel, kept against the nearest edge of the screen or centred. Whole-screen
                                   * quads (dimming, bars) are not drawn. */
        if (q[i].group != 0) continue;
        const int hw = q[i].x1 - q[i].x0, hh = q[i].y1 - q[i].y0;
        if (hw <= 0 || hh <= 0 || hw >= FB_W || hh >= FB_H) continue;
        const uint8_t *s = sprite(&q[i]);
        if (!s) continue;
        const int cx = (q[i].x0 + q[i].x1) >> 1, cy = (q[i].y0 + q[i].y1) >> 1;
        const int ax = cx < 107 ? 0 : cx > 213 ? -64 : -32, ay = cy < 80 ? 0 : cy > 160 ? -48 : -24;
        blit(s, q[i].w, q[i].h, q[i].x0 + ax, q[i].y0 + ay, hw, hh);
    }
#endif
    if (s_palDirty) memcpy(BG_PALETTE_SUB, s_pal, sizeof s_pal), s_palDirty = 0;
    for (int i = 0; i < s_nPrev; i++) uploadRect(s_prev[i].x0, s_prev[i].y0, s_prev[i].x1, s_prev[i].y1);
    for (int i = 0; i < s_nCur; i++) uploadRect(s_cur[i].x0, s_cur[i].y0, s_cur[i].x1, s_cur[i].y1);
    memcpy(s_prev, s_cur, sizeof(struct Rect) * (unsigned)s_nCur);
    s_nPrev = s_nCur;
    s_drawn = 1;
}

/* a frame with no race picture (menus, loads): the background alone */
void ndsSubEndFrame(void)
{
    if (s_graphics && !s_drawn && (s_mapShown || s_nPrev || !s_valid)) {
        s_mapShown = 0;
        fullDraw();
    }
    s_drawn = 0;
}

int ndsSubIsGraphics(void) { return s_graphics; }

/* a new course's HUD art is in the shadow: read the sprites again (called once per race load; reading the shadow's
 * change counter every frame cost more than the screen: the water and other animated textures change it all the time) */
void ndsSubInvalidate(void)
{
    ndsHud2dInvalidate();
    resetCaches();
    s_nPrev = 0;
}

void ndsSubToGraphics(void)
{
    if (s_graphics) return;
    videoSetModeSub(MODE_5_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    vramSetBankI(VRAM_I_SUB_BG_0x06208000);
    videoBgEnableSub(3);
    REG_BG3CNT_SUB = BG_BMP8_256x256 | BG_BMP_BASE(0) | BG_PRIORITY(0);
    REG_BG3PA_SUB = 1 << 8, REG_BG3PB_SUB = 0, REG_BG3PC_SUB = 0, REG_BG3PD_SUB = 1 << 8;
    REG_BG3X_SUB = 0, REG_BG3Y_SUB = 0;
    s_graphics = 1;
    resetCaches();
    s_mapShown = 0;
    fullDraw();
}

void ndsSubToConsole(void)
{
    if (!s_graphics) return;
    s_graphics = 0;
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(&s_cons, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
}
