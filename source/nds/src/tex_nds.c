/**
 * tex_nds.c — PlayStation VRAM uploads kept in a shadow, then turned into DS textures and palettes (phase N1a).
 *
 * The course loader (game/sr_course.c) uploads halfword rectangles to PlayStation VRAM addresses through
 * sr_consoleVramUpload. The DS has no such VRAM, so the rectangles that matter are copied into a shadow: the texture
 * region (x 320..1023, all 512 rows) and the two CLUT strips (rows 240..255 and 496..511 of x 0..319).
 *
 * A texture page of the PlayStation is 64 halfwords wide (4-bit: 256 texels) or 128 (8-bit: 256 texels) and 256 rows
 * tall. Its bytes are already in the DS's order (4-bit: low nibble is the left texel; 8-bit: one byte a texel), so a
 * page is copied row by row into a 256 x 256 DS texture of 16 or 256 colours. A CLUT (16 or 256 halfwords of 15-bit
 * colour, the same bit order as the DS's) is copied into texture palette memory (bank E). Index 0 is transparent
 * (the pack's colour key), which the DS does with the "colour 0 transparent" flag.
 *
 * ndsTexBind walks the course's TREF table once, so only the pages and palettes the course uses are converted.
 */
#include <nds.h>
#include <stdint.h>
#include <string.h>

#include "pack_core.h"
#ifndef static_assert /* gen/srpack.h checks its record sizes (as pack_core.c does) */
#define static_assert _Static_assert
#endif
#include "gen/srpack.h"
#include "nds_gx.h"
#include "game/sr_console.h"
#include "gen/srhud.h"

#define SH_X0   320
#define SH_W    704
#define SH_H    512
#define MAX_TREF 8192

static uint16_t s_vram[SH_H][SH_W];      /* PlayStation VRAM x 320..1023 */
static uint16_t s_clut[32][320];         /* rows 240..255 -> 0..15, rows 496..511 -> 16..31 */

static NdsTexSlot s_slot[MAX_TREF];
static unsigned s_nslot;
static int32_t s_pageOff[128];           /* by (tpage & 31) | depth << 5: byte offset in texture VRAM, -1 none */
static uint16_t s_palOff[32768];         /* by CLUT word: palette byte offset / 16, 0xFFFF none */

static void frontInvalidate(int x, int y, int w, int h);

struct NdsPageInfo g_ndsPageInfo[24];
int g_ndsPageN;
static char s_role = '?';
unsigned g_ndsRacerRev;   /* counts uploads that touched the racers' pages or CLUTs */
static unsigned s_racerRevDone;
unsigned g_ndsVramRev; /* counts uploads that changed texels or CLUTs (the bottom screen re-reads its sprites when it moves) */

void ndsVramStore(const void *data, int x, int y, int w, int h)
{
    int changed = 0; /* a front slot is marked only when the texels or the CLUT really differ (a tint re-sent as it was costs nothing) */
    const uint16_t *src = (const uint16_t *)data;
    for (int r = 0; r < h; r++) {
        int yy = y + r;
        if (yy < 0 || yy >= SH_H) continue;
        const uint16_t *row = src + (size_t)r * (unsigned)w;
        int a = x < SH_X0 ? SH_X0 : x;
        int b = x + w > SH_X0 + SH_W ? SH_X0 + SH_W : x + w;
        if (a < b) {
            changed |= memcmp(&s_vram[yy][a - SH_X0], row + (a - x), (size_t)(b - a) * 2) != 0;
            memcpy(&s_vram[yy][a - SH_X0], row + (a - x), (size_t)(b - a) * 2);
        }
        if (x < 320) {
            int crow = (yy >= 240 && yy < 256) ? yy - 240 : (yy >= 496) ? 16 + yy - 496 : -1;
            if (crow >= 0) {
                int e = x + w > 320 ? 320 : x + w;
                int s = x < 0 ? 0 : x;
                if (s < e) {
                    changed |= memcmp(&s_clut[crow][s], row + (s - x), (size_t)(e - s) * 2) != 0;
                    memcpy(&s_clut[crow][s], row + (s - x), (size_t)(e - s) * 2);
                }
            }
        }
    }
    if (changed) {
        g_ndsVramRev++;
        frontInvalidate(x, y, w, h);
        /* the racers' two pages (8-bit at (320, 256) and (448, 256)) and their CLUTs (rows 509, 510): the race's characters
         * are read after the course is bound, and again when a rematch changes them */
        if ((x < 576 && x + w > 320 && y + h > 256 && y < 512) || (x < 320 && y <= 510 && y + h > 509)) g_ndsRacerRev++;
    }
}

/* the shadow row at (x, y) and how many halfwords it holds from there, or NULL */
static const uint16_t *shadowAt(int x, int y, int *room)
{
    if (y < 0 || y >= SH_H || x < 0 || x >= 1024) return 0;
    if (x >= SH_X0) { *room = 1024 - x; return &s_vram[y][x - SH_X0]; }
    int crow = (y >= 240 && y < 256) ? y - 240 : (y >= 496) ? 16 + y - 496 : -1;
    if (crow < 0) return 0;
    *room = 320 - x;
    return &s_clut[crow][x];
}

/* the raw 8-bit index of a texel of an 8-bit page (or -1), and a CLUT entry as the PlayStation's 15-bit colour */
int ndsTexIndex(unsigned tpage, int u, int v)
{
    if (((tpage >> 7) & 3) != 1) return -1;
    int room = 0;
    const uint16_t *r = shadowAt((int)(tpage & 15) * 64 + (u >> 1), ((tpage & 16) ? 256 : 0) + v, &room);
    if (!r || room < 1) return -1;
    return (r[0] >> ((u & 1) * 8)) & 255;
}

unsigned ndsClutColour(unsigned clut, int idx)
{
    int room = 0;
    const uint16_t *c = shadowAt((int)(clut & 63) * 16 + idx, (int)(clut >> 6), &room);
    return c && room > 0 ? (*c & 0x7FFFu) : 0;
}

/* One texel of a 4- or 8-bit page through its CLUT, from the shadow: bit 31 set and the 15-bit colour below it, or 0 for
 * the PlayStation's transparent (a CLUT entry of exactly 0x0000). The bottom screen's sprites (sub_nds.c) read this. */
