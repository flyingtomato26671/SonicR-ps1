/**
 * front_nds.c — the menus' and the title's 2D layer on the DS (game/front.c builds the list, this draws it).
 *
 * front.c's primitives (g_srFront, g_srFrontOrder: far to near, 320 x 240, GPU colours and blends) become GX quads under
 * identity matrices, each one a step nearer than the one before (the painter's order with a depth buffer), exactly as the
 * race HUD is drawn (world_nds.c). Textures: tex_nds.c converts the pages the list names (ndsFrontTex / ndsFrontCommit).
 * Blends: the DS has no additive blend, so half and half is alpha 16/31, B + F is alpha 24 (a lighter overlay), B + F/4 is
 * alpha 8 — the nearest of its modes, simplified and not removed (plan D17).
 * The menu scene's 3D models (front.c's SrFrontModel: the title's and the options' scenes) are transformed here with the
 * PlayStation GTE's arithmetic, culled and lit as render/front.cpp does, and drawn as Gouraud textured quads between the
 * list's primitives by depth. Not drawn yet: the podium racers (character select, results). Never drawn: the title's env-mapped
 * "R" and the results' trophy (user, 2026-12-20: the title without reflections).
 */
#include <nds.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nds_gx.h"
#define SR_ENV_DEFINE /* the title "R"'s tables (gen/srenvmap.h) */
#include "game/front.h"
#include "gen/srenvmap.h"

/* the PlayStation's 320 x 240 screen as GX coordinates under an identity projection (the same as world_nds.c's sky) */
static inline int fx(int x) { return x * 128 / 5 - 4096; }
static inline int fy(int y) { return 4096 - y * 512 / 15; }

static inline uint32_t gx15(uint32_t bgr)
{
    uint32_t r = (bgr & 0xFF) >> 2, g = ((bgr >> 8) & 0xFF) >> 2, b = ((bgr >> 16) & 0xFF) >> 2; /* 0x80 = 1.0 = 31 */
    if (r > 31) r = 31;
    if (g > 31) g = 31;
    if (b > 31) b = 31;
    return r | (g << 5) | (b << 10);
}

static const uint8_t kAlpha[4] = {31, 16, 24, 8}; /* SR_FB_OPAQUE, HALF, ADD, QUARTER */
static int s_seq;                                  /* primitives drawn this frame: the depth step */
static int s_step = 12;                            /* depth units a primitive is nearer than the one before (fewer when models add faces) */
static int s_trans;                                /* alternates the polygon id of translucent quads */

static uint32_t s_lastTex, s_lastPal;

static inline void bind(const NdsTexSlot *t)
{
    if (t->tex != s_lastTex) { GFX_TEX_FORMAT = t->tex & ~(3u << 30); s_lastTex = t->tex; }
    if (t->pal != s_lastPal) { GFX_PAL_FORMAT = t->pal; s_lastPal = t->pal; }
}

static inline void polyFormat(int blend)
{
    if (blend == SR_FB_OPAQUE) GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(8);
    else GFX_POLY_FORMAT = POLY_ALPHA(kAlpha[blend & 3]) | POLY_CULL_NONE | POLY_ID(10 + (s_trans++ & 1));
}

/* the texture a primitive names, or NULL: a 15-bit page is 256 texels (the picture's second half: 64) wide */
static const NdsTexSlot *primTex(const struct SrFrontPrim *p)
{
    const unsigned tp = p->tpage & 0x19F;
    const unsigned kind = (p->colour >> 24) & 3;
    unsigned w = 0;
    if (((tp >> 7) & 3) == 2) {
        const unsigned need = (kind == SR_FP_SPRITE ? (unsigned)p->u[0] + (unsigned)p->x[1] : 256u);
        w = need > 128 ? 256 : need > 64 ? 128 : 64;
    }
    return ndsFrontTex(tp, p->clut, w);
}

