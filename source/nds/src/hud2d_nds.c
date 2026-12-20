/*
 * hud2d_nds.c — the race HUD of the top screen on the DS's 2D layer (user, 2026-12-20; BlocksDS tutorial 15.1 "2D over 3D").
 *
 * The 3D engine draws on background 0 of the main engine; the main engine's sprites (OAM, 128 of them) are over it with no
 * priority work needed. The HUD's quads (game/hud.c: digits, the ring, the timer, the lap, the position, the item icons) were
 * textured polygons in the 3D engine; now each one that is 1:1 (the same size on the screen as in its page) and not bigger than
 * 200 x 150 becomes a few 8-bit sprites in banks F + G (32 KiB, OBJ memory), placed at integer pixels: no 3D polygon, no
 * texture memory, no half-pixel offset, and no rasterising cost. The texels come from the PlayStation VRAM shadow
 * (tex_nds.c ndsTexel) once per rectangle and tint (the quad's colour scales the texel, 0x808080 = as it is) and are kept in
 * a cache keyed by the quad's page / CLUT / rectangle / tint; the sprite palette (index 0 = transparent) is built the same way
 * as the bottom screen's (sub_nds.c): a colour gets an index on first use, the nearest one once the 255 are taken.
 *
 * What stays in 3D (hud drawing in world_nds.c): quads that are scaled or big (the pause menu's dimming plate), whatever does
 * not fit (more than 128 sprites, the cache full until the next frame), the fade iris, and the whole HUD during a fade (a
 * sprite is always over the 3D layer, the iris must cover it). A quad the sprite path takes is not drawn in 3D.
 *
 * OAM and the palette are written at the end of the frame (ndsHud2dEndFrame), right after the frame's vertical blank wait, from a
 * shadow copy; nothing shows after the race (the first frame that draws no HUD hides every sprite).
 */
#include <nds.h>
#include <stdint.h>
#include <string.h>
#include "nds_gx.h"
#include "game/hud.h"

#define N_OAM 128
#define GFX_BYTES 32768
#define N_ENT 96
#define MAX_PIECES 12
#define MAX_W 128
#define MAX_H 128

struct Shape { uint8_t pw, ph, shape, size; };
static const struct Shape kShape[12] = {
    {8, 8, 0, 0},  {16, 16, 0, 1}, {32, 32, 0, 2}, {64, 64, 0, 3},   /* square */
    {16, 8, 1, 0}, {32, 8, 1, 1},  {32, 16, 1, 2}, {64, 32, 1, 3},   /* wide */
    {8, 16, 2, 0}, {8, 32, 2, 1},  {16, 32, 2, 2}, {32, 64, 2, 3},   /* tall */
};

struct Piece { uint8_t x, y, shape; uint16_t goff; uint8_t pw, ph, size; }; /* goff: byte offset of its tiles in the OBJ memory */

struct Ent {
    uint16_t tpage, clut;
    uint32_t colour;
    uint8_t u, v;
    uint16_t w, h;
    uint8_t n;        /* pieces; 0 with `bad` set: this rectangle stays in 3D */
    uint8_t bad;
    struct Piece p[MAX_PIECES];
};

static struct Ent s_ent[N_ENT];
static unsigned s_nEnt, s_gfxUsed;
static int s_full;                 /* something did not fit: start the cache again at the next frame */
static uint16_t s_pal[256];
static uint8_t s_palIdx[32768];    /* 15-bit colour -> index + 1 (0: not given one yet) */
static unsigned s_nPal;
static int s_palDirty;
static uint32_t s_oam[N_OAM * 2];  /* the shadow: 4 halfwords a sprite */
static int s_nUsed, s_inFrame, s_shown, s_on;
static uint8_t s_buf[64 * 64] __attribute__((aligned(4)));

unsigned g_ndsHud2dSprites, g_ndsHud2dQuads, g_ndsHud2dFallback; /* statistics page 1 */

static void cacheReset(void)
{
    s_nEnt = 0, s_gfxUsed = 0, s_full = 0;
    memset(s_palIdx, 0, sizeof s_palIdx);
    memset(s_pal, 0, sizeof s_pal);
    s_nPal = 0;
    s_palDirty = 1;
}

void ndsHud2dInit(void)
{
    vramSetBankF(VRAM_F_MAIN_SPRITE_0x06400000);
    vramSetBankG(VRAM_G_MAIN_SPRITE_0x06404000);
    REG_DISPCNT |= DISPLAY_SPR_ACTIVE | DISPLAY_SPR_1D_LAYOUT; /* 1D tile layout, 32-byte steps */
    for (int i = 0; i < N_OAM; i++) s_oam[2 * i] = 0x0200u, s_oam[2 * i + 1] = 0; /* attribute 0 = 0x200: disabled */
    {
        volatile uint32_t *d = (volatile uint32_t *)OAM;
        for (int i = 0; i < N_OAM * 2; i++) d[i] = s_oam[i];
    }
    cacheReset();
    s_on = 1;
}