uint32_t ndsTexel(unsigned tpage, unsigned clut, int u, int v)
{
    const unsigned depth = (tpage >> 7) & 3;
    const int px = (int)(tpage & 15) * 64, py = (tpage & 16) ? 256 : 0;
    int room = 0;
    unsigned idx;
    if (depth == 0) {
        const uint16_t *r = shadowAt(px + (u >> 2), py + v, &room);
        if (!r || room < 1) return 0;
        idx = (r[0] >> ((u & 3) * 4)) & 15u;
    } else if (depth == 1) {
        const uint16_t *r = shadowAt(px + (u >> 1), py + v, &room);
        if (!r || room < 1) return 0;
        idx = (r[0] >> ((u & 1) * 8)) & 255u;
    } else
        return 0;
    const uint16_t *c = shadowAt((int)(clut & 63) * 16 + (int)idx, (int)(clut >> 6), &room);
    if (!c || room < 1 || *c == 0) return 0;
    return 0x80000000u | (*c & 0x7FFFu);
}

#define TEXTURE_BYTES (512 * 1024)

static uint32_t s_texTop, s_palTop;
static int s_owner; /* who laid out texture memory: 0 nobody, 1 the race (ndsTexBind), 2 the front end */

/* copy a page's rows from the shadow to texture memory at `off` (wide halfwords a row, 256 rows) */
static uint8_t s_shrink[128];   /* by page key: 1 = laid out at half size each way (a quarter of the memory) */
int g_ndsSkyShift; /* 1: the sky page is laid out at half size and world_nds.c halves its coordinates itself */
static uint8_t s_codeHalf[128]; /* half-size pages whose coordinates the drawing code halves (no texture matrix) */
static uint8_t s_prot[128];     /* pages that are never halved: the racers', the HUD's and the objects' (pixel art drawn one texel a pixel) */
static int s_protNow;
static int s_planning;          /* 1 while ndsTexBind only counts the pages it will need */
static uint16_t s_planKey[96];
static uint32_t s_planSize[96];  /* bytes a planned page takes at its trimmed size */
static unsigned s_nplan;

/* a row of bytes into VRAM as halfwords (both addresses even, the count even) */
static void vramRow16(uint8_t *dst, const uint8_t *src, unsigned bytes)
{
    uint16_t *d = (uint16_t *)dst;
    for (unsigned i = 0; i < bytes / 2; i++) d[i] = (uint16_t)(src[2 * i] | (src[2 * i + 1] << 8));
}

/* a page at half size each way: every other texel of every other row (the texture matrix halves the coordinates) */
static void fillPageHalf(unsigned tpage, int off, unsigned depth)
{
    int x0 = (int)(tpage & 15) * 64, y0 = (int)((tpage >> 4) & 1) * 256;
    uint8_t *dst = (uint8_t *)VRAM_A + off;
    const unsigned rowBytes = depth ? 128 : 64;
    for (int y = 0; y < 128; y++) {
        int room = 0;
        const uint16_t *src = shadowAt(x0, y0 + y * 2, &room);
        uint8_t row[128]; /* built here, then stored 16 bits at a time: the DS's VRAM does not take byte writes (a byte lands in both halves of its halfword) */
        uint8_t *d = row;
        if (!src || room < (depth ? 128 : 64)) { memset(row, 0, rowBytes); vramRow16(dst + y * rowBytes, row, rowBytes); continue; }
        if (depth) {
            for (unsigned x = 0; x < 128; x++) d[x] = (uint8_t)(src[x] & 0xFF); /* the even byte of each halfword */
        } else {
            for (unsigned x = 0; x < 64; x++) { /* texels 4x and 4x+2 of a halfword's four nibbles */
                const uint16_t h = src[x];
                d[x] = (uint8_t)((h & 15u) | (((h >> 8) & 15u) << 4));
            }
        }
        vramRow16(dst + y * rowBytes, row, rowBytes);
    }
}

/* Pages are kept only as far as they have content: the DS takes any power of two from 8 to 256 on each side, and the
 * texture is clamped (no repeat), so a face that points into the blank rest of a page still reads transparent. The
 * coordinates do not change. sc / tc = size codes (8 << code): 5 = 256. The racers' pages stay whole: their characters
 * arrive after the bind. */
static uint8_t s_pageSC[128], s_pageTC[128];
static uint8_t s_noTrim[128];
static int s_noTrimNow;

static unsigned pow2Code(unsigned n) /* smallest size code whose size holds n texels */
{
    unsigned c = 0;
    while (c < 5 && (8u << c) < n) c++;
    return c;
}

static void trimDims(unsigned tpage, unsigned depth, unsigned *sc, unsigned *tc)
{
    const int x0 = (int)(tpage & 15) * 64, y0 = (int)((tpage >> 4) & 1) * 256;
    const unsigned wide = depth ? 128 : 64, per = depth ? 2 : 4; /* halfwords a row, texels a halfword */
    int lastRow = -1, lastCol = -1;
    for (int y = 0; y < 256; y++) {
        int room = 0;
        const uint16_t *s = shadowAt(x0, y0 + y, &room);
        if (!s || room < (int)wide) continue;
        for (int i = (int)wide - 1; i >= 0; i--)
            if (s[i]) {
                lastRow = y;
                if ((i + 1) * (int)per - 1 > lastCol) lastCol = (i + 1) * (int)per - 1;
                break;
            }
    }
    *sc = pow2Code((unsigned)(lastCol + 1));
    *tc = pow2Code((unsigned)(lastRow + 1));
}

/* a page of w x h texels (size codes), the rows copied from the shadow */
static void fillPageTrim(unsigned tpage, int off, unsigned depth, unsigned sc, unsigned tc)
{
    const int x0 = (int)(tpage & 15) * 64, y0 = (int)((tpage >> 4) & 1) * 256;
    const unsigned w = 8u << sc, h = 8u << tc, rowBytes = depth ? w : w / 2;
    uint8_t *dst = (uint8_t *)VRAM_A + off;
    for (unsigned y = 0; y < h; y++) {
        int room = 0;
        const uint16_t *s = shadowAt(x0, y0 + (int)y, &room);
        uint16_t *d16 = (uint16_t *)(dst + y * rowBytes);
        if (s && room >= (int)(rowBytes / 2)) for (unsigned i = 0; i < rowBytes / 2; i++) d16[i] = s[i];
        else for (unsigned i = 0; i < rowBytes / 2; i++) d16[i] = 0;
    }
}