static void drawPrim(const struct SrFrontPrim *p)
{
    const unsigned kind = (p->colour >> 24) & 3, blend = (p->colour >> 26) & 3;
    const int z = -100 - (s_seq++ * s_step);
    int x[4], y[4], u[4], v[4];
    if (kind == SR_FP_FLAT) {
        polyFormat(blend);
        GFX_TEX_FORMAT = 0;
        s_lastTex = 0;
        GFX_BEGIN = 1;
        GFX_COLOR = gx15(p->colour);
        static const unsigned ord[4] = {0, 1, 3, 2};
        for (int k = 0; k < 4; k++) {
            GFX_VERTEX16 = ((uint32_t)(uint16_t)fy(p->y[ord[k]]) << 16) | (uint16_t)fx(p->x[ord[k]]);
            GFX_VERTEX16 = (uint16_t)z;
        }
        GFX_END = 0;
        return;
    }
    const NdsTexSlot *ts = primTex(p);
    if (!ts) return;
    if (kind == SR_FP_SPRITE) {
        const int w = p->x[1], h = p->y[1];
        x[0] = x[3] = p->x[0], x[1] = x[2] = p->x[0] + w;
        y[0] = y[1] = p->y[0], y[2] = y[3] = p->y[0] + h;
        u[0] = u[3] = p->u[0] * 16 + 1, u[1] = u[2] = (p->u[0] + w) * 16 - 1;
        v[0] = v[1] = p->v[0] * 16 + 1, v[2] = v[3] = (p->v[0] + h) * 16 - 1;
    } else { /* the GPU's order 0 1 / 2 3 as the perimeter 0 1 3 2; texel centres */
        static const unsigned ord[4] = {0, 1, 3, 2};
        for (int k = 0; k < 4; k++) {
            x[k] = p->x[ord[k]], y[k] = p->y[ord[k]];
            u[k] = p->u[ord[k]] * 16 + 8, v[k] = p->v[ord[k]] * 16 + 8;
        }
    }
    polyFormat(blend);
    bind(ts);
    GFX_BEGIN = 1;
    GFX_COLOR = gx15(p->colour);
    for (int k = 0; k < 4; k++) {
        GFX_TEX_COORD = (uint32_t)(u[k] & 0xFFFF) | ((uint32_t)v[k] << 16);
        GFX_VERTEX16 = ((uint32_t)(uint16_t)fy(y[k]) << 16) | (uint16_t)fx(x[k]);
        GFX_VERTEX16 = (uint16_t)z;
    }
    GFX_END = 0;
}

/* the title's "PRESS START BUTTON": one Gouraud quad in the GPU's order with per-corner colours */
static const NdsTexSlot *logoTex(void)
{
    return ndsFrontTex(g_srFrontLogo.tpage & 0x19F, g_srFrontLogo.clut, 0);
}

static void drawLogo(void)
{
    const struct SrFrontLogo *o = &g_srFrontLogo;
    const NdsTexSlot *ts = logoTex();
    if (!ts) return;
    const int z = -100 - (s_seq++ * s_step);
    static const unsigned ord[4] = {0, 1, 3, 2};
    polyFormat(SR_FB_OPAQUE);
    bind(ts);
    GFX_BEGIN = 1;
    for (int k = 0; k < 4; k++) {
        const unsigned i = ord[k];
        GFX_COLOR = gx15(o->bgr[i]);
        GFX_TEX_COORD = (uint32_t)((o->u[i] * 16 + 8) & 0xFFFF) | ((uint32_t)(o->v[i] * 16 + 8) << 16);
        GFX_VERTEX16 = ((uint32_t)(uint16_t)fy(o->y[i]) << 16) | (uint16_t)fx(o->x[i]);
        GFX_VERTEX16 = (uint16_t)z;
    }
    GFX_END = 0;
}