/* a new course's HUD art: read the rectangles again */
void ndsHud2dInvalidate(void) { cacheReset(); }

static int palIndex(uint32_t c15)
{
    if (s_palIdx[c15]) return s_palIdx[c15];
    if (s_nPal >= 255) { /* full: the nearest colour already given */
        int best = 1, bd = 1 << 30;
        for (unsigned k = 1; k <= s_nPal; k++) {
            const int dr = (int)(c15 & 31) - (int)(s_pal[k] & 31), dg = (int)((c15 >> 5) & 31) - (int)((s_pal[k] >> 5) & 31),
                      db = (int)((c15 >> 10) & 31) - (int)((s_pal[k] >> 10) & 31);
            const int d = dr * dr + dg * dg + db * db;
            if (d < bd) bd = d, best = (int)k;
        }
        s_palIdx[c15] = (uint8_t)best;
        return best;
    }
    s_nPal++;
    s_pal[s_nPal] = (uint16_t)(c15 | 0x8000u);
    s_palIdx[c15] = (uint8_t)s_nPal;
    s_palDirty = 1;
    return (int)s_nPal;
}

/* the rectangle w x h as sprites: the shape covering most of what is left less its waste, the row's height kept for the row */
static int split(int w, int h, struct Piece *out)
{
    int n = 0;
    for (int y = 0; y < h;) {
        int rowH = 0;
        for (int x = 0; x < w;) {
            int best = -1, bestScore = -(1 << 30);
            for (int s = 0; s < 12; s++) {
                if (rowH && kShape[s].ph != rowH) continue;
                const int cw = w - x < kShape[s].pw ? w - x : kShape[s].pw, ch = h - y < kShape[s].ph ? h - y : kShape[s].ph;
                const int score = cw * ch * 4 - kShape[s].pw * kShape[s].ph;
                if (score > bestScore) bestScore = score, best = s;
            }
            if (best < 0 || n >= MAX_PIECES) return 0;
            if (!rowH) rowH = kShape[best].ph;
            out[n].x = (uint8_t)x, out[n].y = (uint8_t)y, out[n].shape = kShape[best].shape, out[n].size = kShape[best].size;
            out[n].pw = kShape[best].pw, out[n].ph = kShape[best].ph;
            n++;
            x += kShape[best].pw;
        }
        y += rowH;
    }
    return n;
}

static uint32_t tint15(uint32_t c15, uint32_t colour)
{
    if ((colour & 0xFFFFFF) == 0x808080) return c15;
    unsigned r = (c15 & 31) * (colour & 0xFF) / 128, g = ((c15 >> 5) & 31) * ((colour >> 8) & 0xFF) / 128,
             b = ((c15 >> 10) & 31) * ((colour >> 16) & 0xFF) / 128;
    if (r > 31) r = 31;
    if (g > 31) g = 31;
    if (b > 31) b = 31;
    return r | g << 5 | b << 10;
}

/* the cached rectangle (read, converted and uploaded on its first use), or NULL when it stays in 3D */
static struct Ent *entry(const struct SrHudQuad *o)
{
    for (unsigned i = 0; i < s_nEnt; i++) {
        struct Ent *e = &s_ent[i];
        if (e->tpage == o->tpage && e->clut == o->clut && e->colour == o->colour && e->u == o->u && e->v == o->v &&
            e->w == o->w && e->h == o->h)
            return e->bad ? 0 : e;
    }
    if (s_nEnt >= N_ENT) { s_full = 1; return 0; }
    struct Ent *e = &s_ent[s_nEnt];
    memset(e, 0, sizeof *e);
    e->tpage = o->tpage, e->clut = o->clut, e->colour = o->colour, e->u = (uint8_t)o->u, e->v = (uint8_t)o->v;
    e->w = o->w, e->h = o->h;
    if (o->w > MAX_W || o->h > MAX_H || !o->w || !o->h) { e->bad = 1; s_nEnt++; return 0; }
    struct Piece pc[MAX_PIECES];
    const int n = split(o->w, o->h, pc);
    unsigned total = 0;
    for (int i = 0; i < n; i++) total += (unsigned)pc[i].pw * pc[i].ph;
    if (!n) { e->bad = 1; s_nEnt++; return 0; }
    if (s_gfxUsed + total > GFX_BYTES) { s_full = 1; return 0; }
    unsigned lit = 0, off = s_gfxUsed;
    for (int i = 0; i < n; i++) {
        const int pw = pc[i].pw, ph = pc[i].ph, tpr = pw >> 3;
        memset(s_buf, 0, (size_t)pw * ph);
        for (int ly = 0; ly < ph && pc[i].y + ly < o->h; ly++)
            for (int lx = 0; lx < pw && pc[i].x + lx < o->w; lx++) {
                const uint32_t t = ndsTexel(o->tpage, o->clut, o->u + pc[i].x + lx, o->v + pc[i].y + ly);
                if (!(t & 0x80000000u)) continue;
                s_buf[((ly >> 3) * tpr + (lx >> 3)) * 64 + (ly & 7) * 8 + (lx & 7)] =
                    (uint8_t)palIndex(tint15(t & 0x7FFFu, o->colour)), lit++;
            }
        volatile uint16_t *dst = (volatile uint16_t *)((uint8_t *)SPRITE_GFX + off);
        const uint16_t *src = (const uint16_t *)s_buf;
        for (int k = 0; k < pw * ph / 2; k++) dst[k] = src[k];
        pc[i].goff = (uint16_t)off;
        off += (unsigned)pw * ph;
    }
    s_nEnt++;
    if (!lit) { e->bad = 1; return 0; } /* nothing opaque (the page is not in the shadow): the 3D path decides */
    s_gfxUsed = off;
    e->n = (uint8_t)n;
    memcpy(e->p, pc, sizeof(struct Piece) * (size_t)n);
    return e;
}