static void fillPage(unsigned tpage, int off, unsigned wide)
{
    int x0 = (int)(tpage & 15) * 64, y0 = (int)((tpage >> 4) & 1) * 256;
    uint8_t *dst = (uint8_t *)VRAM_A + off;
    const int direct = ((tpage >> 7) & 3) == 2;
    for (int y = 0; y < 256; y++) {
        int room = 0;
        const uint16_t *s = shadowAt(x0, y0 + y, &room);
        if (s && room >= (int)wide) {
            if (direct) { /* 15-bit: the DS needs the alpha bit to draw the texel */
                uint16_t *d = (uint16_t *)(dst + y * wide * 2);
                for (unsigned i = 0; i < wide; i++) d[i] = s[i] | 0x8000;
            } else {
                uint16_t *d = (uint16_t *)(dst + y * wide * 2); /* halfwords: VRAM takes no byte writes */
                for (unsigned i = 0; i < wide; i++) d[i] = s[i];
            }
        } else {
        { uint16_t *d = (uint16_t *)(dst + y * wide * 2); for (unsigned i = 0; i < wide; i++) d[i] = 0; }
        }
    }
}

static unsigned s_w15 = 256; /* texels a 15-bit page is made of (the picture's second half is 64) */

static int allocPage(unsigned tpage)
{
    unsigned depth = (tpage >> 7) & 3;
    unsigned key = (tpage & 31) | (depth << 5);
    if (depth > 2) return -1;
    if (s_planning && s_protNow) s_prot[key] = 1;
    if (s_planning && s_noTrimNow) s_noTrim[key] = 1;
    if (s_pageOff[key] != -2) return s_pageOff[key];       /* -2 = not looked at yet, -3 = counted in the plan */
    unsigned wide = depth == 2 ? s_w15 : depth ? 128 : 64;  /* halfwords a row */
    unsigned size = wide * 2 * 256;
    int x0 = (int)(tpage & 15) * 64;
    if (s_planning) { /* the plan counts each page once, in the order of its importance */
        if (depth < 2 && x0 >= SH_X0 && s_nplan < 96) {
            unsigned sc = 5, tc = 5;
            if (!s_noTrim[key] && !s_noTrimNow) trimDims(tpage, depth, &sc, &tc);
            s_pageSC[key] = (uint8_t)sc, s_pageTC[key] = (uint8_t)tc;
            s_planSize[s_nplan] = ((8u << sc) * (8u << tc)) >> (depth ? 0 : 1);
            s_planKey[s_nplan++] = (uint16_t)key;
        }
        s_pageOff[key] = -3;
        return -3;
    }
    const unsigned shrink = depth < 2 ? s_shrink[key] : 0;
    const int trimmed = depth < 2 && (s_pageSC[key] != 5 || s_pageTC[key] != 5) && !shrink;
    if (shrink) size /= 4;
    else if (trimmed) size = ((8u << s_pageSC[key]) * (8u << s_pageTC[key])) >> (depth ? 0 : 1);
    if (x0 < SH_X0 || x0 + (int)wide > 1024 || s_texTop + size > TEXTURE_BYTES) {
        s_pageOff[key] = -1;
        if (g_ndsGx.texFail < 6) g_ndsGx.failPg[g_ndsGx.texFail] = (uint16_t)key;
        g_ndsGx.texFail++;
        return -1;
    }
    if (shrink) fillPageHalf(tpage, (int)s_texTop, depth);
    else if (trimmed) fillPageTrim(tpage, (int)s_texTop, depth, s_pageSC[key], s_pageTC[key]);
    else fillPage(tpage, (int)s_texTop, wide);
    s_pageOff[key] = (int32_t)s_texTop;
    if (depth < 2 && g_ndsPageN < 24) g_ndsPageInfo[g_ndsPageN++] = (struct NdsPageInfo){s_role, depth ? 8 : 4, (uint8_t)(shrink ? 1 : trimmed ? 2 : 0), (uint8_t)((size + 1023) >> 10)};
    s_texTop += size;
    g_ndsGx.pages++;
    if (depth == 1) g_ndsGx.pg8++;
    else if (depth == 0) g_ndsGx.pg4++;
    return s_pageOff[key];
}

static void fillPal(unsigned clut, unsigned depth, uint32_t top)
{
    unsigned n = depth ? 256 : 16;
    int x = (int)(clut & 63) * 16, y = (int)(clut >> 6);
    int room = 0;
    const uint16_t *s = shadowAt(x, y, &room);
    uint16_t *dst = (uint16_t *)((uint8_t *)VRAM_E + top);
    for (unsigned i = 0; i < n; i++) dst[i] = (s && (int)i < room) ? (uint16_t)(s[i] & 0x7FFF) : 0;
}

/* Palettes that look alike share one slot (user, 2026-12-22): every entry within a few steps of a 5-bit channel, and the same
 * transparent entry 0. The racers' two CLUTs change with the weather and are never shared. */
#define PAL_DONE_MAX 640
static struct { uint16_t clut, off; uint8_t depth; } s_palDone[PAL_DONE_MAX];
static unsigned s_palDoneN;
int g_ndsPalShared;

static int palClose(unsigned a, unsigned b, unsigned n, int tol)
{
    int ra = 0, rb = 0;
    const uint16_t *pa = shadowAt((int)(a & 63) * 16, (int)(a >> 6), &ra), *pb = shadowAt((int)(b & 63) * 16, (int)(b >> 6), &rb);
    if (!pa || !pb || ra < (int)n || rb < (int)n) return 0;
    for (unsigned i = 0; i < n; i++) {
        const int x = pa[i] & 0x7FFF, y = pb[i] & 0x7FFF;
        if (x == y) continue;
        if (i == 0 || !x || !y) return 0; /* the transparent entry (0x0000) must agree */
        int d = (x & 31) - (y & 31);
        if (d > tol || d < -tol) return 0;
        d = ((x >> 5) & 31) - ((y >> 5) & 31);
        if (d > tol || d < -tol) return 0;
        d = ((x >> 10) & 31) - ((y >> 10) & 31);
        if (d > tol || d < -tol) return 0;
    }
    return 1;
}

static int allocPalette(unsigned clut, unsigned depth)
{
    if (s_palOff[clut] != 0xFFFE) return s_palOff[clut] == 0xFFFF ? -1 : (int)s_palOff[clut] * 16;
    unsigned n = depth ? 256 : 16;
    unsigned align = depth ? 512 : 32;
    const int shareable = (clut >> 6) != 509 && (clut >> 6) != 510;
    if (shareable)
        for (unsigned i = 0; i < s_palDoneN; i++)
            if (s_palDone[i].depth == depth && palClose(clut, s_palDone[i].clut, n, depth ? 1 : 2)) {
                s_palOff[clut] = s_palDone[i].off;
                g_ndsPalShared++;
                return (int)s_palOff[clut] * 16;
            }
    uint32_t top = (s_palTop + align - 1) & ~(align - 1);
    if (top + n * 2 > 64 * 1024) { s_palOff[clut] = 0xFFFF; return -1; }
    fillPal(clut, depth, top);
    s_palOff[clut] = (uint16_t)(top / 16);
    if (shareable && s_palDoneN < PAL_DONE_MAX) s_palDone[s_palDoneN].clut = (uint16_t)clut, s_palDone[s_palDoneN].off = (uint16_t)(top / 16), s_palDone[s_palDoneN++].depth = (uint8_t)depth;
    s_palTop = top + n * 2;
    g_ndsGx.pals++;
    return (int)top;
}