/* ---- the menu scene's models (render/front.cpp drawModel, with the GTE's arithmetic in C) ---- */
extern int g_sinTable[5120];
extern int g_ndsWide; /* world_nds.c */
#define MAXV 512 /* SR_FRONT_3D_VERTS */
#define MAXFACES 1400
static int16_t s_mx[MAXV], s_my[MAXV];
static int32_t s_mz[MAXV];
static uint32_t s_mrgb[MAXV];
#define MFace NdsFrontFace /* a face with its corners already projected and lit (nds_gx.h) */
static struct MFace s_mf[MAXFACES];
static unsigned s_nmf;
static unsigned s_modelsDrawn;
int g_ndsFrontDiag[3]; /* prims, model faces (all kinds), env faces: stats page 1 in the menus */

static inline uint32_t chan8(int b) { return (uint32_t)(b < 0 ? 0 : b > 255 ? 255 : b); }

/* RTPT over a model's vertices: the rotation r (4.12) and translation tr as the GTE takes them, the projection H / OFX / OFY (16.16) */
static void transformModel(const struct SrFrontModel *m)
{
    const uint32_t *v = (const uint32_t *)m->v;
    const int32_t r0 = m->r[0], r1 = m->r[1], r2 = m->r[2], r3 = m->r[3], r4 = m->r[4], r5 = m->r[5], r6 = m->r[6], r7 = m->r[7], r8 = m->r[8];
    const unsigned nv = m->nv < MAXV ? m->nv : MAXV;
    for (unsigned i = 0; i < nv; i++) {
        const int32_t vx = (int16_t)(v[2 * i] & 0xFFFF), vy = (int16_t)(v[2 * i] >> 16), vz = (int16_t)(v[2 * i + 1] & 0xFFFF);
        const int32_t cx = m->tr[0] + ((r0 * vx + r1 * vy + r2 * vz) >> 12);
        const int32_t cy = m->tr[1] + ((r3 * vx + r4 * vy + r5 * vz) >> 12);
        int32_t cz = m->tr[2] + ((r6 * vx + r7 * vy + r8 * vz) >> 12);
        if (cz < 0) cz = 0;
        if (cz > 0xFFFF) cz = 0xFFFF;
        s_mz[i] = cz;
        int32_t q = 0x1FFFF;
        if (cz * 2 > m->h) q = (int32_t)(((int64_t)m->h << 16) / (cz ? cz : 1));
        if (q > 0x1FFFF) q = 0x1FFFF;
        const int32_t ix = cx > 32767 ? 32767 : cx < -32768 ? -32768 : cx, iy = cy > 32767 ? 32767 : cy < -32768 ? -32768 : cy;
        int32_t sx = (int32_t)(((int64_t)m->ofx + (int64_t)ix * q) >> 16), sy = (int32_t)(((int64_t)m->ofy + (int64_t)iy * q) >> 16);
        if (g_ndsWide) sx = 160 + (sx - 160) * 5 / 6; /* the 16:10 squash: the display stretches it back */
        s_mx[i] = (int16_t)(sx > 1023 ? 1023 : sx < -1024 ? -1024 : sx);
        s_my[i] = (int16_t)(sy > 1023 ? 1023 : sy < -1024 ? -1024 : sy);
        int c[3];
        if (m->emerald) {
            const int p[3] = {vx, vy, vz};
            for (int k = 0; k < 3; k++) c[k] = (g_sinTable[(p[k] + m->em[k]) & 0xFFF] * 0x40 + 0x100020) >> 13;
        } else {
            const uint32_t w = v[2 * i + 1] >> 16;
            for (int k = 0; k < 3; k++) {
                const int b = (int)(w >> (5 * k) & 31);
                int lit = (b << 3 | b >> 2) + m->em[k];
                lit = lit > 255 ? 255 : lit;
                c[k] = ((lit << 13) + m->tint[k]) >> 13;
            }
        }
        s_mrgb[i] = chan8(c[0]) | chan8(c[1]) << 8 | chan8(c[2]) << 16;
    }
}

