/*
 * hud2d_nds.c — HUD pictures as hardware sprites, for both screens (user, 2026-12-20; BlocksDS tutorial 15.1 "2D over 3D").
 *
 * Top screen (main engine): the 3D engine draws on background 0 and the sprites (OAM, 128 of them) are over it with no
 * priority work needed. The HUD's quads (game/hud.c: digits, the ring, the timer, the lap, the position, the item icons) were
 * textured polygons; each one that is 1:1 (the same size on the screen as in its page) and not bigger than 200 x 150 becomes a
 * few 8-bit sprites in banks F + G (32 KiB of OBJ memory), placed at integer pixels: no 3D polygon, no texture memory, no
 * half-pixel offset, no rasterising cost.
 *
 * Bottom screen (sub engine, sub_nds.c): the map (96 x 80), the racers' dots and the position ladder are sprites in bank I
 * (16 KiB of OBJ memory) over the background picture (sub BG3); the CPU composes nothing any more.
 *
 * Both are the same engine (struct Spr): the texels come from the PlayStation VRAM shadow (tex_nds.c ndsTexel) once per
 * rectangle with the quad's tint (0x808080 = as it is), kept in a cache keyed by page / CLUT / rectangle / tint; each screen
 * has its own 256-colour sprite palette (index 0 = transparent) built on first use (the nearest colour once the 255 are
 * taken). A rectangle with no opaque texel yet (its page is not in the shadow) is read again every 8th frame.
 *
 * What stays in 3D on the top screen: quads that are scaled or big (the pause menu's dimming plate), whatever does not fit
 * (more than 128 sprites, the cache full until the next frame), the fade iris, and the whole HUD during a fade (a sprite is
 * always over the 3D layer, the iris must cover it). A quad the sprite path takes is not drawn in 3D.
 *
 * OAM and the palette are written at the end of the frame from a shadow copy; the first frame that draws no HUD hides every
 * sprite.
 */
#include <nds.h>
#include <stdint.h>
#include <string.h>
#include "nds_gx.h"
#include "game/hud.h"

#define N_OAM 128
#define N_ENT 96
#define MAX_PIECES 12
#define MAX_W 128
#define MAX_H 128
#define MAX_TRIES 75 /* an empty rectangle is read again every 8th frame, this many times */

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
    uint16_t w, h, dw, dh; /* source texels; size drawn (nearest texel when they differ) */
    uint8_t n;        /* pieces; 0: not drawn (bad: never; empty: read again at retryAt) */
    uint8_t bad, empty, tries;
    unsigned retryAt;
    struct Piece p[MAX_PIECES];
};

struct Spr {
    volatile uint16_t *hwOam, *hwPal;
    volatile uint8_t *hwGfx;
    unsigned gfxBytes;
    struct Ent ent[N_ENT];
    unsigned nEnt, gfxUsed;
    int full;                 /* something did not fit: start the cache again at the next frame */
    uint16_t pal[256];
    uint8_t palIdx[32768];    /* 15-bit colour -> index (0: not given one yet) */
    unsigned nPal;
    int palDirty;
    uint32_t oam[N_OAM * 2];  /* the shadow: 4 halfwords a sprite */
    int nUsed, inFrame, shown, on;
    unsigned tick;
};

static struct Spr s_top, s_bot;
static uint8_t s_buf[64 * 64] __attribute__((aligned(4)));

unsigned g_ndsHud2dSprites, g_ndsHud2dQuads, g_ndsHud2dFallback; /* statistics page 3 */

static void cacheReset(struct Spr *S)
{
    S->nEnt = 0, S->gfxUsed = 0, S->full = 0;
    memset(S->palIdx, 0, sizeof S->palIdx);
    memset(S->pal, 0, sizeof S->pal);
    S->nPal = 0;
    S->palDirty = 1;
}

static void hideAll(struct Spr *S)
{
    for (int i = 0; i < N_OAM; i++) S->oam[2 * i] = 0x0200u, S->oam[2 * i + 1] = 0; /* attribute 0 = 0x200: disabled */
}

static void copyOam(struct Spr *S)
{
    volatile uint32_t *d = (volatile uint32_t *)S->hwOam;
    for (int i = 0; i < N_OAM * 2; i++) d[i] = S->oam[i];
}

static void sprInit(struct Spr *S, volatile uint16_t *oam, volatile uint16_t *pal, volatile uint8_t *gfx, unsigned bytes)
{
    S->hwOam = oam, S->hwPal = pal, S->hwGfx = gfx, S->gfxBytes = bytes;
    hideAll(S);
    copyOam(S);
    cacheReset(S);
    S->nUsed = S->inFrame = S->shown = 0;
    S->on = 1;
}