static NdsTexSlot s_racerTex[2];
static NdsTexSlot s_skyTex;
static struct { uint16_t tpage, clut; NdsTexSlot s; } s_hudSlot[80]; /* the race HUD's pages and CLUTs (game/hud.c) */
static unsigned s_nhud;
static NdsTexSlot s_miscTex[17];     /* MISC00 (rings, effects), then the 16 CLUT cells of MISC01 */
static NdsTexSlot s_groundTex[120];  /* GTRF: one per ground tile number */
static NdsTexSlot s_lodTex[16];      /* GLOD: one CLUT per 64 x 64 cell of the ground LOD page */

/* one texture reference as the DS's two words (tex = 0 when the page or palette did not fit) */
static void makeSlot(unsigned tpage, unsigned clut, NdsTexSlot *out)
{
    unsigned depth = (tpage >> 7) & 3;
    out->tex = 0;
    out->pal = 0;
    int page = allocPage(tpage);
    if (s_planning) return;
    if (depth == 2) { /* 15-bit direct colour (the menus' pictures): format 7, no palette */
        if (page < 0) return;
        out->tex = (unsigned)(page >> 3) | ((s_w15 == 256 ? 5u : s_w15 == 128 ? 4u : 3u) << 20) | (5u << 23) | (7u << 26);
        out->pal = 0;
        return;
    }
    int pal = depth <= 1 ? allocPalette(clut, depth) : -1;
    if (page < 0 || pal < 0) return;
    /* 256 x 256 texels (size code 5), 16 colours = format 3, 256 colours = format 4. The DS can make index 0 transparent
     * (bit 29); the PlayStation's rule is that a CLUT entry of exactly 0x0000 is transparent. An opaque texture's index
     * 0 is a colour like the others, so the flag is set only for a palette whose entry 0 is 0x0000 (a flag on every
     * texture punched holes wherever such a texture used index 0) */
    int room = 0;
    const uint16_t *e0 = shadowAt((int)(clut & 63) * 16, (int)(clut >> 6), &room);
    const unsigned keyed = (e0 && room > 0 && e0[0] == 0) ? 1u : 0u;
    if (s_shrink[(tpage & 31) | (depth << 5)]) /* half size: 128 x 128 texels, coordinates through the texture matrix (texgen 1) */
        out->tex = (unsigned)(page >> 3) | (4u << 20) | (4u << 23) | ((depth ? 4u : 3u) << 26) | (keyed << 29) | (s_codeHalf[(tpage & 31) | (depth << 5)] ? 0u : (1u << 30));
    else
        out->tex = (unsigned)(page >> 3) | ((unsigned)s_pageSC[(tpage & 31) | (depth << 5)] << 20) | ((unsigned)s_pageTC[(tpage & 31) | (depth << 5)] << 23) | ((depth ? 4u : 3u) << 26) | (keyed << 29);
    out->pal = (uint16_t)(pal >> 4);
}

/* Every page is laid out at half size each way, by dropping every other texel and row, except the protected ones (the objects'
 * page: rings, flickies, effects; MISC01) and the sky (its own box-filtered page): the PlayStation's textures are more than the
 * DS's screen can show and its 512 KiB cannot hold them. make NDS_HALF_ALL=0 goes back to halving only what does not fit. */
/* the sky: 0 = the pack's own 8-bit page (64 KiB), 1 = the half-size direct-colour page made at the bind (32 KiB) */
#ifndef NDS_SKY_HALF
#define NDS_SKY_HALF 0
#endif

#ifndef NDS_HALF_ALL
#define NDS_HALF_ALL 1
#endif

static uint32_t s_fixedBytes; /* pages the plan cannot move (the sky), counted in the plan pass */

/* the sky: the 8-bit 256 x 256 page of four 256 x 64 panels through its CLUT, each 2 x 2 texels averaged into one of a
 * 128 x 128 direct-colour page (32 KiB). Rows 2y and 2y + 1 are of one panel (a panel is 64 rows). */
static void makeSkySlot(unsigned x0, unsigned y0, unsigned clutX, unsigned clutY, NdsTexSlot *out)
{
    out->tex = 0;
    out->pal = 0;
    if (s_planning) { s_fixedBytes += 32768; return; }
    int room = 0;
    const uint16_t *clut = shadowAt((int)clutX, (int)clutY, &room);
    if (!clut || room < 256) return;
    if (s_texTop + 32768 > TEXTURE_BYTES) {
        g_ndsGx.texFail++;
        return;
    }
    uint16_t *dst = (uint16_t *)((uint8_t *)VRAM_A + s_texTop);
    for (unsigned dy = 0; dy < 128; dy++) {
        int ra = 0, rb = 0;
        const uint16_t *a = shadowAt((int)x0, (int)(y0 + 2 * dy), &ra), *b = shadowAt((int)x0, (int)(y0 + 2 * dy + 1), &rb);
        for (unsigned dx = 0; dx < 128; dx++) {
            if (!a || !b || ra < 128 || rb < 128) { dst[dy * 128 + dx] = 0x8000; continue; }
            const unsigned ha = a[dx], hb = b[dx];
            const unsigned c0 = clut[ha & 255] & 0x7FFF, c1 = clut[ha >> 8] & 0x7FFF, c2 = clut[hb & 255] & 0x7FFF, c3 = clut[hb >> 8] & 0x7FFF;
            const unsigned r = ((c0 & 31) + (c1 & 31) + (c2 & 31) + (c3 & 31)) >> 2;
            const unsigned g = (((c0 >> 5) & 31) + ((c1 >> 5) & 31) + ((c2 >> 5) & 31) + ((c3 >> 5) & 31)) >> 2;
            const unsigned bl = (((c0 >> 10) & 31) + ((c1 >> 10) & 31) + ((c2 >> 10) & 31) + ((c3 >> 10) & 31)) >> 2;
            dst[dy * 128 + dx] = (uint16_t)(0x8000u | r | (g << 5) | (bl << 10));
        }
    }
    out->tex = (unsigned)(s_texTop >> 3) | (4u << 20) | (4u << 23) | (7u << 26);
    if (g_ndsPageN < 24) g_ndsPageInfo[g_ndsPageN++] = (struct NdsPageInfo){'S', 16, 1, 32};
    s_texTop += 32768;
    g_ndsGx.pages++;
}