static struct { uint16_t tp, cl; uint8_t racer; const NdsTexSlot *s; } s_mtc[8]; /* the slots the last faces used; emptied each frame (a relayout moves them) */
static unsigned s_mtNext;
static const NdsTexSlot *faceTex(unsigned tpage, unsigned clut, int racer)
{
    const unsigned key = tpage & 0x19F;
    for (int i = 0; i < 8; i++)
        if (s_mtc[i].s && s_mtc[i].tp == key && s_mtc[i].cl == clut && s_mtc[i].racer == racer) return s_mtc[i].s;
    const NdsTexSlot *s = racer ? ndsFrontTex(key, clut, 0) : ndsFrontTexModel(key, clut);
    if (s) {
        const unsigned k = s_mtNext++ & 7;
        s_mtc[k].tp = (uint16_t)key, s_mtc[k].cl = (uint16_t)clut, s_mtc[k].racer = (uint8_t)racer, s_mtc[k].s = s;
    }
    return s;
}

/* every face's page, so that the commit converts them before the frame draws; the faces that survive the culling go in s_mf by depth */
static void requestModelPages(void)
{
    const int nm = g_srFrontModelCount;
    for (int i = 0; i < nm; i++) {
        const struct SrFrontModel *m = &g_srFrontModels[i];
        const uint8_t *f = (const uint8_t *)m->f;
        const uint32_t *tr = (const uint32_t *)m->t;
        if (!f || !tr) continue;
        for (unsigned fi = 0; fi < m->nf; fi++, f += 8) {
            const uint32_t *t = tr + 3u * (f[4] | (uint32_t)f[5] << 8);
            (void)faceTex((t[1] >> 16) & 0xFFFF, t[0] >> 16, 0);
        }
    }
}

/* the racers' two shared pages, when a podium shows them */
static void requestRacerPages(void)
{
    if (!g_srFrontPodium || g_srFrontPodiumCount <= 0) return;
    (void)faceTex((320 / 64) | (1 << 4) | (1 << 7), 509u << 6, 1);
    (void)faceTex((448 / 64) | (1 << 4) | (1 << 7), 510u << 6, 1);
}

static int cmpFace(const void *a, const void *b)
{
    const struct MFace *x = a, *y = b;
    return (int)y->z - (int)x->z; /* far (large) first */
}

/* the faces of every model that pass the game's own tests: behind the eye or past the far clip, back faces, off the screen */
static void collectEnvFaces(void);
static void collectModelFaces(void)
{
    s_nmf = 0;
    const int nm = g_srFrontModels ? g_srFrontModelCount : 0;
    for (int i = 0; i < nm; i++) {
        const struct SrFrontModel *m = &g_srFrontModels[i];
        if (!m->v || !m->f || !m->t || m->nv > MAXV) continue;
        transformModel(m);
        const uint8_t *f = (const uint8_t *)m->f;
        for (unsigned fi = 0; fi < m->nf && s_nmf < MAXFACES; fi++, f += 8) {
            const unsigned hi = f[7], flags = f[6];
            unsigned ix[4];
            for (int k = 0; k < 4; k++) ix[k] = f[k] | ((hi >> k) & 1) << 8;
            const int quad = (flags & 0x80) != 0, nc = quad ? 4 : 3;
            int bad = 0;
            int32_t sum = 0;
            for (int k = 0; k < nc; k++) {
                if (ix[k] >= m->nv) { bad = 1; break; }
                const int32_t zz = s_mz[ix[k]];
                if (zz < 16 || zz > m->far) { bad = 1; break; }
                sum += zz;
            }
            if (bad) continue;
            if (!(flags & 4)) {
                const int32_t cr = (s_my[ix[0]] - s_my[ix[1]]) * (s_mx[ix[2]] - s_mx[ix[1]]) - (s_mx[ix[0]] - s_mx[ix[1]]) * (s_my[ix[2]] - s_my[ix[1]]);
                if (cr < 0) {
                    if (!quad || !(flags & 2)) continue;
                    const int32_t c2 = (s_my[ix[0]] - s_my[ix[2]]) * (s_mx[ix[3]] - s_mx[ix[2]]) - (s_mx[ix[0]] - s_mx[ix[2]]) * (s_my[ix[3]] - s_my[ix[2]]);
                    if (c2 < 0) continue;
                }
            }
            int x0 = s_mx[ix[0]], x1 = x0, y0 = s_my[ix[0]], y1 = y0;
            for (int k = 1; k < nc; k++) {
                const int px = s_mx[ix[k]], py = s_my[ix[k]];
                x0 = px < x0 ? px : x0, x1 = px > x1 ? px : x1, y0 = py < y0 ? py : y0, y1 = py > y1 ? py : y1;
            }
            if (x1 < 0 || y1 < 0 || x0 > 319 || y0 > 239) continue;
            struct MFace *o = &s_mf[s_nmf++];
            o->z = (uint16_t)((sum / nc) >> 1), o->quad = (uint8_t)quad, o->racer = 0;
            const uint32_t *t = (const uint32_t *)m->t + 3u * (f[4] | (uint32_t)f[5] << 8);
            o->tpage = (uint16_t)((t[1] >> 16) & 0xFFFF), o->clut = (uint16_t)(t[0] >> 16);
            const unsigned uv[4] = {t[0] & 0xFFFF, t[1] & 0xFFFF, t[2] & 0xFFFF, t[2] >> 16};
            for (int k = 0; k < nc; k++) {
                const uint32_t c = s_mrgb[ix[k]];
                o->x[k] = s_mx[ix[k]], o->y[k] = s_my[ix[k]], o->rgb[k] = (uint16_t)gx15(c);
                o->u[k] = (uint16_t)((uv[k] & 0xFF) * 16 + 8), o->v[k] = (uint16_t)(((uv[k] >> 8) & 0xFF) * 16 + 8);
            }
        }
    }
    collectEnvFaces();
    if (g_srFrontPodium && g_srFrontPodiumCount > 0 && s_nmf < MAXFACES) s_nmf += (unsigned)ndsPodiumFaces(&s_mf[s_nmf], (int)(MAXFACES - s_nmf));
}