void ndsHud2dBegin(void)
{
    if (!s_on) return;
    if (s_full) cacheReset();
    s_nUsed = 0;
    s_inFrame = 1;
    g_ndsHud2dQuads = g_ndsHud2dFallback = 0;
}

/* 1: the quad is a set of sprites this frame; 0: the 3D path draws it */
int ndsHud2dQuad(const struct SrHudQuad *o)
{
    if (!s_on || !s_inFrame) return 0;
    const int hw = o->x1 - o->x0, hh = o->y1 - o->y0;
    if (hw != (int)o->w || hh != (int)o->h || hw > 200 || hh > 150) return 0;
    struct Ent *e = entry(o);
    if (!e || s_nUsed + e->n > N_OAM) { g_ndsHud2dFallback++; return 0; }
    /* the 3D path's placement for a small element: one PlayStation pixel = one DS pixel, kept against the nearest edge of the
     * screen (or centred) */
    const int cxm = (o->x0 + o->x1) >> 1, cym = (o->y0 + o->y1) >> 1;
    const int ax = cxm < 107 ? 0 : cxm > 213 ? -64 : -32, ay = cym < 80 ? 0 : cym > 160 ? -48 : -24;
    const int x = o->x0 + ax, y = o->y0 + ay;
    for (int i = 0; i < e->n; i++) {
        const struct Piece *p = &e->p[i];
        const int slot = N_OAM - 1 - s_nUsed++; /* a lower slot is in front: the quads come far to near */
        const int px = x + p->x, py = y + p->y;
        if (px <= -64 || px >= 256 || py <= -64 || py >= 192) { /* off the screen: no sprite (the slot stays disabled) */
            s_oam[2 * slot] = 0x0200u, s_oam[2 * slot + 1] = 0;
            continue;
        }
        const uint32_t a0 = (uint32_t)(py & 0xFF) | (1u << 13) | ((uint32_t)p->shape << 14);
        const uint32_t a1 = (uint32_t)(px & 0x1FF) | ((uint32_t)p->size << 14);
        const uint32_t a2 = (uint32_t)(p->goff >> 5); /* priority 0, 256 colours: the palette bank is ignored */
        s_oam[2 * slot] = a0 | (a1 << 16);
        s_oam[2 * slot + 1] = a2;
    }
    g_ndsHud2dQuads++;
    return 1;
}

/* the quads of the frame are done: the slots nobody took stay disabled */
void ndsHud2dEnd(void)
{
    if (!s_inFrame) return;
    for (int i = 0; i < N_OAM - s_nUsed; i++) s_oam[2 * i] = 0x0200u, s_oam[2 * i + 1] = 0;
    g_ndsHud2dSprites = (unsigned)s_nUsed;
}

/* after the frame's vertical blank wait: the shadow to OAM, the palette to the sprite palette */
void ndsHud2dEndFrame(void)
{
    if (!s_on) return;
    if (!s_inFrame && !s_shown) return;
    if (!s_inFrame) { /* the race is over: every sprite off */
        for (int i = 0; i < N_OAM; i++) s_oam[2 * i] = 0x0200u, s_oam[2 * i + 1] = 0;
        s_shown = 0;
    } else
        s_shown = 1;
    s_inFrame = 0;
    if (s_palDirty) {
        volatile uint16_t *pp = SPRITE_PALETTE;
        for (int i = 0; i < 256; i++) pp[i] = s_pal[i];
        s_palDirty = 0;
    }
    volatile uint32_t *d = (volatile uint32_t *)OAM;
    for (int i = 0; i < N_OAM * 2; i++) d[i] = s_oam[i];
}