static void layoutCourse(const uint8_t *pack, const struct SrTexRef *tref, unsigned n)
{
    /* the racers' two shared pages first (render/racers.cpp: PLAYER00 at (320, 256), CLUT (0, 509); PLAYER01 at (448, 256),
     * CLUT (0, 510), uploaded with the shared set): made last they were the ones left without room when the course's pages
     * filled the 512 KiB, and every racer face on them vanished (Amy, the Tails doll) */
    s_protNow = NDS_HALF_ALL ? 0 : 1; /* halved with everything else; the course is bound again once the race's characters are in (world_nds.c) */
    s_role = 'R';
    makeSlot((320 / 64) | (1 << 4) | (1 << 7), 509u << 6, &s_racerTex[0]);
    makeSlot((448 / 64) | (1 << 4) | (1 << 7), 510u << 6, &s_racerTex[1]);
    s_protNow = 0;
    /* the sky panorama: an 8-bit page of four 256 x 64 panels, 256-colour CLUT (the sky pack's own position) */
    s_skyTex.tex = 0;
    const struct SrSkyStats *sk = sr_courseSky();
    g_ndsSkyShift = 0;
    if (sk && sk->valid) {
#if NDS_SKY_HALF
        /* the panorama half size each way, averaged in true colour (dropping texels left strips: the sky is dithered), as a
         * 128 x 128 direct-colour page, with its own coordinates halved */
        g_ndsSkyShift = 1;
        makeSkySlot((unsigned)sk->x, (unsigned)sk->y, (unsigned)(sk->clut_x / 16) * 16, (unsigned)sk->clut_y, &s_skyTex);
#else
        /* the original: its 8-bit page as the pack has it (64 KiB), never halved */
        const int keepProt = s_protNow;
        s_protNow = 1;
        s_role = 'S';
        makeSlot((unsigned)((sk->x / 64) | ((sk->y / 256) << 4) | (1 << 7)), (unsigned)((sk->clut_x / 16) | (sk->clut_y << 6)), &s_skyTex);
        s_protNow = keepProt;
#endif
    }
    /* the objects' shared page MISC00 (render/objects.cpp: 8-bit at (576, 256), CLUT (0, 508)): rings, shadows, effects */
    s_protNow = 1;
    s_role = 'M';
    makeSlot((576 / 64) | (1 << 4) | (1 << 7), 508u << 6, &s_miscTex[0]);
    /* the race HUD (game/hud.c): ICON00 as it is, MISC00 (already above), and the atlas page with one 16-colour CLUT a region; never halved */
    s_nhud = 0;
    s_role = 'H';
    makeSlot(SR_HUD_ICON00_TPAGE, SR_HUD_ICON00_CLUT, &s_hudSlot[s_nhud].s);
    s_hudSlot[s_nhud].tpage = SR_HUD_ICON00_TPAGE, s_hudSlot[s_nhud++].clut = SR_HUD_ICON00_CLUT;
    makeSlot(SR_HUD_MISC00_TPAGE, SR_HUD_MISC00_CLUT, &s_hudSlot[s_nhud].s);
    s_hudSlot[s_nhud].tpage = SR_HUD_MISC00_TPAGE, s_hudSlot[s_nhud++].clut = SR_HUD_MISC00_CLUT;
    for (unsigned r = 0; r < SR_HUD_NREGIONS && s_nhud < 80; r++) {
        unsigned k = 0;
        for (; k < s_nhud; k++)
            if (s_hudSlot[k].tpage == SR_HUD_ATLAS_TPAGE && s_hudSlot[k].clut == srHudRegions[r].clut) break;
        if (k < s_nhud) continue;
        makeSlot(SR_HUD_ATLAS_TPAGE, srHudRegions[r].clut, &s_hudSlot[s_nhud].s);
        s_hudSlot[s_nhud].tpage = SR_HUD_ATLAS_TPAGE, s_hudSlot[s_nhud++].clut = srHudRegions[r].clut;
    }
    s_protNow = 0;
    s_role = 'G';
    /* the ground grid's tiles (GTRF) and its far-block LOD page (GLOD, cell k = CLUT + k) */
    memset(s_groundTex, 0, sizeof(s_groundTex));
    memset(s_lodTex, 0, sizeof(s_lodTex));
    {
        uint32_t gs = 0;
        const struct SrTexRef *gt = (const struct SrTexRef *)sr_packSection(pack, SRPK_ID('G', 'T', 'R', 'F'), &gs);
        if (gt && gs >= 120 * sizeof(*gt))
            for (unsigned i = 0; i < 120; i++) makeSlot(gt[i].tpage, gt[i].clut, &s_groundTex[i]);
        const struct SrGridLod *gl = (const struct SrGridLod *)sr_packSection(pack, SRPK_ID('G', 'L', 'O', 'D'), &gs);
        if (gl && gs >= sizeof(*gl))
            { s_role = 'L'; for (unsigned k = 0; k < 16; k++) makeSlot(gl->tpage, gl->clut + k, &s_lodTex[k]); }
    }
    /* the course's own texture references last: they are the ones a full memory may leave bare (a far decoration), where
     * the ground, the HUD, the sky and the racers are what every frame needs */
    s_role = 'T';
    for (unsigned i = 0; i < n; i++) makeSlot(tref[i].tpage, tref[i].clut, &s_slot[i]);
    /* MISC01, 4-bit at (704, 256), a 16-colour CLUT per 64 x 64 cell at (16 cell, 507): the last, the least needed */
    s_protNow = 1;
    s_role = 'm';
    for (unsigned k = 0; k < 16; k++) makeSlot((704 / 64) | (1 << 4), (507u << 6) + k, &s_miscTex[1 + k]);
}