/* The env-mapped models (render/envmap.cpp in C): the title's "R" and the results' trophy. Projected with the game's maths into
 * the same faces as the models; each triangle's bucket is its depth sum / 3 / 2, so it falls among the primitives as the console's does. */
extern int g_sinTable[];
extern int g_dispCenterX, g_dispCenterY, g_dispProjScaleX, g_dispProjScaleY;
extern int g_clipLeft, g_clipRight, g_clipTop, g_clipBottom;

static uint32_t isqrt32(uint32_t n)
{
    uint32_t root = 0, bit = 1u << 30;
    while (bit > n) bit >>= 2;
    while (bit) {
        if (n >= root + bit) n -= root + bit, root = (root >> 1) + bit;
        else root >>= 1;
        bit >>= 2;
    }
    return root;
}

static void envUV(const int32_t *m, const struct SrEnvVertex *p, int *uo, int *vo)
{
    const int32_t nx = p->nx, ny = -p->ny, nz = p->nz;
    const int32_t tn0 = (nx * m[0] + ny * m[4] + nz * m[8]) / 4096;
    const int32_t tn1 = (nx * m[1] + ny * m[5] + nz * m[9]) / 4096;
    const int32_t tn2 = (nx * m[2] + ny * m[6] + nz * m[10]) / 4096;
    const int32_t dot = (tn2 * -4096) / 4096;
    int32_t u, v;
    if (dot >= 0) {
        const int32_t refX = (tn0 * dot) / 2048, refY = (tn1 * dot) / 2048, refZ = (tn2 * dot) / 2048 + 4096;
        const int32_t mag = (int32_t)isqrt32((uint32_t)(refX * refX + refY * refY)) + 1;
        const int32_t normX = (refX * 4096) / mag, normY = (-refY * 4096) / mag;
        int32_t arg = refZ * 2 + 0x2000;
        arg = arg < 0 ? 0 : arg > 16384 ? 16384 : arg;
        const int32_t scale = (int32_t)isqrt32((uint32_t)(arg >> 4) * 16u);
        u = normX * scale * 8 + 0x400000;
        v = normY * scale * 8 + 0x400000;
    } else {
        u = v = 0x1000 * 0x400 + 0x200;
    }
    int32_t tu = u >> 16, tv = v >> 16;
    tu = tu < 0 ? 0 : tu > 127 ? 127 : tu;
    tv = tv < 0 ? 0 : tv > 127 ? 127 : tv;
    *uo = tu, *vo = tv;
}