static int palIndex(struct Spr *S, uint32_t c15)
{
    if (S->palIdx[c15]) return S->palIdx[c15];
    if (S->nPal >= 255) { /* full: the nearest colour already given */
        int best = 1, bd = 1 << 30;
        for (unsigned k = 1; k <= S->nPal; k++) {
            const int dr = (int)(c15 & 31) - (int)(S->pal[k] & 31), dg = (int)((c15 >> 5) & 31) - (int)((S->pal[k] >> 5) & 31),
                      db = (int)((c15 >> 10) & 31) - (int)((S->pal[k] >> 10) & 31);
            const int d = dr * dr + dg * dg + db * db;
            if (d < bd) bd = d, best = (int)k;
        }
        S->palIdx[c15] = (uint8_t)best;
        return best;
    }
    S->nPal++;
    S->pal[S->nPal] = (uint16_t)(c15 | 0x8000u);
    S->palIdx[c15] = (uint8_t)S->nPal;
    S->palDirty = 1;
    return (int)S->nPal;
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

/* the cached rectangle (read, converted and uploaded on its first use), or NULL when it is not sprites (yet) */
static struct Ent *entry(struct Spr *S, const struct SrHudQuad *o, uint32_t colour, int dw, int dh)
{
    struct Ent *e = 0;
    for (unsigned i = 0; i < S->nEnt; i++) {
        struct Ent *c = &S->ent[i];
        if (c->tpage == o->tpage && c->clut == o->clut && c->colour == colour && c->u == o->u && c->v == o->v && c->w == o->w &&
            c->h == o->h && c->dw == dw && c->dh == dh) {
            e = c;
            break;
        }
    }
    if (e) {
        if (e->bad) return 0;
        if (e->n) return e;
        if (S->tick < e->retryAt) return 0; /* empty: not read again yet */
    } else {
        if (S->nEnt >= N_ENT) { S->full = 1; return 0; }
        e = &S->ent[S->nEnt];
        memset(e, 0, sizeof *e);
        e->tpage = o->tpage, e->clut = o->clut, e->colour = colour, e->u = (uint8_t)o->u, e->v = (uint8_t)o->v;
        e->w = o->w, e->h = o->h, e->dw = (uint16_t)dw, e->dh = (uint16_t)dh;
        S->nEnt++;
        if (o->w > MAX_W || o->h > MAX_H || !o->w || !o->h || dw < 1 || dh < 1 || dw > MAX_W || dh > MAX_H) { e->bad = 1; return 0; }
    }
    struct Piece pc[MAX_PIECES];
    const int n = split(dw, dh, pc);
    unsigned total = 0;
    for (int i = 0; i < n; i++) total += (unsigned)pc[i].pw * pc[i].ph;
    if (!n) { e->bad = 1; return 0; }
    if (S->gfxUsed + total > S->gfxBytes) { S->full = 1; return 0; }
    unsigned lit = 0, off = S->gfxUsed;
    for (int i = 0; i < n; i++) {
        const int pw = pc[i].pw, ph = pc[i].ph, tpr = pw >> 3;
        memset(s_buf, 0, (size_t)pw * ph);
        for (int ly = 0; ly < ph && pc[i].y + ly < dh; ly++)
            for (int lx = 0; lx < pw && pc[i].x + lx < dw; lx++) {
                const uint32_t t = ndsTexel(o->tpage, o->clut, o->u + (pc[i].x + lx) * o->w / dw, o->v + (pc[i].y + ly) * o->h / dh);
                if (!(t & 0x80000000u)) continue;
                s_buf[((ly >> 3) * tpr + (lx >> 3)) * 64 + (ly & 7) * 8 + (lx & 7)] =
                    (uint8_t)palIndex(S, tint15(t & 0x7FFFu, colour)), lit++;
            }
        volatile uint16_t *dst = (volatile uint16_t *)(S->hwGfx + off);
        const uint16_t *src = (const uint16_t *)s_buf;
        for (int k = 0; k < pw * ph / 2; k++) dst[k] = src[k];
        pc[i].goff = (uint16_t)off;
        off += (unsigned)pw * ph;
    }
    if (!lit) { /* nothing opaque (the page is not in the shadow yet): again in 8 frames, a few times */
        e->empty = 1, e->retryAt = S->tick + 8;
        if (++e->tries >= MAX_TRIES) e->bad = 1;
        return 0;
    }
    S->gfxUsed = off;
    e->empty = 0, e->n = (uint8_t)n;
    memcpy(e->p, pc, sizeof(struct Piece) * (size_t)n);
    return e;
}

static void sprBegin(struct Spr *S)
{
    if (!S->on) return;
    if (S->full) cacheReset(S);
    S->nUsed = 0;
    S->inFrame = 1;
    S->tick++;
}

/* the quad's pictures as sprites with their top left at (x, y): 1 when done, 0 when it does not fit or is not readable (yet) */
static int sprPlace(struct Spr *S, const struct SrHudQuad *o, uint32_t colour, int x, int y, int sw, int sh, int dw, int dh)
{
    if (!S->on || !S->inFrame) return 0;
    struct Ent *e = entry(S, o, colour, dw, dh);
    if (!e || S->nUsed + e->n > N_OAM) return 0;
    for (int i = 0; i < e->n; i++) {
        const struct Piece *p = &e->p[i];
        const int slot = N_OAM - 1 - S->nUsed++; /* a lower slot is in front: the quads come far to near */
        const int px = x + p->x, py = y + p->y;
        if (px <= -64 || px >= sw || py <= -64 || py >= sh) { /* off the screen: the slot stays disabled */
            S->oam[2 * slot] = 0x0200u, S->oam[2 * slot + 1] = 0;
            continue;
        }
        const uint32_t a0 = (uint32_t)(py & 0xFF) | (1u << 13) | ((uint32_t)p->shape << 14);
        const uint32_t a1 = (uint32_t)(px & 0x1FF) | ((uint32_t)p->size << 14);
        const uint32_t a2 = (uint32_t)(p->goff >> 5); /* priority 0, 256 colours: the palette bank is ignored */
        S->oam[2 * slot] = a0 | (a1 << 16);
        S->oam[2 * slot + 1] = a2;
    }
    return 1;
}

/* the quads of the frame are done: the slots nobody took stay disabled */
static void sprEnd(struct Spr *S)
{
    if (!S->inFrame) return;
    for (int i = 0; i < N_OAM - S->nUsed; i++) S->oam[2 * i] = 0x0200u, S->oam[2 * i + 1] = 0;
}

/* the frame is over: the shadow to OAM, the palette to the sprite palette; a frame that drew nothing hides what showed */
static void sprFlip(struct Spr *S)
{
    if (!S->on) return;
    if (!S->inFrame && !S->shown) return;
    if (!S->inFrame) hideAll(S), S->shown = 0;
    else S->shown = 1;
    S->inFrame = 0;
    if (S->palDirty) {
        volatile uint16_t *pp = S->hwPal;
        for (int i = 0; i < 256; i++) pp[i] = S->pal[i];
        S->palDirty = 0;
    }
    copyOam(S);
}

/* ---- the top screen ---- */

void ndsHud2dInit(void)
{
    vramSetBankF(VRAM_F_MAIN_SPRITE_0x06400000);
    vramSetBankG(VRAM_G_MAIN_SPRITE_0x06404000);
    REG_DISPCNT |= DISPLAY_SPR_ACTIVE | DISPLAY_SPR_1D_LAYOUT; /* 1D tile layout, 32-byte steps */
    sprInit(&s_top, OAM, SPRITE_PALETTE, (volatile uint8_t *)SPRITE_GFX, 32768);
}

/* a new course's HUD art: read the rectangles again (both screens) */
void ndsHud2dInvalidate(void)
{
    cacheReset(&s_top);
    cacheReset(&s_bot);
}

void ndsHud2dBegin(void)
{
    sprBegin(&s_top);
    g_ndsHud2dQuads = g_ndsHud2dFallback = 0;
}

/* 1: the quad is a set of sprites this frame; 0: the 3D path draws it */
int ndsHud2dQuad(const struct SrHudQuad *o)
{
    const int hw = o->x1 - o->x0, hh = o->y1 - o->y0;
    if (hw != (int)o->w || hh != (int)o->h || hw > 200 || hh > 150) return 0;
    /* the 3D path's placement for a small element: one PlayStation pixel = one DS pixel, kept against the nearest edge of the
     * screen (or centred) */
    const int cxm = (o->x0 + o->x1) >> 1, cym = (o->y0 + o->y1) >> 1;
    const int ax = cxm < 107 ? 0 : cxm > 213 ? -64 : -32, ay = cym < 80 ? 0 : cym > 160 ? -48 : -24;
    if (!sprPlace(&s_top, o, o->colour, o->x0 + ax, o->y0 + ay, 256, 192, o->w, o->h)) { g_ndsHud2dFallback++; return 0; }
    g_ndsHud2dQuads++;
    return 1;
}

void ndsHud2dEnd(void)
{
    sprEnd(&s_top);
    g_ndsHud2dSprites = (unsigned)s_top.nUsed;
}

/* after the frame's vertical blank wait */
void ndsHud2dEndFrame(void) { sprFlip(&s_top); }

/* ---- the bottom screen (sub_nds.c calls these) ---- */

void ndsSub2dInit(void)
{
    sprInit(&s_bot, OAM_SUB, SPRITE_PALETTE_SUB, (volatile uint8_t *)SPRITE_GFX_SUB, 16384);
}

void ndsSub2dBegin(void) { sprBegin(&s_bot); }

/* a picture as sprites at (x, y) (the game's tint is not used on this screen) */
int ndsSub2dPlace(const struct SrHudQuad *o, int x, int y, int dw, int dh) { return sprPlace(&s_bot, o, 0x808080u, x, y, 256, 192, dw, dh); }

void ndsSub2dEnd(void) { sprEnd(&s_bot); }

void ndsSub2dFlip(void) { sprFlip(&s_bot); }