unsigned g_ndsBindGen; /* counts layouts of texture memory: baked display lists name its slots (world_nds.c) */
int ndsTexBind(const uint8_t *pack)
{
    g_ndsBindGen++;
    uint32_t size = 0;
    const struct SrCourseInfo *info = (const struct SrCourseInfo *)sr_packSection(pack, SRPK_ID('I', 'N', 'F', 'O'), &size);
    const struct SrTexRef *tref = (const struct SrTexRef *)sr_packSection(pack, SRPK_ID('T', 'R', 'E', 'F'), &size);
    if (!info || !tref) return 0;
    unsigned n = info->ntref;
    if (n > MAX_TREF) n = MAX_TREF;

    for (unsigned i = 0; i < 128; i++) s_pageOff[i] = -2;
    for (unsigned i = 0; i < 32768; i++) s_palOff[i] = 0xFFFE;
    s_texTop = s_palTop = 0, s_palDoneN = 0, g_ndsPalShared = 0;
    s_owner = 1;
    g_ndsGx.pages = g_ndsGx.pals = g_ndsGx.texFail = g_ndsGx.pg4 = g_ndsGx.pg8 = 0;

    /* the banks are written as plain memory, then handed to the 3D engine */
    vramSetBankA(VRAM_A_LCD);
    vramSetBankB(VRAM_B_LCD);
    vramSetBankC(VRAM_C_LCD);
    vramSetBankD(VRAM_D_LCD);
    vramSetBankE(VRAM_E_LCD);

    /* pass 1 counts the pages in the order of their importance, the plan halves the least important until the rest fits
     * in 512 KiB, pass 2 lays them out */
    s_planning = 1;
    s_nplan = 0;
    memset(s_shrink, 0, sizeof s_shrink);
    memset(s_prot, 0, sizeof s_prot);
    memset(s_noTrim, 0, sizeof s_noTrim);
    memset(s_pageSC, 5, sizeof s_pageSC);
    memset(s_pageTC, 5, sizeof s_pageTC);
    s_noTrimNow = 0;
    s_fixedBytes = 0;
    memset(s_codeHalf, 0, sizeof s_codeHalf);
    layoutCourse(pack, tref, n);
    s_protNow = 0;
    s_planning = 0;
    {
#if NDS_HALF_ALL
        for (unsigned i = 0; i < s_nplan; i++)
            if (!s_prot[s_planKey[i]] && !s_shrink[s_planKey[i]]) s_shrink[s_planKey[i]] = 1, g_ndsGx.shrunk++;
#endif
        uint32_t total = s_fixedBytes;
        for (unsigned i = 0; i < s_nplan; i++) total += s_shrink[s_planKey[i]] ? ((s_planKey[i] >> 5) & 1 ? 16384u : 8192u) : s_planSize[i];
        g_ndsGx.needKb = (int)(total >> 10);
        g_ndsGx.shrunk = 0;
        for (int pass = 0; pass < 2 && total > TEXTURE_BYTES; pass++)
            for (int i = (int)s_nplan - 1; i >= 0 && total > TEXTURE_BYTES; i--) {
                const unsigned key = s_planKey[i], is8 = (key >> 5) & 1;
                if (s_shrink[key] || s_prot[key] || s_pageSC[key] != 5 || s_pageTC[key] != 5 || (pass == 0) != (is8 != 0)) continue; /* the 8-bit pages first: they give back the most */
                s_shrink[key] = 1;
                total -= s_planSize[i] * 3 / 4;
                g_ndsGx.shrunk++;
            }
    }
    for (unsigned i = 0; i < 128; i++) s_pageOff[i] = -2;
    for (unsigned i = 0; i < 32768; i++) s_palOff[i] = 0xFFFE;
    s_texTop = s_palTop = 0, s_palDoneN = 0, g_ndsPalShared = 0;
    g_ndsGx.pages = g_ndsGx.pals = g_ndsGx.texFail = g_ndsGx.pg4 = g_ndsGx.pg8 = 0;
    g_ndsPageN = 0;
    layoutCourse(pack, tref, n);
    s_nslot = n;
    s_racerRevDone = g_ndsRacerRev; /* the pages above were read from the shadow as it is */
    g_ndsGx.texKb = (int)(s_texTop >> 10);

    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankC(VRAM_C_TEXTURE);
    vramSetBankD(VRAM_D_TEXTURE);
    vramSetBankE(VRAM_E_TEX_PALETTE);
    return (int)n;
}

const NdsTexSlot *ndsTexSlots(unsigned *count)
{
    if (count) *count = s_nslot;
    return s_slot;
}

/* the racers' pages and CLUTs copied again, in place: the characters of the race arrived (or changed) after the bind */
int ndsRacerDirty(void) { return s_owner == 1 && g_ndsRacerRev != s_racerRevDone; }

void ndsRacerRefresh(void)
{
    static const unsigned tp[2] = {(320 / 64) | (1 << 4) | (1 << 7), (448 / 64) | (1 << 4) | (1 << 7)};
    static const unsigned cl[2] = {509u << 6, 510u << 6};
    vramSetBankA(VRAM_A_LCD);
    vramSetBankB(VRAM_B_LCD);
    vramSetBankC(VRAM_C_LCD);
    vramSetBankD(VRAM_D_LCD);
    vramSetBankE(VRAM_E_LCD);
    for (unsigned i = 0; i < 2; i++) {
        const unsigned key = (tp[i] & 31) | (1u << 5);
        if (s_pageOff[key] >= 0 && !s_shrink[key]) fillPage(tp[i], s_pageOff[key], 128);
        if (s_palOff[cl[i]] != 0xFFFE && s_palOff[cl[i]] != 0xFFFF) fillPal(cl[i], 1, (uint32_t)s_palOff[cl[i]] * 16);
    }
    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankC(VRAM_C_TEXTURE);
    vramSetBankD(VRAM_D_TEXTURE);
    vramSetBankE(VRAM_E_TEX_PALETTE);
    s_racerRevDone = g_ndsRacerRev;
}


/* The course's texture animations (sr_course.c, plan D42): the console copies a frame over a cell of VRAM when the game's step
 * changes. Here the copy goes to the shadow and the DS pages covering the cell are filled again from it (once a frame each). */