static void collectEnvFaces(void)
{
    const struct SrEnvCall *c = &g_srFrontEnv;
    if (!c->active) return;
    struct SrEnvMesh kR = {SR_ENV_R_VERTICES, SR_ENV_R_TRIANGLES, srEnvRVertex, &srEnvRTriangle[0][0], srEnvRRed};
    const struct SrEnvMesh *mesh = c->mesh ? c->mesh : &kR;
    if (mesh->nv > SR_ENV_MAX_VERTICES || mesh->nt > SR_ENV_MAX_TRIANGLES || !mesh->v || !mesh->t) return;
    #define SINT(a) g_sinTable[(a) & 4095]
    #define COST(a) g_sinTable[((a) & 4095) + 1024]
    const int32_t sA = SINT(c->rotA) >> 2, cA = COST(c->rotA) >> 2, sB = SINT(c->rotB) >> 2, cB = COST(c->rotB) >> 2;
    const int32_t sC = SINT(c->rotC) >> 2, cC = COST(c->rotC) >> 2;
    int32_t m[12] = {0};
    m[0] = (cC * cB) >> 12;
    m[1] = (((sC * cB) >> 12) * cA + sB * sA) >> 12;
    m[2] = ((-sB) * cA + ((sC * cB) >> 12) * sA) >> 12;
    m[4] = -sC;
    m[5] = (cC * cA) >> 12;
    m[6] = (cC * sA) >> 12;
    m[8] = (sB * cC) >> 12;
    m[9] = (((sB * sC) >> 12) * cA - cB * sA) >> 12;
    m[10] = (cB * cA + sA * ((sB * sC) >> 12)) >> 12;
    static int32_t ez[SR_ENV_MAX_VERTICES];
    static int16_t esx[SR_ENV_MAX_VERTICES], esy[SR_ENV_MAX_VERTICES];
    for (int i = 0; i < mesh->nv; i++) {
        const struct SrEnvVertex *p = &mesh->v[i];
        const int32_t rx = p->x / 8, ry = -p->y / 8, rz = p->z / 8;
        ez[i] = c->zBase + (rx * m[2] + ry * m[6] + rz * m[10]) / 4096;
        esx[i] = esy[i] = 0;
        if (ez[i] > 0) {
            const int32_t xc = c->xOff + (rx * m[0] + ry * m[4] + rz * m[8]) / 4096;
            const int32_t yc = c->yOff + (rx * m[1] + ry * m[5] + rz * m[9]) / 4096;
            esx[i] = (int16_t)(g_dispCenterX + (xc * g_dispProjScaleX) / ez[i]);
            esy[i] = (int16_t)(g_dispCenterY - (yc * g_dispProjScaleY) / ez[i]);
        }
    }
    for (int t = 0; t < mesh->nt && s_nmf < MAXFACES; t++) {
        const unsigned ia = mesh->t[3 * t], ib = mesh->t[3 * t + 1], id = mesh->t[3 * t + 2];
        if (ia >= mesh->nv || ib >= mesh->nv || id >= mesh->nv) continue;
        if (ez[ia] + c->zNearBias < 1 || ez[ib] + c->zNearBias < 1 || ez[id] + c->zNearBias < 1) continue;
        if ((esy[ia] - esy[ib]) * (esx[id] - esx[ib]) - (esy[id] - esy[ib]) * (esx[ia] - esx[ib]) < 0) continue;
        if (esx[ia] < g_clipLeft && esx[ib] < g_clipLeft && esx[id] < g_clipLeft) continue;
        if (esx[ia] > g_clipRight && esx[ib] > g_clipRight && esx[id] > g_clipRight) continue;
        if (esy[ia] < g_clipTop && esy[ib] < g_clipTop && esy[id] < g_clipTop) continue;
        if (esy[ia] > g_clipBottom && esy[ib] > g_clipBottom && esy[id] > g_clipBottom) continue;
        struct MFace *o = &s_mf[s_nmf++];
        const unsigned vi[3] = {ia, ib, id};
        const int32_t zs = (ez[ia] + ez[ib] + ez[id]) / 3;
        o->z = (uint16_t)(zs < 0 ? 0 : zs > 0x1FFFE ? 0xFFFF : zs >> 1);
        o->quad = 0, o->racer = 0;
        o->tpage = 0xFFFF, o->clut = 0; /* no texture: solid colours (user, 2026-12-22: the reflection lagged), shaded by the facing */
        for (int k = 0; k < 3; k++) {
            const struct SrEnvVertex *pv = &mesh->v[vi[k]];
            const int32_t tn2 = (pv->nx * m[2] + (-pv->ny) * m[6] + pv->nz * m[10]) / 4096;
            int dot = -tn2; /* 4096: facing the eye */
            dot = dot < 0 ? 0 : dot > 4096 ? 4096 : dot;
            const int sh = 10 + (21 * dot >> 12); /* 10..31 */
            const int red = mesh->red && ((mesh->red[vi[k] >> 5] >> (vi[k] & 31)) & 1);
            const unsigned r = !mesh->red ? sh : red ? sh : 0, g = !mesh->red ? sh * 24 / 31 : red ? sh / 8 : sh / 8, b = !mesh->red ? sh * 8 / 31 : red ? 0 : sh;
            o->x[k] = (int16_t)(esx[vi[k]] >> 1), o->y[k] = (int16_t)(esy[vi[k]] >> 1);
            o->rgb[k] = (uint16_t)(r | g << 5 | b << 10);
            o->u[k] = o->v[k] = 0;
        }
    }
}