extern unsigned sr_courseTexAnim(uint32_t *words, unsigned room);
void ndsTexAnim(void)
{
    if (s_owner != 1) return;
    uint32_t w[4 * 8];
    const unsigned n = sr_courseTexAnim(w, 4 * 8);
    if (!n) return;
    uint32_t done[16];
    unsigned nd = 0;
    int opened = 0;
    for (unsigned i = 0; i + 3 < n; i += 4) {
        const int sx = (int)(w[i + 1] & 0xFFFF), sy = (int)(w[i + 1] >> 16), dx = (int)(w[i + 2] & 0xFFFF), dy = (int)(w[i + 2] >> 16),
                  cw = (int)(w[i + 3] & 0xFFFF), ch = (int)(w[i + 3] >> 16);
        if (sx < SH_X0 || dx < SH_X0 || sx + cw > 1024 || dx + cw > 1024 || sy < 0 || dy < 0 || sy + ch > SH_H || dy + ch > SH_H) continue;
        for (int r = 0; r < ch; r++) memmove(&s_vram[dy + r][dx - SH_X0], &s_vram[sy + r][sx - SH_X0], (size_t)cw * 2);
        for (int px = dx / 64; px <= (dx + cw - 1) / 64; px++)
            for (int py = dy / 256; py <= (dy + ch - 1) / 256; py++)
                for (unsigned depth = 0; depth < 2; depth++) {
                    const unsigned tpage = (unsigned)px | ((unsigned)py << 4) | (depth << 7);
                    const unsigned key = (tpage & 31) | (depth << 5);
                    if (s_pageOff[key] < 0) continue;
                    unsigned k = 0;
                    while (k < nd && done[k] != key) k++;
                    if (k < nd || nd >= 16) continue;
                    done[nd++] = key;
                    if (!opened) {
                        opened = 1;
                        vramSetBankA(VRAM_A_LCD);
                        vramSetBankB(VRAM_B_LCD);
                        vramSetBankC(VRAM_C_LCD);
                        vramSetBankD(VRAM_D_LCD);
                    }
                    const int off = s_pageOff[key];
                    if (s_shrink[key]) fillPageHalf(tpage, off, depth);
                    else if (s_pageSC[key] != 5 || s_pageTC[key] != 5) fillPageTrim(tpage, off, depth, s_pageSC[key], s_pageTC[key]);
                    else fillPage(tpage, off, depth ? 128 : 64);
                }
    }
    if (opened) {
        vramSetBankA(VRAM_A_TEXTURE);
        vramSetBankB(VRAM_B_TEXTURE);
        vramSetBankC(VRAM_C_TEXTURE);
        vramSetBankD(VRAM_D_TEXTURE);
    }
}

int g_ndsRacerSlots[2];
const NdsTexSlot *ndsRacerTex(unsigned page)
{
    g_ndsRacerSlots[0] = s_racerTex[0].tex != 0, g_ndsRacerSlots[1] = s_racerTex[1].tex != 0;
    return &s_racerTex[page & 1];
}

const NdsTexSlot *ndsMiscTex(unsigned page, unsigned cell) { return &s_miscTex[page ? 1 + (cell & 15) : 0]; }

const NdsTexSlot *ndsHudTex(unsigned tpage, unsigned clut)
{
    for (unsigned k = 0; k < s_nhud; k++)
        if (s_hudSlot[k].tpage == tpage && s_hudSlot[k].clut == clut) return &s_hudSlot[k].s;
    return 0;
}

const NdsTexSlot *ndsSkyTex(void) { return &s_skyTex; }

const NdsTexSlot *ndsGroundSlots(void) { return s_groundTex; }
const NdsTexSlot *ndsLodSlots(void) { return s_lodTex; }

/* ---------------------------------------------------------------------------------------------------------------
 * The front end (menus, title): pages and palettes are converted when a frame's list names them (ndsFrontTex), all
 * at once in ndsFrontCommit. The 3D engine reads texture memory while a frame is being drawn, so the commit swaps an
 * empty frame in and waits it out before the banks are written (a page's first frame costs two). An upload to a
 * page or CLUT that a slot uses (a tint) marks the slot to be copied again, in place.
 * --------------------------------------------------------------------------------------------------------------- */
#define FS_MAX 128
enum { FS_FREE, FS_PENDING, FS_READY, FS_DIRTY };
static struct { uint16_t tpage, clut, w; uint8_t state, half; unsigned used; NdsTexSlot s; } s_fs[FS_MAX];
static unsigned s_frontFrame; /* front draws so far: a slot asked for in the last few is in use */
static unsigned s_nfs;
static unsigned s_nPending;

static void frontReset(void)
{
    for (unsigned i = 0; i < 128; i++) s_pageOff[i] = -2;
    for (unsigned i = 0; i < 32768; i++) s_palOff[i] = 0xFFFE;
    s_texTop = s_palTop = 0, s_palDoneN = 0, g_ndsPalShared = 0;
    s_nfs = s_nPending = 0;
    memset(s_shrink, 0, sizeof s_shrink);
    memset(s_pageSC, 5, sizeof s_pageSC);
    memset(s_pageTC, 5, sizeof s_pageTC);
    s_planning = 0;
    g_ndsGx.pages = g_ndsGx.pals = g_ndsGx.texFail = g_ndsGx.pg4 = g_ndsGx.pg8 = 0;
    s_owner = 2;
}

static int overlap(int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh)
{
    return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}

static void frontInvalidate(int x, int y, int w, int h)
{
    if (s_owner != 2) return;
    for (unsigned i = 0; i < s_nfs; i++) {
        if (s_fs[i].state != FS_READY) continue;
        const unsigned depth = (s_fs[i].tpage >> 7) & 3;
        const int wide = depth == 2 ? s_fs[i].w : depth ? 128 : 64;
        const int px = (int)(s_fs[i].tpage & 15) * 64, py = (int)((s_fs[i].tpage >> 4) & 1) * 256;
        int hit = overlap(x, y, w, h, px, py, wide, 256);
        if (!hit && depth < 2)
            hit = overlap(x, y, w, h, (int)(s_fs[i].clut & 63) * 16, (int)(s_fs[i].clut >> 6), depth ? 256 : 16, 1);
        if (hit) { s_fs[i].state = FS_DIRTY; s_nPending++; }
    }
}

/* a screen of the front end starts drawing: the slots asked for from now on are the ones in use */
void ndsFrontFrame(void) { s_frontFrame++; }

/* the menus' transition circle is closed: the next screen's pages are loaded from nothing (user, 2026-12-20: the slots of the screens
 * that are gone piled up, 13 after a clean start, 25 and 496 KB after a race) */
void ndsFrontReset(void)
{
    if (s_owner == 2) frontReset();
}

/* Every converted front page and palette is copied again from the shadow, with the 3D engine idle (user, 2026-12-20: textures
 * that sometimes did not load; the menus' transition circle is the moment to load everything the next screen names). Slots
 * that did not get memory are tried again. */
static int s_forceFresh;
void ndsFrontRefreshAll(void)
{
    if (s_owner != 2) return;
    for (unsigned i = 0; i < s_nfs; i++)
        if (s_fs[i].state == FS_READY) { s_fs[i].state = FS_DIRTY; s_nPending++; }
    s_forceFresh = 1;
}

int ndsTexTaken(void)
{
    return s_owner == 2;
    return s_owner == 2;
}

/* the slot of a front page (4-bit, 8-bit, or 15-bit `w` texels wide), or NULL: not converted yet or did not fit */
static const NdsTexSlot *frontSlot(unsigned tpage, unsigned clut, unsigned w, unsigned half)
{
    if (s_owner != 2) frontReset();
    const unsigned depth = (tpage >> 7) & 3;
    if (depth == 2) clut = 0;
    else w = 0;
    for (unsigned i = 0; i < s_nfs; i++)
        if (s_fs[i].tpage == tpage && s_fs[i].clut == clut && s_fs[i].w == w && s_fs[i].half == half) {
            s_fs[i].used = s_frontFrame;
            return s_fs[i].state == FS_READY && s_fs[i].s.tex ? &s_fs[i].s : 0;
        }
    if (s_nfs == FS_MAX) return 0;
    s_fs[s_nfs].tpage = (uint16_t)tpage, s_fs[s_nfs].clut = (uint16_t)clut, s_fs[s_nfs].w = (uint16_t)w;
    s_fs[s_nfs].state = FS_PENDING;
    s_fs[s_nfs].half = (uint8_t)half;
    s_fs[s_nfs].used = s_frontFrame;
    s_fs[s_nfs].s.tex = 0;
    s_nfs++, s_nPending++;
    return 0;
}

const NdsTexSlot *ndsFrontTex(unsigned tpage, unsigned clut, unsigned w) { return frontSlot(tpage, clut, w, 0); }
/* a menu model's page (user, 2026-12-20: the models' textures are far more than the screen shows): half size each way, a quarter of the memory */
const NdsTexSlot *ndsFrontTexModel(unsigned tpage, unsigned clut) { return frontSlot(tpage, clut, 0, ((tpage >> 7) & 3) < 2); }

void ndsFrontStats(int out[4])
{
    out[0] = (int)s_nfs, out[1] = out[2] = 0, out[3] = (int)s_nPending;
    for (unsigned i = 0; i < s_nfs; i++)
        if (s_fs[i].state == FS_READY) { if (s_fs[i].s.tex) out[1]++; else out[2]++; }
}

static void frontConvert(unsigned i)
{
    const unsigned tpage = s_fs[i].tpage, depth = (tpage >> 7) & 3;
    s_w15 = s_fs[i].w ? s_fs[i].w : 256;
    if (s_fs[i].half && depth < 2 && s_pageOff[(tpage & 31) | (depth << 5)] == -2) s_shrink[(tpage & 31) | (depth << 5)] = 1;
    if (s_fs[i].state == FS_DIRTY) { /* copy again where it lives */
        const unsigned key = (tpage & 31) | (depth << 5);
        if (s_pageOff[key] >= 0) {
            if (depth < 2 && s_shrink[key]) fillPageHalf(tpage, s_pageOff[key], depth);
            else fillPage(tpage, s_pageOff[key], depth == 2 ? s_w15 : depth ? 128 : 64);
        }
        if (depth < 2 && s_palOff[s_fs[i].clut] < 0xFFFE) fillPal(s_fs[i].clut, depth, (uint32_t)s_palOff[s_fs[i].clut] * 16);
    }
    makeSlot(tpage, s_fs[i].clut, &s_fs[i].s);
    s_fs[i].state = FS_READY;
}

/* convert what ndsFrontTex was asked for; 1 when texture memory was written (the caller has no frame in flight) */
int ndsFrontCommit(void)
{
    if (s_owner != 2 || !s_nPending) return 0;
    int fresh = 0;
    for (unsigned i = 0; i < s_nfs; i++) fresh |= s_fs[i].state == FS_PENDING;
    fresh |= s_forceFresh, s_forceFresh = 0;
    if (fresh) { /* a new page: nothing may be reading texture memory (an empty frame, then two vertical blanks) */
        glFlush(0);
        swiWaitForVBlank();
        swiWaitForVBlank();
    } else {     /* only copies in place (a tint): the rasteriser is idle in the vertical blank, and the copy is short */
        swiWaitForVBlank();
    }
    vramSetBankA(VRAM_A_LCD);
    vramSetBankB(VRAM_B_LCD);
    vramSetBankC(VRAM_C_LCD);
    vramSetBankD(VRAM_D_LCD);
    vramSetBankE(VRAM_E_LCD);
    const int fail = g_ndsGx.texFail;
    for (unsigned i = 0; i < s_nfs; i++)
        if (s_fs[i].state == FS_PENDING || s_fs[i].state == FS_DIRTY) frontConvert(i);
    if (g_ndsGx.texFail != fail) { /* memory ran out (the pages of screens that are gone are dead weight): lay out again what the last frames asked for */
        unsigned n = 0;
        static struct { uint16_t tpage, clut, w; uint8_t half; unsigned used; } keep[FS_MAX];
        for (unsigned i = 0; i < s_nfs; i++)
            if (s_frontFrame - s_fs[i].used <= 2)
                keep[n].tpage = s_fs[i].tpage, keep[n].clut = s_fs[i].clut, keep[n].w = s_fs[i].w, keep[n].half = s_fs[i].half,
                keep[n].used = s_fs[i].used, n++;
        frontReset();
        for (unsigned i = 0; i < n; i++) {
            s_fs[i].tpage = keep[i].tpage, s_fs[i].clut = keep[i].clut, s_fs[i].w = keep[i].w, s_fs[i].half = keep[i].half;
            s_fs[i].used = keep[i].used, s_fs[i].state = FS_PENDING, s_fs[i].s.tex = 0;
            frontConvert(i);
        }
        s_nfs = n;
    }
    {   /* a page that still got no memory (the racers' whole pages on the podium screen): once more at half size each way, a quarter of it */
        int again = 0;
        for (unsigned i = 0; i < s_nfs; i++) {
            const unsigned depth = (s_fs[i].tpage >> 7) & 3;
            if (s_fs[i].state != FS_READY || s_fs[i].s.tex || depth >= 2) continue;
            const unsigned key = (s_fs[i].tpage & 31) | (depth << 5);
            if (s_shrink[key]) continue;
            s_shrink[key] = 1, s_pageOff[key] = -2, s_fs[i].half = 1, s_fs[i].state = FS_PENDING, again = 1;
        }
        if (again) {
            for (unsigned i = 0; i < s_nfs; i++)
                if (s_fs[i].state == FS_PENDING) frontConvert(i);
        }
    }
    s_nPending = 0;
    g_ndsGx.texKb = (int)(s_texTop >> 10);
    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankC(VRAM_C_TEXTURE);
    vramSetBankD(VRAM_D_TEXTURE);
    vramSetBankE(VRAM_E_TEX_PALETTE);
    return 1;
}