/* one collected face */
static void drawModelFace(const struct MFace *mf)
{
    const int quad = mf->quad, nc = quad ? 4 : 3;
    const int solid = mf->tpage == 0xFFFF; /* the env-mapped models: solid colours */
    const NdsTexSlot *ts = solid ? 0 : faceTex(mf->tpage, mf->clut, mf->racer);
    if (!solid && (!ts || !ts->tex)) return;
    const unsigned sh = solid ? 0 : (ts->tex >> 30) & 1; /* a half-size page: the coordinates halve */
    const int z = -100 - (s_seq++ * s_step);
    polyFormat(SR_FB_OPAQUE);
    if (solid) GFX_TEX_FORMAT = 0, s_lastTex = 0;
    else bind(ts);
    GFX_BEGIN = quad ? 1 : 0;
    for (int k = 0; k < nc; k++) {
        GFX_COLOR = mf->rgb[k];
        if (!solid) GFX_TEX_COORD = (uint32_t)((mf->u[k] >> sh) & 0xFFFF) | ((uint32_t)(mf->v[k] >> sh) << 16);
        GFX_VERTEX16 = ((uint32_t)(uint16_t)fy(mf->y[k]) << 16) | (uint16_t)fx(mf->x[k]);
        GFX_VERTEX16 = (uint16_t)z;
    }
    GFX_END = 0;
    s_modelsDrawn++;
}

void ndsFrontDraw(void)
{
    ndsFrontFrame();
    if (!g_srFront || !g_srFrontOrder || !g_srFrontZ) return;
    const int n = g_srFrontCount;
    {   /* the transition circle (RenderFadeOverlay: black flat primitives at depth 0, a ring whose hole shrinks to nothing): the next
         * screen's pages are loaded while it is closed (user, 2026-12-20: load when the circle is completely closed), so every page and
         * palette of the old screen is dropped on the frames it is closed when something was uploaded since, and once on the first frame it opens */
        static int s_closedPrev;
        static unsigned s_revSeen;
        int iris = 0, hole = 0, nblack = 0;
        for (int i = 0; i < n; i++) {
            const struct SrFrontPrim *p = &g_srFront[g_srFrontOrder[i]];
            if (((p->colour >> 24) & 3) != SR_FP_FLAT || (p->colour & 0xFFFFFFu) != 0 || g_srFrontZ[g_srFrontOrder[i]] != 0) continue;
            nblack++;
            int near = 1 << 20; /* the corner nearest the screen's centre: the hole's radius at this segment */
            for (int k = 0; k < 4; k++) {
                const int dx = p->x[k] - 160, dy = p->y[k] - 120, d = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
                if (d < near) near = d;
            }
            if (near > hole) hole = near;
        }
        iris = nblack >= 8; /* the ring is 32 segments (a few may be culled); a lone black quad (select-mode screen) is not it */
        const int closed = iris && hole <= 6; /* a few pixels (the ring's inner corners, taxicab distance) */
        if ((closed || (s_closedPrev && !closed)) && g_ndsVramRev != s_revSeen) {
            ndsFrontReset(); /* from nothing: only what the new screen asks for gets memory */
            s_revSeen = g_ndsVramRev;
        }
        s_closedPrev = closed;
    }

    /* the pages this frame needs, converted before anything is drawn */
    for (int i = 0; i < n; i++) {
        const struct SrFrontPrim *p = &g_srFront[g_srFrontOrder[i]];
        if (((p->colour >> 24) & 3) != SR_FP_FLAT) (void)primTex(p);
    }
    if (g_srFrontLogo.active) (void)logoTex();
    memset(s_mtc, 0, sizeof s_mtc);
    const int env = g_srFrontEnv.active;
    const int models = (g_srFrontModels && g_srFrontModelCount > 0) || env;
    const int podium = g_srFrontPodium && g_srFrontPodiumCount > 0;
    if (podium) requestRacerPages(); /* before the models: the podium racer is what the screen is for, and the first asked get the memory */
    if (models) requestModelPages();
    ndsFrontCommit();
    memset(s_mtc, 0, sizeof s_mtc); /* the commit may have moved the slots */
    if (models || podium) collectModelFaces(); else s_nmf = 0;
    if (s_nmf > 1) qsort(s_mf, s_nmf, sizeof s_mf[0], cmpFace);
    {   /* the depth step: the sequence is every primitive and face, inside the range the geometry engine keeps (-100 .. -4000) */
        const int items = n + (int)s_nmf + 1;
        s_step = items <= 316 ? 12 : 3800 / items;
        if (s_step < 1) s_step = 1;
    }
    s_modelsDrawn = 0;
    g_ndsFrontDiag[0] = n, g_ndsFrontDiag[1] = (int)s_nmf, g_ndsFrontDiag[2] = env ? g_srFrontEnv.active : 0;
    unsigned mi = 0;

    glClearColor(0, 0, 0, 31);
    MATRIX_CONTROL = GL_PROJECTION;
    MATRIX_IDENTITY = 0;
    MATRIX_CONTROL = GL_MODELVIEW;
    MATRIX_IDENTITY = 0;
    s_lastTex = s_lastPal = 0xFFFFFFFFu;
    s_seq = 0;
    s_trans = 0;
    int logo = g_srFrontLogo.active;
    for (int i = 0; i < n; i++) {
        const int idx = g_srFrontOrder[i];
        while (mi < s_nmf && s_mf[mi].z > g_srFrontZ[idx]) drawModelFace(&s_mf[mi++]); /* the faces farther than this primitive */
        if (logo && g_srFrontZ[idx] <= g_srFrontLogo.bucket) drawLogo(), logo = 0;
        drawPrim(&g_srFront[idx]);
    }
    while (mi < s_nmf) drawModelFace(&s_mf[mi++]);
    if (logo) drawLogo();
    glFlush(1); /* translucent polygons in submission order; swap at the next vertical blank */
}

/* the PlayStation's front-end overlay does not exist here: front.c's race load tells it the arena is gone */
void sr_frontOverlayLost(void) {}
