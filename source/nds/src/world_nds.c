/**
 * world_nds.c — the track drawn by the DS's geometry engine (phase N1a, first light).
 *
 * What is drawn: the course pack's track parts (docs/ps1/asset-format.md), as the PlayStation's world renderer sees
 * them: strip faces of four vertices (vertex 2f, 2f+1, 2f+3, 2f+2), each with a texture reference, vertex colours
 * (15-bit, a PlayStation GPU colour where 16 of 31 is neutral) or one flat colour. The camera is the game's own
 * (g_camInt*, g_viewMtx), so the picture follows the race logic.
 *
 * How, with no floating point and no per-vertex maths on the ARM:
 *  - Vertices are sent as the pack stores them: int16 world positions, read by the GX as 1.3.12 (value / 4096).
 *  - The model-view matrix carries the scale: the game's 4.12 view rows are loaded as entries of 20.12 raw value
 *    m << 12, so the view-space result is in world units (cx, cy, cz of the game's own formulae), and the translation
 *    is -R * camera. The projection then has w = cz and the x / y factors of the PlayStation's field of view
 *    (focal 256 on 320 x 240 = focal 204.8 on 256 x 192, the same picture).
 *  - Parts are culled with the game's sphere test (behind the eye, past the far distance, off the screen) and sent
 *    near to far, so that when the 6144-vertex budget runs out it is the far ones that are lost.
 *
 * Not yet: decorations, the ground grid, the sky, racers, back-face culling (faces are double sided), texture
 * animation. Each is a later piece of N1a.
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
#include "game/racers.h"
#include "game/objects.h"
#include "game/hud.h"
#include "game/sr_console.h"
#include "sonicr_globals.h"
#include <stdlib.h>
#include "dlist_nds.h"

extern int g_camIntX, g_camIntY, g_camIntZ;
extern int g_viewMtx[16];
extern int g_farClipDepth;
const uint8_t *sr_coursePack(uint32_t *generation);

NDS_DTCM_BSS NdsGxStats g_ndsGx;
NDS_DTCM_BSS static int skipV, skipP, skipT; /* why faces were dropped this frame: vertex room, polygon room, no texture (statistics page 1) */
struct NdsRacerDbg g_ndsRacerDbg[5];

// Draw distance of track and objects, scaled by the PC amnts
#define GROUND_FAR_PCT 100   /* the flat ground's draw distance, % of the PC's */
#define FAR_MIN_PCT      35
extern int g_ndsWide; /* the 16:10 squash (defined below) */
#define FAR_MAX_PCT      100 /* only self racer in view, use full draw distance */
#define FAR_PER_RACER    5   /* additional racers in view lower the ceiling */
#define FAR_START_PCT    50
#define WORK_HIGH_MS     31   /* last frame's work above target to scale back render distance */
#define POLY_EMPTY       1000 /* fast render distance increase when under */
#define POLY_LOW         1400 /* render distance increase when under */
#define POLY_HIGH        1650 /* render distance decrease when over */
#define POLY_FULL        1850 /* extra fast render distance decrease when under over this */
#define OBJ_FAR_PCT   30     /* the rings, the items and the other billboards keep their old reach: 30 % of the PC's */
#define LOD_ABS_PCT   18     /* the ground's LOD page starts at 18 % of the PC's distance (6 % and then 12 % were too near the player: user, 2026-12-19) */
#define HUD_DX        16     /* the 1:1 HUD is moved half a DS pixel right and down (GX clip units: 32 a pixel across, 42.7 down) */
#define HUD_DY        21
#define NEAR_PLANE    32
/* View space is world units / VIEW_DIV: the geometry engine clips with fixed-point products that overflow when the clip
 * coordinates are large (distant polygons crossing a screen edge flew across the whole screen at world-unit scale). */
#ifndef NDS_VIEW_SHIFT
#define NDS_VIEW_SHIFT 4
#endif
#define VIEW_SHIFT    NDS_VIEW_SHIFT
#define VERTEX_BUDGET (6144 - 64)
#define GROUND_POLY_CAP 2048 /* polygons the ground may take: the near blocks; the track keeps the rest */
#define GROUND_CAP    3200   /* vertices the ground may spend on full tiles (800 of them); the rest of its blocks come as one quad each, so that nothing is skipped while the engine has room */
static int s_polyBudget = 2048;          /* polygons a frame we send: falls when the frame's work runs over its 33 ms (see ndsWorldDraw) */
#ifdef NDS_ADAPT_BUDGET /* the budget follows the measured work: it stuck at 900 with work in the 27-32 ms band, so it is off until the frame is understood */
#define ADAPT_BUDGET 1
#else
#define ADAPT_BUDGET 0
#endif
#define POLY_BUDGET   s_polyBudget      /* the geometry engine keeps 2048 polygons a frame; measured, ~2000 of them take ~32 ms to draw */
#define MAX_CAND      4096   /* parts + decorations that passed the cull in one frame */

static uint32_t s_gen = 0xFFFFFFFFu;
static const struct SrCourseInfo *s_info;
static const struct SrPart *s_parts;
static const struct SrVertex *s_pv;
static const struct SrStripFace *s_pf;
static const struct SrTexRef *s_tref;
static const struct SrDeco *s_decos;
static const struct SrVertex *s_dv;
static const struct SrDecoFace *s_df;
static const struct SrDecoCluster *s_dcl;
static const struct SrGridInfo *s_grid;
static const uint8_t *s_gvis, *s_tmap;
static const struct SrGridLod *s_glod;
static const struct SrTexRef *s_gtrf;
/* ring doors (sr_course.c): the parts / decorations holding a door's faces are not baked: their TexRefs change with the game's state */
extern void sr_courseDoors(void);
extern unsigned sr_courseDoorList(const struct SrDoorGroup **g, const struct SrDoorFace **f);
#define NOBAKE_MAX 1536
static uint8_t s_noBake[NOBAKE_MAX]; /* by world-list index: parts, decorations, decoration pieces */
NDS_DTCM_BSS static uint32_t s_gridBlocks[32]; /* per block row: bit b = the 4 x 4 block holds a drawn tile */

void ndsGxInit(void)
{
    glInit();
    /* GL_BLEND: without it the engine ignores a polygon's alpha (1..30) and draws it opaque */
    glEnable(GL_TEXTURE_2D | GL_ALPHA_TEST | GL_BLEND | GL_ANTIALIAS); /* edge antialiasing: the engine does it on polygon edges at no cost to the CPU */
    glAlphaFunc(0);
    glClearColor(12, 20, 31, 31);   /* sky blue until the sky is drawn */
    glClearPolyID(0);
    glClearDepth(GL_MAX_DEPTH);
    glViewport(0, 0, 255, 191);
    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankC(VRAM_C_TEXTURE);
    vramSetBankD(VRAM_D_TEXTURE);
    vramSetBankE(VRAM_E_TEX_PALETTE);
}

extern uint32_t ndsTicks(void);
/* Profiling: the tick at the end of a phase of the world draw, and, with the statistics page showing (diag), the time the
 * geometry engine then still needs to finish what the phase sent (waited out, so the phases do not mix). The CPU time of a
 * phase is the difference of its marks; a phase whose "ge" is large is bound by the geometry engine, not by our code. */
NDS_DTCM_BSS static uint32_t s_waitAcc, s_fq, s_fn;
/* FIFO_SAMPLE: the geometry engine's command queue (0..256 entries) read as the loops run. Near 0 the engine is waiting for
 * us (our code is the limit); near 256 we are waiting for it (it is). PHASE closes a phase with the average. */
#define FIFO_SAMPLE() (s_fq += (GFX_STATUS >> 16) & 0x1FFu, s_fn++)
#define PHASE(i) do { FIFO_SAMPLE(); g_ndsGx.prof[i] = (int)(ndsTicks() - t0); g_ndsGx.fifoAvg[i] = s_fn ? (int)(s_fq / s_fn) : -1; s_fq = s_fn = 0; } while (0) /* platform_nds.c: the 32.7 kHz tick */
extern void ndsLoadingEnd(void); /* platform_nds.c */
static uint8_t *s_ccT, *s_ccD; /* the faces' cull classes (cullFor), per track face / decoration face; NULL: not kept */
#ifndef NDS_NO_DLIST
static void worldListsReset(void);
#endif
static void bindCourse(const uint8_t *pack)
{
#ifndef NDS_NO_DLIST
    worldListsReset();
#endif
    ndsLoadingEnd();
    uint32_t size;
    memset(s_noBake, 0, sizeof s_noBake);
    s_info = (const struct SrCourseInfo *)sr_packSection(pack, SRPK_ID('I', 'N', 'F', 'O'), &size);
    s_parts = (const struct SrPart *)sr_packSection(pack, SRPK_ID('P', 'A', 'R', 'T'), &size);
    s_pv = (const struct SrVertex *)sr_packSection(pack, SRPK_ID('P', 'V', 'T', 'X'), &size);
    s_pf = (const struct SrStripFace *)sr_packSection(pack, SRPK_ID('P', 'F', 'A', 'C'), &size);
    s_tref = (const struct SrTexRef *)sr_packSection(pack, SRPK_ID('T', 'R', 'E', 'F'), &size);
    s_decos = (const struct SrDeco *)sr_packSection(pack, SRPK_ID('D', 'E', 'C', 'O'), &size);
    s_dv = (const struct SrVertex *)sr_packSection(pack, SRPK_ID('D', 'V', 'T', 'X'), &size);
    s_df = (const struct SrDecoFace *)sr_packSection(pack, SRPK_ID('D', 'F', 'A', 'C'), &size);
    free(s_ccT), free(s_ccD); /* the faces' cull classes: worked out as the faces are first drawn */
    s_ccT = (uint8_t *)calloc(s_info ? s_info->npfac : 0, 1);
    s_ccD = (uint8_t *)calloc(s_info ? s_info->ndfac : 0, 1);
    s_dcl = (const struct SrDecoCluster *)sr_packSection(pack, SRPK_ID('D', 'C', 'L', 'U'), &size);
    s_grid = (const struct SrGridInfo *)sr_packSection(pack, SRPK_ID('G', 'R', 'I', 'D'), &size);
    s_gvis = sr_packSection(pack, SRPK_ID('G', 'V', 'I', 'S'), &size);
    s_tmap = sr_packSection(pack, SRPK_ID('T', 'M', 'A', 'P'), &size);
    s_glod = (const struct SrGridLod *)sr_packSection(pack, SRPK_ID('G', 'L', 'O', 'D'), &size);
    s_gtrf = (const struct SrTexRef *)sr_packSection(pack, SRPK_ID('G', 'T', 'R', 'F'), &size);
    {   /* which parts / decorations hold door faces */
        const struct SrDoorGroup *dg;
        const struct SrDoorFace *dfc;
        const unsigned ng = sr_courseDoorList(&dg, &dfc);
        const unsigned np = s_info ? s_info->nparts : 0, nd = s_decos ? s_info->ndecs : 0;
        for (unsigned i = 0; i < ng; i++)
            for (unsigned k = 0; k < dg[i].count; k++) {
                const struct SrDoorFace *f = &dfc[dg[i].first + k];
                if (!f->deco) {
                    for (unsigned q = 0; q < np; q++)
                        if (f->face >= s_parts[q].ffirst && f->face < s_parts[q].ffirst + s_parts[q].fcount && q < NOBAKE_MAX) s_noBake[q] = 1;
                } else {
                    for (unsigned q = 0; q < nd; q++) {
                        const struct SrDeco *d = &s_decos[q];
                        if (f->face < d->ffirst || f->face >= d->ffirst + d->ntris + d->nquads) continue;
                        if (np + q < NOBAKE_MAX) s_noBake[np + q] = 1;
                        if (d->ccount && s_dcl)
                            for (unsigned c = 0; c < d->ccount; c++)
                                if (np + nd + d->cfirst + c < NOBAKE_MAX) s_noBake[np + nd + d->cfirst + c] = 1;
                    }
                }
            }
    }
    {
        uint32_t gs = 0;
        const void *gt = sr_packSection(pack, SRPK_ID('G', 'T', 'R', 'F'), &gs);
        if (!gt || gs < 120 * sizeof(struct SrTexRef) || !s_gvis || !s_tmap) s_grid = 0;
    }
    for (unsigned r = 0; r < 32; r++) {
        s_gridBlocks[r] = 0;
        for (unsigned b = 0; b < 32 && s_grid; b++)
            for (unsigned t = 0; t < 16; t++) {
                const unsigned tile = s_tmap[(r * 4 + t / 4) * 256 + b * 4 + t % 4];
                if (tile < 120 && s_gvis[tile]) { s_gridBlocks[r] |= 1u << b; break; }
            }
    }
    swiWaitForVBlank(); /* nothing of the last frame still reads the texture banks */
    swiWaitForVBlank();
    ndsTexBind(pack);
}

/* projection: x, y factors of the PlayStation's field of view on 256 x 192, w = cz, depth from near to far */
static int32_t s_zBias; /* depth pulled toward the eye, ndc/4096 (racers: they win the depth test against the shadows) */
static void loadProjection(int32_t far, int ground)
{
    far >>= VIEW_SHIFT;
    const int32_t n = NEAR_PLANE >> VIEW_SHIFT;
    int32_t a = (int32_t)((((int64_t)(far + n)) << 12) / (far - n));
    int32_t b = -(int32_t)((((int64_t)2 * far * n) << 12) / (far - n));
    MATRIX_CONTROL = GL_PROJECTION;
    MATRIX_LOAD4x4 = g_ndsWide ? 5461 : 6554;  /* 1.6    = 204.8 / 128; wide: x 5/6 (4:3 into 16:10) */
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = 8738;  /* 2.1333 = 204.8 / 96  */
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = 0;
    /* the ground has depth 0.9995 whatever its distance (z' = 0.9995 + 0.0002 z): behind every other face (they stay
     * under 0.999 inside the far plane) and in front of the sky (0.99976); the PlayStation draws it into the farthest
     * bucket for the same reason */
    MATRIX_LOAD4x4 = ground ? 4094 : a - s_zBias;
    MATRIX_LOAD4x4 = 4096;  /* w = cz */
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = 0;
    MATRIX_LOAD4x4 = ground ? -3 : b;
    MATRIX_LOAD4x4 = 0;
}

/* A model-view matrix as a GX 4x3, columns first. `rm` = the rotation rows (cx, cy, cz in terms of the model's
 * vertex x, y, z; 4.12), `rv` = the view rows, which turn the model's offset from the camera into view space: the
 * vertex is at k + local, so view = rm * local + rv * (k - camera). For the track k is 0 and rm = rv. */
static void loadMat(const int32_t rm[9], const int32_t rv[9], int32_t dx, int32_t dy, int32_t dz)
{
    int64_t tx = ((int64_t)rv[0] * dx + (int64_t)rv[1] * dy + (int64_t)rv[2] * dz) >> VIEW_SHIFT;
    int64_t ty = ((int64_t)rv[3] * dx + (int64_t)rv[4] * dy + (int64_t)rv[5] * dz) >> VIEW_SHIFT;
    int64_t tz = ((int64_t)rv[6] * dx + (int64_t)rv[7] * dy + (int64_t)rv[8] * dz) >> VIEW_SHIFT;
    const int sh = 12 - VIEW_SHIFT;
    MATRIX_CONTROL = GL_MODELVIEW;
    MATRIX_LOAD4x3 = rm[0] << sh;   /* x column: what vertex x adds to (cx, cy, cz) */
    MATRIX_LOAD4x3 = rm[3] << sh;
    MATRIX_LOAD4x3 = rm[6] << sh;
    MATRIX_LOAD4x3 = rm[1] << sh;   /* y column */
    MATRIX_LOAD4x3 = rm[4] << sh;
    MATRIX_LOAD4x3 = rm[7] << sh;
    MATRIX_LOAD4x3 = rm[2] << sh;   /* z column */
    MATRIX_LOAD4x3 = rm[5] << sh;
    MATRIX_LOAD4x3 = rm[8] << sh;
    MATRIX_LOAD4x3 = (int32_t)tx;   /* translation, raw 20.12 */
    MATRIX_LOAD4x3 = (int32_t)ty;
    MATRIX_LOAD4x3 = (int32_t)tz;
}

/* The game's mode-2 local rotation of a rotating decoration (render_track_sdl.c), composed after the view rows v */
static void composeEuler(int32_t *out, const int32_t *v, int yaw, int pitch, int roll)
{
#define SN(a) ((int32_t)g_sinTable[(a) & 0xFFF] >> 2)
#define CS(a) ((int32_t)g_cosTable[(a) & 0xFFF] >> 2)
    const int32_t sinY = SN(yaw), cosY = CS(yaw), cosR = CS(roll), sinR = SN(roll);
    const int32_t sinP2 = SN(pitch), cosP2 = CS(pitch);
#undef SN
#undef CS
    const int32_t cYsR = (-(cosY * sinR)) >> 12;
    const int32_t sRsY = (sinR * sinY) >> 12;
    const int32_t L[9] = {
        (cosR * cosP2) >> 12, (cYsR * cosP2 + sinY * sinP2) >> 12, (cosY * sinP2 + sRsY * cosP2) >> 12,
        sinR, (cosY * cosR) >> 12, (-(sinY * cosR)) >> 12,
        (-(cosR * sinP2)) >> 12, (sinY * cosP2 - cYsR * sinP2) >> 12, (cosP2 * cosY - sinP2 * sRsY) >> 12,
    };
    for (unsigned r = 0; r < 3; r++)
        for (unsigned c = 0; c < 3; c++)
            out[3 * r + c] = (v[3 * r] * L[c] + v[3 * r + 1] * L[3 + c] + v[3 * r + 2] * L[6 + c]) >> 12;
}

/* a PlayStation GPU colour (15-bit, 16 of 31 = neutral) as a GX colour (31 = full): doubled and clamped per channel */
static inline uint32_t gxColour(uint32_t c)
{
    uint32_t r = (c & 31) * 2, g = ((c >> 5) & 31) * 2, b = ((c >> 10) & 31) * 2;
    if (r > 31) r = 31;
    if (g > 31) g = 31;
    if (b > 31) b = 31;
    return r | (g << 5) | (b << 10);
}

/* A page laid out at half size (tex word bit 30, a marker the engine never sees: bind masks it) is addressed by coordinates in the
 * 256-texel space of the pack, halved here as each vertex is written. (The texture matrix did this at first and every picture
 * came out wrong.) s_uvSh = 1 while such a page is bound. */
NDS_DTCM_BSS static int s_uvSh;
#define TEXWORD(t) ((t) & ~(3u << 30))
#define UVSH(t) (((t) >> 30) & 1)

static inline void vtx(const struct SrVertex *v, uint32_t colour, int u, int t)
{
    GFX_COLOR = colour;
    GFX_TEX_COORD = (uint32_t)((u >> s_uvSh) & 0xFFFF) | ((uint32_t)(t >> s_uvSh) << 16);
    GFX_VERTEX16 = ((uint32_t)(uint16_t)v->y << 16) | (uint16_t)v->x;
    GFX_VERTEX16 = (uint16_t)v->z;
}

/* one limb's matrix: the racer module's GTE rotation (rows x, -y, z, quarter units: GTE value = 4 x world) and
 * translation as a GX 4x3 matrix whose output is in world units, for int16 model vertices read as value / 4096 */
static void loadLimb(const struct SrRacerLimb *L)
{
    MATRIX_CONTROL = GL_MODELVIEW;
    MATRIX_LOAD4x3 = (int32_t)L->r[0] << (10 - VIEW_SHIFT);
    MATRIX_LOAD4x3 = -((int32_t)L->r[3] << (10 - VIEW_SHIFT));
    MATRIX_LOAD4x3 = (int32_t)L->r[6] << (10 - VIEW_SHIFT);
    MATRIX_LOAD4x3 = (int32_t)L->r[1] << (10 - VIEW_SHIFT);
    MATRIX_LOAD4x3 = -((int32_t)L->r[4] << (10 - VIEW_SHIFT));
    MATRIX_LOAD4x3 = (int32_t)L->r[7] << (10 - VIEW_SHIFT);
    MATRIX_LOAD4x3 = (int32_t)L->r[2] << (10 - VIEW_SHIFT);
    MATRIX_LOAD4x3 = -((int32_t)L->r[5] << (10 - VIEW_SHIFT));
    MATRIX_LOAD4x3 = (int32_t)L->r[8] << (10 - VIEW_SHIFT);
    MATRIX_LOAD4x3 = L->t[0] * (1024 >> VIEW_SHIFT);
    MATRIX_LOAD4x3 = -L->t[1] * (1024 >> VIEW_SHIFT);
    MATRIX_LOAD4x3 = L->t[2] * (1024 >> VIEW_SHIFT);
}

static inline void cvtx(const struct SrCharVertex *v, uint32_t colour, int u, int t)
{
    GFX_COLOR = colour;
    GFX_TEX_COORD = (uint32_t)((u >> s_uvSh) & 0xFFFF) | ((uint32_t)(t >> s_uvSh) << 16);
    GFX_VERTEX16 = ((uint32_t)(uint16_t)v->y << 16) | (uint16_t)v->x;
    GFX_VERTEX16 = (uint16_t)v->z;
}

static struct SrRacerDraw s_racers[SR_RACERS];

/* The racer faces' texture coordinates, in 1/16 texel, pulled 1/8 texel inside the face's cell on every side as the
 * ground's are (texCorners): the rasteriser's rounding at a cell's edge sampled the neighbouring cell of the shared page,
 * a thin seam of another texture on Sonic. The texels are inclusive (the far corner sits on the texel's far edge), so each
 * axis maps [min, max] to [min * 16 + 2, (max + 1) * 16 - 2] linearly; the reciprocal table avoids a division per vertex. */
NDS_DTCM_BSS static uint32_t s_recip[256];
static void recipInit(void)
{
    for (unsigned i = 1; i < 256; i++) s_recip[i] = 65536u / i;
    s_recip[0] = 0;
}
static inline int uvAxis(int c, int mn, int mx)
{
    if (mx == mn) return mn * 16 + 8;
    const int lo = mn * 16 + 2, span = (mx + 1) * 16 - 2 - lo;
    return lo + (int)((((uint32_t)(c - mn) * (uint32_t)span) * s_recip[mx - mn]) >> 16);
}

/* The PlayStation's vertex colour is neutral at 16 of 31 and goes up to twice the texel; the DS's modulation stops at
 * the texel (31), so the old doubling clamped every vertex above neutral to full and only the darker side of the
 * lighting survived (shadows that looked random). Each model's lighting table is scaled by its brightest value (never
 * below neutral) instead, so the whole range shows. */
static struct { const void *m; const uint16_t *light; unsigned max; } s_lightMax[SR_RACER_MODELS + 2];
static unsigned lightMax(const struct SrRacerModel *m)
{
    for (unsigned i = 0; i < SR_RACER_MODELS + 2; i++)
        if (s_lightMax[i].m == m && s_lightMax[i].light == m->light) return s_lightMax[i].max;
    unsigned mx = 16;
    const unsigned n = 32u * m->info->nverts;
    for (unsigned i = 0; i < n; i++) {
        const unsigned c = m->light[i];
        const unsigned r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        if (r > mx) mx = r;
        if (g > mx) mx = g;
        if (b > mx) mx = b;
    }
    static unsigned next;
    mx = 16 + (mx - 16) / 2; /* half way between the clamp and the full range: the racers stay as bright as before on average */
    s_lightMax[next].m = m, s_lightMax[next].light = m->light, s_lightMax[next].max = mx;
    next = (next + 1) % (SR_RACER_MODELS + 2);
    return mx;
}

/* inv = 31 * 65536 / max, taken once a racer: the library has no divide instruction, three divisions a vertex were most of a racer face's time */
static inline uint32_t gxLight(uint32_t c, unsigned inv)
{
    uint32_t r = ((c & 31) * inv) >> 16, g = (((c >> 5) & 31) * inv) >> 16, b = (((c >> 10) & 31) * inv) >> 16;
    if (r > 31) r = 31;
    if (g > 31) g = 31;
    if (b > 31) b = 31;
    return r | (g << 5) | (b << 10);
}

/* what a baked list names: texture slots (laid out by ndsTexBind) and, for the racers, the models read at the last load */
static inline uint32_t dlKey(void) { return g_ndsBindGen * 65599u + g_ndsRacerRev; }

extern int g_ndsCull;
static int s_racerElF, s_racerElV; /* this frame's racer faces the engine may cull, and their vertices */

/* cull racers' back faces */
static inline uint32_t racerFmt(unsigned flags, int mirror)
{
    uint32_t cull = POLY_CULL_NONE;
    if (g_ndsCull != 0 && !(flags & 4) && (flags & 3) != 3)
        cull = (g_ndsCull == 1) != (mirror != 0) ? POLY_CULL_BACK : POLY_CULL_FRONT;
    return POLY_ALPHA(31) | cull | POLY_ID(6);
}
static inline int racerTwoSided(unsigned flags) { return (flags & 4) || (flags & 3) == 3; }

#ifndef NDS_NO_DLIST
/* One limb of a racer's model baked once: its quads, then its triangles, each face's texture / palette commands, colours,
 * texture coordinates and vertices. The per-vertex light of the game's table row is written into the list's colour words
 * each frame (one load, three multiplies and a store a vertex, no divide; the list is then sent by DMA): the geometry is
 * baked, the shading is the PlayStation's own (user 2026-12-20: a flat colour a model / a limb left the racers without
 * shadows on their bodies). The limb's matrix is loaded by hand each frame. */
struct LimbList {
    uint32_t key;
    uint32_t *w;          /* [0] = word count; NULL: not baked */
    uint16_t nverts, nfaces, noTex, page1;
    uint16_t elF, elV;    /* potential faces and vertices to cull */
    uint32_t lastTex, lastPal;
    uint16_t ncol;        /* vertices in the list: the colour words that each frame rewrites */
    uint16_t *cpos;       /* [ncol] word of each colour parameter in the list (after the count word), [ncol..2 ncol) the model vertex whose light it takes */
    uint8_t failed;       /* too big for the buffer: drawn by hand */
};
struct ModelLists {
    const void *m, *verts, *faces;
    struct LimbList limb[SR_RACER_LIMBS];
};
#define N_ML (SR_RACER_MODELS + 4)
static struct ModelLists s_ml[N_ML];
#define RL_TMP_WORDS 12288
static uint32_t s_rlTmp[RL_TMP_WORDS + 1];
#define RL_TMP_VERTS 3072
static uint16_t s_rlVsrc[RL_TMP_VERTS], s_rlCpos[RL_TMP_VERTS];

static struct ModelLists *modelLists(const struct SrRacerModel *m)
{
    static unsigned next;
    for (unsigned i = 0; i < N_ML; i++)
        if (s_ml[i].m == m && s_ml[i].verts == m->verts && s_ml[i].faces == m->faces) return &s_ml[i];
    struct ModelLists *e = &s_ml[next];
    next = (next + 1) % N_ML;
    for (unsigned l = 0; l < SR_RACER_LIMBS; l++) free(e->limb[l].w), free(e->limb[l].cpos); /* cpos leaked before: a heap hole per race */
    memset(e, 0, sizeof *e);
    e->m = m, e->verts = m->verts, e->faces = m->faces;
    return e;
}

/* the racers' baked lists go before a racer block is read: they sat between races in the heap and left no room for the next block */
void ndsRacerListsFree(void)
{
    for (unsigned i = 0; i < N_ML; i++) {
        for (unsigned l = 0; l < SR_RACER_LIMBS; l++) free(s_ml[i].limb[l].w), free(s_ml[i].limb[l].cpos);
        memset(&s_ml[i], 0, sizeof s_ml[i]);
    }
}

static void bakeLimb(const struct SrRacerModel *m, unsigned l, struct ModelLists *ml, int mirror, uint32_t key)
{
    struct LimbList *ll = &ml->limb[l];
    free(ll->w), free(ll->cpos);
    ll->cpos = 0, ll->ncol = 0;
    ll->w = 0, ll->failed = 0, ll->nverts = ll->nfaces = ll->noTex = ll->page1 = 0, ll->lastTex = ll->lastPal = 0xFFFFFFFFu;
    ll->elF = ll->elV = 0;
    ll->key = key;
    const struct SrCharLimb *L = &m->limbs[l];
    unsigned nsrc = 0;
    DlBuild b;
    dlInit(&b, s_rlTmp + 1, RL_TMP_WORDS);
    uint32_t lt = 0xFFFFFFFFu, lp = 0xFFFFFFFFu;
    for (int group = 0; group < 4; group++) { /* culled quads, culled triangles, then the two-sided ones */
        const int two = group >> 1, quad = group & 1;
        int open = 0;
        const struct SrCharFace *f = &m->faces[L->ffirst];
        for (unsigned k = 0; k < L->fcount; k++, f++) {
            if (((f->flags & 1) != 0) != (quad != 0) || racerTwoSided(f->flags) != two) continue;
            const NdsTexSlot *ts = ndsRacerTex(f->page);
            if (!ts->tex) { ll->noTex++; continue; }
            if (!open) { /* the polygon format is latched at BEGIN */
                dlCmd(&b, DL_OP_POLYFMT, 1, racerFmt(f->flags, mirror), 0);
                dlCmd(&b, DL_OP_BEGIN, 1, quad ? 1 : 0, 0), open = 1;
            }
            if (ts->tex != lt) dlCmd(&b, DL_OP_TEXFMT, 1, TEXWORD(ts->tex), 0), lt = ts->tex;
            if (ts->pal != lp) dlCmd(&b, DL_OP_PALFMT, 1, ts->pal, 0), lp = ts->pal;
            const int sh = (int)UVSH(ts->tex);
            int umn = f->u0, umx = f->u0, tmn = f->t0, tmx = f->t0;
            const int nv = quad ? 4 : 3;
            const uint8_t fu[4] = {f->u0, f->u1, f->u2, f->u3}, ft[4] = {f->t0, f->t1, f->t2, f->t3};
            const uint16_t vi[4] = {f->v0, f->v1, f->v2, f->v3};
            for (int i = 1; i < nv; i++) {
                if (fu[i] < umn) umn = fu[i];
                if (fu[i] > umx) umx = fu[i];
                if (ft[i] < tmn) tmn = ft[i];
                if (ft[i] > tmx) tmx = ft[i];
            }
            for (int i = 0; i < nv; i++) {
                const struct SrCharVertex *v = &m->verts[vi[i]];
                dlVertex(&b, 0x7FFF, uvAxis(fu[i], umn, umx) >> sh, uvAxis(ft[i], tmn, tmx) >> sh,
                         ((uint32_t)(uint16_t)v->y << 16) | (uint16_t)v->x, (uint16_t)v->z);
                if (nsrc < RL_TMP_VERTS) s_rlVsrc[nsrc] = vi[i];
                nsrc++;
            }
            ll->nverts += (uint16_t)nv, ll->nfaces++;
            if (racerFmt(f->flags, mirror) != racerFmt(4, mirror)) ll->elF++, ll->elV += (uint16_t)nv;
            if (f->page & 1) ll->page1++;
        }
        if (open) dlCmd(&b, DL_OP_END, 0, 0, 0);
    }
    dlGroup(&b);
    ll->lastTex = lt, ll->lastPal = lp;
    if (b.over) { ll->failed = 1; return; }
    if (!ll->nfaces) return; /* nothing to draw: w stays NULL, not failed */
    if (nsrc > RL_TMP_VERTS) { ll->failed = 1; return; }
    {   /* where each colour parameter sits: walk the packed commands (parameters: colour, texture coordinate, format, palette, begin 1; vertex 2; end 0) */
        unsigned i = 0, k = 0;
        while (i < b.n && k <= nsrc) {
            const uint32_t g = s_rlTmp[1 + i++];
            for (unsigned c = 0; c < 4; c++) {
                const unsigned op = (g >> (8 * c)) & 0xFF;
                if (!op) continue;
                if (op == DL_OP_COLOR && k < nsrc) s_rlCpos[k++] = (uint16_t)i;
                i += op == DL_OP_END ? 0 : op == DL_OP_VTX16 ? 2 : 1;
            }
        }
        if (k != nsrc) { ll->failed = 1; return; }
    }
    uint32_t *w = (uint32_t *)malloc((b.n + 1) * 4);
    uint16_t *cp = (uint16_t *)malloc(nsrc * 4);
    if (!w || !cp) { free(w), free(cp), ll->failed = 1; return; }
    memcpy(cp, s_rlCpos, nsrc * 2), memcpy(cp + nsrc, s_rlVsrc, nsrc * 2);
    ll->ncol = (uint16_t)nsrc, ll->cpos = cp;
    w[0] = b.n;
    memcpy(w + 1, s_rlTmp + 1, b.n * 4);
    DC_FlushRange(w, (b.n + 1) * 4);
    ll->w = w;
}
#endif

/* the racers (Sonic and the others the game shows), before the track so that the vertex budget never costs them */
NDS_ITCM static void drawRacers(int n, int *verts)
{
    if (!s_recip[1]) recipInit();
    g_ndsGx.racers = n;
    int faces = 0;
    s_racerElF = s_racerElV = 0;
    uint32_t lastTex = 0xFFFFFFFFu, lastPal = 0xFFFFFFFFu;
    memset(g_ndsRacerDbg, 0, sizeof g_ndsRacerDbg);
    for (int r = 0; r < n; r++) {
        struct NdsRacerDbg *dbg = &g_ndsRacerDbg[r];
        const struct SrRacerDraw *rd = &s_racers[r];
        const struct SrRacerModel *m = rd->model;
        const unsigned lmx = ((31u << 16) + lightMax(m) - 1) / lightMax(m); /* one division a racer */
        dbg->chr = m->info->chr + 1, dbg->nlimbs = (uint8_t)rd->nlimbs, dbg->lodCut = rd->lodCut;
        for (unsigned l = 0; l < rd->nlimbs; l++) {
            const struct SrCharLimb *L = &m->limbs[l];
            if ((rd->lodCut && L->fcount < rd->lodCut) || !L->vcount) { dbg->limbsSkipped++; continue; }
            dbg->limbsDrawn++;
            loadLimb(&rd->limb[l]);
#ifndef NDS_NO_DLIST
            {   /* the baked list of this limb (flat colour); baked again when the textures were laid out again or the model changed */
                struct ModelLists *ml = modelLists(m);
                struct LimbList *ll = &ml->limb[l];
                const uint32_t key = (dlKey() * 3u + (uint32_t)g_ndsCull) * 2u + (rd->mirror != 0);
                if (l < SR_RACER_LIMBS && ll->key != key) bakeLimb(m, l, ml, rd->mirror, key);
                if (l < SR_RACER_LIMBS && !ll->failed) {
                    if (!ll->w) continue; /* no face of this limb has a texture */
                    if (*verts + ll->nverts > VERTEX_BUDGET) continue;
                    {   /* this frame's per-vertex light into the list's colour words */
                        uint32_t *w = ll->w + 1;
                        const uint16_t *cp = ll->cpos, *vs = ll->cpos + ll->ncol;
                        const uint16_t *lt = rd->light;
                        for (unsigned i = 0; i < ll->ncol; i++) w[cp[i]] = gxLight(lt[vs[i]], lmx);
                    }
                    glCallList(ll->w);
                    *verts += ll->nverts, faces += ll->nfaces;
                    s_racerElF += ll->elF, s_racerElV += ll->elV;
                    dbg->faces += ll->nfaces, dbg->noTex += ll->noTex, dbg->page1 += ll->page1;
                    lastTex = ll->lastTex != 0xFFFFFFFFu ? ll->lastTex : lastTex;
                    lastPal = ll->lastPal != 0xFFFFFFFFu ? ll->lastPal : lastPal;
                    if (ll->lastTex != 0xFFFFFFFFu) s_uvSh = UVSH(ll->lastTex);
                    continue;
                }
            }
#endif
            for (int quad = 0; quad < 2; quad++) {
                uint32_t fmt = 0; /* quads, then triangles */
                const struct SrCharFace *f = &m->faces[L->ffirst];
                for (unsigned k = 0; k < L->fcount; k++, f++) {
                    FIFO_SAMPLE();
                    if (((f->flags & 1) != 0) != (quad != 0)) continue;
                    if (*verts + 4 > VERTEX_BUDGET) break;
                    const NdsTexSlot *ts = ndsRacerTex(f->page);
                    if (!ts->tex) { dbg->noTex++; continue; }
                    if (ts->tex != lastTex) { GFX_TEX_FORMAT = TEXWORD(ts->tex); s_uvSh = UVSH(ts->tex); lastTex = ts->tex; }
                    if (ts->pal != lastPal) { GFX_PAL_FORMAT = ts->pal; lastPal = ts->pal; }
                    if (racerFmt(f->flags, rd->mirror) != fmt) {
                        fmt = racerFmt(f->flags, rd->mirror);
                        GFX_POLY_FORMAT = fmt;
                        GFX_BEGIN = quad ? 1 : 0;
                    }
                    if (fmt != racerFmt(4, rd->mirror)) s_racerElF++, s_racerElV += quad ? 4 : 3;
                    int umn = f->u0, umx = f->u0, tmn = f->t0, tmx = f->t0;
                    const int nv = quad ? 4 : 3;
                    const uint8_t fu[4] = {f->u0, f->u1, f->u2, f->u3}, ft[4] = {f->t0, f->t1, f->t2, f->t3};
                    for (int i = 1; i < nv; i++) {
                        if (fu[i] < umn) umn = fu[i];
                        if (fu[i] > umx) umx = fu[i];
                        if (ft[i] < tmn) tmn = ft[i];
                        if (ft[i] > tmx) tmx = ft[i];
                    }
                    cvtx(&m->verts[f->v0], gxLight(rd->light[f->v0], lmx), uvAxis(fu[0], umn, umx), uvAxis(ft[0], tmn, tmx));
                    cvtx(&m->verts[f->v1], gxLight(rd->light[f->v1], lmx), uvAxis(fu[1], umn, umx), uvAxis(ft[1], tmn, tmx));
                    cvtx(&m->verts[f->v2], gxLight(rd->light[f->v2], lmx), uvAxis(fu[2], umn, umx), uvAxis(ft[2], tmn, tmx));
                    if (quad) cvtx(&m->verts[f->v3], gxLight(rd->light[f->v3], lmx), uvAxis(fu[3], umn, umx), uvAxis(ft[3], tmn, tmx));
                    *verts += quad ? 4 : 3;
                    faces++;
                    dbg->faces++;
                    if (f->page & 1) dbg->page1++;
                }
                GFX_END = 0;
            }
        }
    }
    g_ndsGx.racerFaces = faces;
}

/* ---- distance fade (the PlayStation port's D8: vertex colours towards the horizon tone over 0.7 .. 0.9 of the far
 * distance, faces wholly past 0.9 dropped). The tone is the panorama's mean colour; like the PlayStation's, it tints
 * and darkens the far track through the texture modulation, it does not turn it into the sky colour. ---- */
static int32_t s_fog0, s_fog1, s_fogK; /* world units; K = 4096 * 256 / (fog1 - fog0) */
NDS_DTCM_BSS static int s_fogOn;
static int s_tone[3];                  /* the tone as 5-bit GPU colour channels */

static void fogSetup(int32_t far)
{
    const struct SrSkyStats *sk = sr_courseSky();
    s_fogOn = 0;
#ifndef NDS_FOG /* off for now (user, 2026-12-17): build with -DNDS_FOG to bring the distance fade back */
    (void)far;
    return;
#endif
    if (!sk || !sk->valid) return;
    uint32_t sum[3] = {0, 0, 0};
    for (unsigned i = 0; i < 256; i++) {
        const uint32_t c = sk->clut[i], h = sk->hist[i];
        sum[0] += (c & 31) * h;
        sum[1] += ((c >> 5) & 31) * h;
        sum[2] += ((c >> 10) & 31) * h;
    }
    for (int k = 0; k < 3; k++) s_tone[k] = (int)(sum[k] >> 14); /* 16384 samples */
    s_fog0 = far * 7 / 10;
    s_fog1 = far * 9 / 10;
    if (s_fog1 <= s_fog0) return;
    s_fogK = (int32_t)(((int64_t)4096 << 8) / (s_fog1 - s_fog0));
    s_fogOn = 1;
}

/* a 15-bit GPU colour faded towards the tone at depth z (world units) */
static inline uint32_t fade15(uint32_t c, int32_t z)
{
    if (z <= s_fog0) return c;
    int32_t t = ((z - s_fog0) * s_fogK) >> 8;
    if (t > 4096) t = 4096;
    uint32_t out = 0;
    for (int k = 0; k < 3; k++) {
        const int ch = (int)(c >> (5 * k)) & 31;
        int v = ch + (((s_tone[k] - ch) * t) >> 12);
        v = v < 0 ? 0 : v > 31 ? 31 : v;
        out |= (uint32_t)v << (5 * k);
    }
    return out;
}

/* depth of a model vertex: z = (a x + b y + c z) >> 12 + tz, from the rows that give cz */
typedef struct { int32_t a, b, c, tz; } ZRow;

static inline ZRow zRow(const int32_t rm[9], const int32_t rv[9], int32_t dx, int32_t dy, int32_t dz)
{
    ZRow r;
    r.a = rm[6]; r.b = rm[7]; r.c = rm[8];
    r.tz = (int32_t)(((int64_t)rv[6] * dx + (int64_t)rv[7] * dy + (int64_t)rv[8] * dz) >> 12);
    return r;
}

static inline int32_t zOf(const ZRow *r, int x, int y, int z)
{
    return ((r->a * x + r->b * y + r->c * z) >> 12) + r->tz;
}

NDS_DTCM_BSS static uint32_t s_lastTex, s_lastPal;

static inline void bindTex(const NdsTexSlot *t)
{
    if (t->tex != s_lastTex) { GFX_TEX_FORMAT = TEXWORD(t->tex); s_uvSh = UVSH(t->tex); s_lastTex = t->tex; }
    if (t->pal != s_lastPal) { GFX_PAL_FORMAT = t->pal; s_lastPal = t->pal; }
}

/* the pack's texels are inclusive: the far corners sit one texel further, on the texel's far edge. n = 3 for a
 * triangle (slot 3 repeats and is not part of it) */
static inline void texCorners(const struct SrTexRef *t, int n, int u[4], int w[4])
{
    u[0] = t->u0; u[1] = t->u1; u[2] = t->u2; u[3] = t->u3;
    w[0] = t->v0; w[1] = t->v1; w[2] = t->v2; w[3] = t->v3;
    int umin = u[0], wmin = w[0];
    for (int i = 1; i < n; i++) { if (u[i] < umin) umin = u[i]; if (w[i] < wmin) wmin = w[i]; }
    /* in 1/16 texel, pulled 1/8 texel inside the cell on every side: the rasteriser's rounding at a cell's edge
     * sampled the neighbouring cell of the page (a thin seam of another texture) */
    for (int i = 0; i < n; i++) {
        u[i] = u[i] > umin ? (u[i] + 1) * 16 - 2 : u[i] * 16 + 2;
        w[i] = w[i] > wmin ? (w[i] + 1) * 16 - 2 : w[i] * 16 + 2;
    }
}

/* the game's sphere test: behind the eye, past the far distance, off the screen; vz = depth of the centre */
static inline int sphereVisible(const int16_t m[9], int32_t cx, int32_t cy, int32_t cz,
                                int32_t ox, int32_t oy, int32_t oz, int32_t r, int32_t far, int32_t *vzOut)
{
    int32_t dx = ox - cx, dy = oy - cy, dz = oz - cz;
    int32_t vx = (m[0] * dx + m[1] * dy + m[2] * dz) >> 12;
    int32_t vy = (m[3] * dx + m[4] * dy + m[5] * dz) >> 12;
    int32_t vz = (m[6] * dx + m[7] * dy + m[8] * dz) >> 12;
    if (vz + r < 0 || vz - r > far) return 0;
    /* off the screen: |x| * 256 > 160 z + 302 r, and the same for y with 120 */
    int32_t ax = vx < 0 ? -vx : vx, ay = vy < 0 ? -vy : vy;
    if (ax * 256 - (g_ndsWide ? 192 : 160) * vz > r * 302) return 0;
    if (ay * 256 - 120 * vz > r * 302) return 0;
    *vzOut = vz;
    return 1;
}

/* Back-face culling (user + a reviewer, 2026-12-19): the game culls track and decoration faces itself (TrackBackfaceCross: a
 * negative cross product is a back face), except the faces flagged bit 1 (no cull) and, for a quad, bit 0 (retry: the
 * second triangle may still face the eye). Those draw both sides here, every other face goes out with the geometry
 * engine's cull. Which winding the engine takes for front is not known without a console, so the mode can be cycled in a
 * race with L + R held and SELECT: 0 off, 1 cull back, 2 cull front (g_ndsCull, shown on statistics page 1). */
//int g_ndsFarPct = FAR_MAX_PCT; /* runtime: L + R + Up / Down move it by 5 (platform_nds.c), 15 .. 100 */
int g_ndsWide; /* the 16:10 squash for a 3DS (L + R + Y): the 3D view is rendered 5/6 as wide per unit angle, the display stretches it back */
NDS_DTCM_DATA int g_ndsCull = 2; /* user, 2026-12-19: "front" is the one that looks right */
NDS_DTCM_BSS static uint32_t s_curFmt; /* the polygon format last written for the track / decorations (alpha, cull, id) */
NDS_DTCM_DATA static int s_trackAlpha = 31; /* Radiant Emerald's track is a little translucent (user, 2026-12-20: about 20 %); everything else opaque */
#define TRACK_FMT(alpha, cb) (POLY_ALPHA(alpha) | (cb) | POLY_ID(1))
/* The faces the engine culls take no room in its polygon / vertex memory, so the budget counts them by the share that the last
 * frame's real memory showed they keep (Q8: 256 = all of them, as before the culling). savP / savV: what this frame's culled-
 * eligible faces were counted too much, in Q8 (the loops compare faces - (savP >> 8)). */
unsigned g_ndsShare = 256; /* s_shareP for statistics page 1 */
NDS_DTCM_DATA static unsigned s_shareP = 256, s_shareV = 256, s_savP, s_savV;
NDS_DTCM_BSS static int s_elF, s_elV, s_extraF, s_extraV; /* this frame: eligible faces and their vertices; polygons drawn after the track (billboards) */
static int s_lastTotF, s_lastTotV, s_lastElF, s_lastElV; /* the last frame's counts */
#define FACES_NOW(faces) ((faces) - (int)(s_savP >> 8))
#define VERTS_NOW(verts) ((verts) - (int)(s_savV >> 8))
static inline void noteEligible(int nv)
{
    s_elF++, s_elV += nv;
    s_savP += 256 - s_shareP, s_savV += (256 - s_shareV) * (unsigned)nv;
}
static inline uint32_t cullBits(unsigned faceFlags)
{
    if ((faceFlags & 3) || g_ndsCull == 0) return POLY_CULL_NONE;
    return g_ndsCull == 1 ? POLY_CULL_BACK : POLY_CULL_FRONT;
}
/* A face flagged "retry" (bit 0) is one the game culls by its second triangle when the first is a back face or has no area. The
 * engine decides by the first three vertices, so such a face is culled by the engine too only when its first triangle has an area
 * (worked out once a face and kept: 1 = cull, 2 = two sided); before this, nearly every face of a course drew two sided (user,
 * 2026-12-20: the culling took out 16 of 1000). Bit 1 (no cull) always draws both sides. */
static inline uint32_t cullFor(unsigned flags, uint8_t *cache, const struct SrVertex *a, const struct SrVertex *b, const struct SrVertex *c)
{
    if (g_ndsCull == 0 || (flags & 2)) return POLY_CULL_NONE;
    if (flags & 1) {
        uint8_t k = cache ? *cache : 2;
        if (!k) {
            const int64_t bx = b->x - a->x, by = b->y - a->y, bz = b->z - a->z, cx = c->x - a->x, cy = c->y - a->y, cz = c->z - a->z;
            k = (by * cz - bz * cy) | (bz * cx - bx * cz) | (bx * cy - by * cx) ? 1 : 2;
            *cache = k;
        }
        if (k == 2) return POLY_CULL_NONE;
    }
    return g_ndsCull == 1 ? POLY_CULL_BACK : POLY_CULL_FRONT;
}

typedef struct {
    int32_t z;
    int32_t key; /* z, less a bonus for what the last frame drew: the order the budget is spent in */
    uint16_t idx;
} Cand;

/* Flicker (user, 2026-12-19): what sits at the edge of the polygon / vertex budget, or at a level-of-detail threshold, flipped
 * from one frame to the next as the camera moved by a few units. A part or decoration that the last frame drew now sorts a
 * share of the draw distance nearer than it is, so it keeps its place against the newcomers (the nearest still come first);
 * the run length of a far part's merged faces changes only after the depth has moved a margin past the threshold. */
#define KEEP_IDX     8192
#define KEEP_BONUS(far) ((far) / 6)
#define LOD_MARGIN(far) ((far) / 20)
static uint8_t s_drawnPrev[KEEP_IDX], s_drawnNow[KEEP_IDX], s_stepPrev[KEEP_IDX];

/* ---- the ground grid (RenderPlayfieldGridD3D): 128 x 128 tiles at y = 0 ------------------------------------- */


static inline void gxGround(int x, int z, uint32_t colour, int u, int v)
{
    GFX_COLOR = colour;
    GFX_TEX_COORD = (uint32_t)((u >> s_uvSh) & 0xFFFF) | ((uint32_t)(v >> s_uvSh) << 16);
    GFX_VERTEX16 = (uint16_t)x; /* y = 0 in the high half */
    GFX_VERTEX16 = (uint16_t)z;
}

#ifndef NDS_NO_DLIST
/* A ground block's full tiles baked (fog off only: the colours are then the grid's one colour): texture / palette commands
 * where the texture changes, then four colour / texture coordinate / vertex triples a tile; 128 blocks cached, direct mapped;
 * baked again when the textures were laid out again. */
#define DL_SLOTS 128
#define DL_WORDS 480 /* a block of sixteen different tiles takes about 400 */
struct GroundList {
    uint16_t id;
    uint32_t key;
    uint16_t nverts, nfaces;
    uint32_t lastTex, lastPal;
    uint32_t words;           /* 0 = nothing to draw */
    uint32_t *w;              /* [0] = the count the DMA wants; NULL until the first bake */
};
static struct GroundList s_gl[DL_SLOTS];

static void bakeGround(struct GroundList *gl, unsigned id, const struct SrGridInfo *g, const NdsTexSlot *gslot, uint32_t colour)
{
    if (!gl->w) gl->w = (uint32_t *)malloc((DL_WORDS + 1) * 4);
    gl->id = (uint16_t)id, gl->key = dlKey(), gl->words = 0, gl->nverts = gl->nfaces = 0;
    if (!gl->w) { gl->key = 0; return; } /* no memory: the direct path below */
    const int br = (int)(id >> 5), bc = (int)(id & 31);
    const int32_t x0 = g->x0 + bc * 4 * g->sx, z0 = g->z0 + br * 4 * g->sz;
    DlBuild b;
    dlInit(&b, gl->w + 1, DL_WORDS);
    uint32_t lt = 0xFFFFFFFFu, lp = 0xFFFFFFFFu;
    unsigned nq = 0;
    int sh = 0;
    const uint8_t *tm = s_tmap + (br * 4) * 256 + bc * 4;
    dlCmd(&b, DL_OP_BEGIN, 1, 1, 0);
    for (int j = 0; j < 4; j++, tm += 256)
        for (int i = 0; i < 4; i++) {
            const unsigned tile = tm[i];
            if (tile >= 120 || !s_gvis[tile] || !gslot[tile].tex) continue;
            const int ax = (int16_t)((x0 + i * g->sx) >> 4), bx = (int16_t)((x0 + (i + 1) * g->sx) >> 4);
            const int az = (int16_t)((z0 + j * g->sz) >> 4), bz = (int16_t)((z0 + (j + 1) * g->sz) >> 4);
            if (gslot[tile].tex != lt) dlCmd(&b, DL_OP_TEXFMT, 1, TEXWORD(gslot[tile].tex), 0), lt = gslot[tile].tex, sh = (int)UVSH(lt);
            if (gslot[tile].pal != lp) dlCmd(&b, DL_OP_PALFMT, 1, gslot[tile].pal, 0), lp = gslot[tile].pal;
            int u[4], w[4];
            texCorners(&s_gtrf[tile], 4, u, w);
            dlVertex(&b, colour, u[0] >> sh, w[0] >> sh, (uint16_t)ax, (uint16_t)az); /* y = 0 in the high half */
            dlVertex(&b, colour, u[1] >> sh, w[1] >> sh, (uint16_t)bx, (uint16_t)az);
            dlVertex(&b, colour, u[2] >> sh, w[2] >> sh, (uint16_t)bx, (uint16_t)bz);
            dlVertex(&b, colour, u[3] >> sh, w[3] >> sh, (uint16_t)ax, (uint16_t)bz);
            nq++;
        }
    dlCmd(&b, DL_OP_END, 0, 0, 0);
    dlGroup(&b);
    gl->nverts = (uint16_t)(nq * 4), gl->nfaces = (uint16_t)nq;
    gl->lastTex = lt, gl->lastPal = lp;
    if (b.over) { gl->key = 0; return; } /* did not fit: drawn by hand */
    gl->words = nq ? b.n : 0;
    gl->w[0] = b.n;
    if (gl->words) DC_FlushRange(gl->w, (b.n + 1) * 4);
}
#endif

NDS_ITCM static void drawGround(const int16_t m[9], int32_t cx, int32_t cy, int32_t cz, int32_t far, int *verts, int *faces)
{
    if (!s_grid) return;
    const struct SrGridInfo *g = s_grid;
    const int32_t asx = g->sx < 0 ? -g->sx : g->sx, asz = g->sz < 0 ? -g->sz : g->sz;
    const int32_t radius = ((asx + asz) * 4 * 3 / 4) >> 4; /* > half the diagonal of 4 x 4 tiles */
    const int32_t farG = (int32_t)(uint16_t)g_farClipDepth * 8 * GROUND_FAR_PCT / 100; /* the flat ground sees further (user, 2026-12-19: 60 %): a few quads, far blocks are one each */
    const int32_t span = farG + radius;
    const uint32_t colour = gxColour(g->rgb & 0x7FFF);
    int32_t c0 = (int32_t)(((int64_t)(cx - (g->sx > 0 ? span : -span)) * 16 - g->x0) / ((int64_t)g->sx * 4)) - 1;
    int32_t c1 = (int32_t)(((int64_t)(cx + (g->sx > 0 ? span : -span)) * 16 - g->x0) / ((int64_t)g->sx * 4)) + 1;
    int32_t r0 = (int32_t)(((int64_t)(cz - (g->sz > 0 ? span : -span)) * 16 - g->z0) / ((int64_t)g->sz * 4)) - 1;
    int32_t r1 = (int32_t)(((int64_t)(cz + (g->sz > 0 ? span : -span)) * 16 - g->z0) / ((int64_t)g->sz * 4)) + 1;
    if (c0 < 0) c0 = 0;
    if (r0 < 0) r0 = 0;
    if (c1 > 31) c1 = 31;
    if (r1 > 31) r1 = 31;
    if (c0 > c1 || r0 > r1) return;
    const int32_t lodW = s_glod ? (int32_t)(uint16_t)g_farClipDepth * 8 * LOD_ABS_PCT / 100 : 0x7fffffff; /* past it: the LOD page (D63) */
    const int fogOn = s_fogOn;
    const uint32_t base15 = g->rgb & 0x7FFF;
    const NdsTexSlot *gslot = ndsGroundSlots(), *lslot = ndsLodSlots();
    int32_t rv[9];
    for (unsigned i = 0; i < 9; i++) rv[i] = m[i];

    const ZRow zr = zRow(rv, rv, -cx, -cy, -cz);
    loadProjection(farG + farG / 2, 1);
    loadMat(rv, rv, -cx, -cy, -cz);
    GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(4);
    s_lastTex = s_lastPal = 0xFFFFFFFFu;
    /* the visible blocks, nearest first (16 distance bins), so that the share of the geometry budget the ground may
     * take (GROUND_POLY_CAP) is spent on the near ground and the track keeps the rest */
    static uint16_t blkId[1024], blkSorted[1024];
    static int32_t blkZ[1024];
    unsigned nblk = 0;
    unsigned bins[17] = {0};
    const int32_t binW = farG / 16 + 1;
    for (int32_t br = r0; br <= r1; br++)
        for (int32_t bc = c0; bc <= c1; bc++) {
            if (!(s_gridBlocks[br] >> bc & 1)) continue;
            const int32_t x0 = g->x0 + bc * 4 * g->sx, z0 = g->z0 + br * 4 * g->sz;
            int32_t vz;
            if (!sphereVisible(m, cx, cy, cz, (x0 + 2 * g->sx) >> 4, 0, (z0 + 2 * g->sz) >> 4, radius, farG, &vz)) continue;
            blkId[nblk] = (uint16_t)(br << 5 | bc), blkZ[nblk] = vz;
            int bin = vz < 0 ? 0 : vz / binW;
            if (bin > 15) bin = 15;
            bins[bin + 1]++;
            nblk++;
        }
    for (int i = 0; i < 16; i++) bins[i + 1] += bins[i];
    for (unsigned i = 0; i < nblk; i++) {
        int bin = blkZ[i] < 0 ? 0 : blkZ[i] / binW;
        if (bin > 15) bin = 15;
        blkSorted[bins[bin]++] = (uint16_t)i;
    }
    const int polyStart = *faces;
    GFX_BEGIN = 1;
    for (unsigned bi = 0; bi < nblk; bi++) {
        FIFO_SAMPLE();
        const unsigned id = blkId[blkSorted[bi]];
        const int32_t br = id >> 5, bc = id & 31, vz = blkZ[blkSorted[bi]];
        {
            const int32_t x0 = g->x0 + bc * 4 * g->sx, z0 = g->z0 + br * 4 * g->sz;
            if (*verts + 4 > VERTEX_BUDGET) { g_ndsGx.skipped++; skipV++; continue; }
            if (*faces >= POLY_BUDGET || *faces - polyStart >= GROUND_POLY_CAP) { g_ndsGx.skipped++; skipP++; continue; }
            const int cheap = *verts + 16 * 4 > GROUND_CAP;
            const int xa = (int16_t)(x0 >> 4), xb = (int16_t)((x0 + 4 * g->sx) >> 4);
            const int za = (int16_t)(z0 >> 4), zb = (int16_t)((z0 + 4 * g->sz) >> 4);
            if (cheap || vz - radius >= lodW) {
                /* far: the whole block as one quad of the LOD page (2 x 2 texels a tile, inclusive) */
                const NdsTexSlot *ts = &lslot[((br >> 3) << 2) + (bc >> 3)];
                if (ts->tex) {
                    bindTex(ts);
                    const int u0 = 8 * bc * 16 + 2, u1 = (8 * bc + 8) * 16 - 2, v0 = 8 * br * 16 + 2, v1 = (8 * br + 8) * 16 - 2;
                    const uint32_t lc = fogOn ? gxColour(fade15(base15, vz)) : colour;
                    gxGround(xa, za, lc, u0, v0);
                    gxGround(xb, za, lc, u1, v0);
                    gxGround(xb, zb, lc, u1, v1);
                    gxGround(xa, zb, lc, u0, v1);
                    *verts += 4;
                    (*faces)++;
                    continue;
                }
            }
            if (*verts + 16 * 4 > VERTEX_BUDGET) continue;
#ifndef NDS_NO_DLIST
            if (!fogOn) {
                struct GroundList *gl = &s_gl[((br & 7) << 4) | (bc & 15)];
                if (gl->key != dlKey() || gl->id != id) bakeGround(gl, id, g, gslot, colour);
                if (gl->key == dlKey() && gl->id == id) {
                    if (gl->words) {
                        glCallList(gl->w);
                        GFX_BEGIN = 1; /* the list ended its own run; the blocks drawn by hand go on in this one */
                        *verts += gl->nverts;
                        *faces += gl->nfaces;
                        if (gl->lastTex != 0xFFFFFFFFu) s_lastTex = gl->lastTex, s_uvSh = UVSH(gl->lastTex);
                        if (gl->lastPal != 0xFFFFFFFFu) s_lastPal = gl->lastPal;
                    }
                    continue;
                }
            }
#endif
            const uint8_t *tm = s_tmap + (br * 4) * 256 + bc * 4;
            for (int j = 0; j < 4; j++, tm += 256)
                for (int i = 0; i < 4; i++) {
                    const unsigned tile = tm[i];
                    if (tile >= 120 || !s_gvis[tile] || !gslot[tile].tex) continue;
                    const int ax = (int16_t)((x0 + i * g->sx) >> 4), bx = (int16_t)((x0 + (i + 1) * g->sx) >> 4);
                    const int az = (int16_t)((z0 + j * g->sz) >> 4), bz = (int16_t)((z0 + (j + 1) * g->sz) >> 4);
                    uint32_t tc = colour;
                    if (fogOn && vz + radius > s_fog0) {
                        const int32_t za0 = zOf(&zr, ax, 0, az), za1 = zOf(&zr, bx, 0, bz);
                        if ((za0 < za1 ? za0 : za1) > s_fog1) continue;
                        tc = gxColour(fade15(base15, (za0 + za1) >> 1));
                    }
                    bindTex(&gslot[tile]);
                    int u[4], w[4];
                    texCorners(&s_gtrf[tile], 4, u, w);
                    gxGround(ax, az, tc, u[0], w[0]);
                    gxGround(bx, az, tc, u[1], w[1]);
                    gxGround(bx, bz, tc, u[2], w[2]);
                    gxGround(ax, bz, tc, u[3], w[3]);
                    *verts += 4;
                    (*faces)++;
                }
        }
    }
    GFX_END = 0;
}


/* ---- the race objects (rings, ring chasers, collect effects, shadows): game/objects.c gives screen-space quads of
 * the shared pages; each goes out under an identity projection at the depth the world's projection would give its
 * camera depth, so the track still hides what is behind it. The course page, HUD page, balloons and the speed-pad
 * ribbon are not drawn yet. ---- */
static inline int skyX(int x);
static inline int skyY(int y);
static int32_t s_projA, s_projB; /* the world projection's depth terms, raw 4.12 (loadProjection) */

static inline int objDepth(int32_t d)
{
    int32_t cz = (d - 8) >> VIEW_SHIFT; /* a little in front of the surface it sits on */
    if (cz < 1) cz = 1;
    int32_t z = s_projA + s_projB / cz; /* z_ndc * 4096 = a + b / cz */
    return z > 0x0FFE ? 0x0FFE : z < -3800 ? -3800 : z; /* the HUD is nearer still */
}

NDS_ITCM static void drawObjects(int32_t far)
{
    static struct SrQuad bills[384];
    struct SrObjStats st;
    const int nb = sr_objectsFrame(bills, 384, far, &st) /* only what is fairly near the player */;
    if (nb <= 0) return;
    s_extraF += nb, s_extraV += 4 * nb;
    {
        const int32_t f = (far + far / 2) >> VIEW_SHIFT, n = NEAR_PLANE >> VIEW_SHIFT;
        s_projA = (int32_t)((((int64_t)(f + n)) << 12) / (f - n));
        s_projB = -(int32_t)((((int64_t)2 * f * n) << 12) / (f - n));
    }
    MATRIX_CONTROL = GL_PROJECTION;
    MATRIX_IDENTITY = 0;
    MATRIX_CONTROL = GL_MODELVIEW;
    MATRIX_IDENTITY = 0;
    s_lastTex = s_lastPal = 0xFFFFFFFFu;
    /* opaque billboards first, then the translucent ones (shadows, shield, glow) far to near, blended in submission order
     * (glFlush(GL_TRANS_MANUALSORT) at the end of the frame: the engine would sort them by screen Y) */
    static uint16_t order[384];
    int no = 0;
    for (int i = 0; i < nb; i++)
        if (bills[i].blend == SR_BLEND_NONE) order[no++] = (uint16_t)i;
    const int nopaque = no;
    for (int i = 0; i < nb; i++) {
        if (bills[i].blend == SR_BLEND_NONE) continue;
        int k = no++; /* insertion by depth, farthest first */
        while (k > nopaque && bills[order[k - 1]].depth < bills[i].depth) order[k] = order[k - 1], k--;
        order[k] = (uint16_t)i;
    }
    for (int j = 0; j < nb; j++) {
        const int i = order[j];
        const struct SrQuad *o = &bills[i];
        if (o->page != SR_PAGE_MISC00 && o->page != SR_PAGE_MISC01) continue;
        if (o->blend == SR_BLEND_GRAD || o->blend == SR_BLEND_GOURAUD || o->blend == SR_BLEND_LIT) continue;
        const NdsTexSlot *ts = ndsMiscTex(o->page == SR_PAGE_MISC01, (o->v0 >> 6) * 4 + (o->u0 >> 6));
        if (!ts->tex) continue;
        /* half and additive blends: the DS's blending, 50 % (a polygon with alpha in 1..30 is translucent) */
        const unsigned alpha = o->blend == SR_BLEND_NONE ? 31 : o->blend == SR_BLEND_ADD ? 20 : 16;
        /* The ground discs (the racers', the footprints', the pickups' shadows: MISC00 cells (0..31, 48..79) and Amy's / Egg Robo's (224, 176)) take
         * the racers' polygon ID: a translucent polygon does not blend over pixels of its own ID, so a disc can no longer be drawn over
         * the racer it lies under (the depth of a flat quad could not tell, user 2026-12-20). The others have IDs of their own. */
        const int disc = o->blend == SR_BLEND_HALF && o->page == SR_PAGE_MISC00 && ((o->u0 < 32 && o->v0 >= 48 && o->v0 < 80) || (o->u0 >= 224 && o->v0 >= 176) || o->v0 == 16); /* v 16: the airborne / emerald shadow's animated cells */
        GFX_POLY_FORMAT = POLY_ALPHA(alpha) | POLY_CULL_NONE | POLY_ID(disc ? 6 : 16 + (j & 7));
        bindTex(ts);
        const uint32_t col = o->blend == SR_BLEND_HALF2X ? 0x7FFF : 0x4210; /* texel x 1 (GPU 0x80 = neutral) */
        const int z = objDepth(o->depth);
        const int uL = o->u0 * 16 + 2, uR = (o->u1 + 1) * 16 - 2, vT = o->v0 * 16 + 2, vB = (o->v1 + 1) * 16 - 2;
        GFX_BEGIN = 1;
        GFX_COLOR = gxColour(col);
        for (int k = 0; k < 4; k++) {
            /* corners in the GPU's order TL TR BL BR -> the quad's order TL TR BR BL */
            static const unsigned order[4] = {0, 1, 3, 2};
            const unsigned c = order[k];
            GFX_TEX_COORD = (uint32_t)((c & 1 ? uR : uL) & 0xFFFF) | ((uint32_t)(c & 2 ? vB : vT) << 16);
            GFX_VERTEX16 = ((uint32_t)(uint16_t)skyY(o->y[c]) << 16) | (uint16_t)skyX(o->x[c]);
            GFX_VERTEX16 = (uint16_t)z;
        }
        GFX_END = 0;
    }
}

/* ---- the race HUD (game/hud.c: the game's own 2D layout, quads of the console's pages, far to near) and the fade
 * iris, over everything: each quad one step nearer than the one before it. ---- */
static void drawHud(void)
{
    const int n = sr_hudFrame();
    ndsSubHud(g_srHudQuads, g_srHudCount > 0 ? g_srHudCount : 0); /* the minimap and the position ladder: the bottom screen */
    if (n <= 0) return;
    MATRIX_CONTROL = GL_PROJECTION;
    MATRIX_IDENTITY = 0;
    MATRIX_CONTROL = GL_MODELVIEW;
    MATRIX_IDENTITY = 0;
    s_lastTex = s_lastPal = 0xFFFFFFFFu;
    /* the top screen's HUD is sprites on the 2D layer (hud2d_nds.c) except what it cannot take; during a fade the iris must cover
     * the HUD and a sprite is always over the 3D layer, so the whole HUD stays in 3D then */
    const int use2d = g_srIrisCount <= 0;
    if (use2d) ndsHud2dBegin();
    /* the bottom screen draws the HUD (sub_nds.c) and its textures are not in texture memory; this path is for a bottom screen
     * that shows the statistics, which has no HUD pages either: nothing is drawn then */
    for (int i = 0; i < g_srHudCount; i++) {
        const struct SrHudQuad *o = &g_srHudQuads[i];
        if (o->x1 <= o->x0 || o->y1 <= o->y0 || o->group) continue;
        if (use2d && ndsHud2dQuad(o)) continue;
        const NdsTexSlot *ts = ndsHudTex(o->tpage, o->clut);
        if (!ts || !ts->tex) { g_srHudMiss++; continue; }
        GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(8);
        bindTex(ts);
        const uint32_t c = o->colour;
        const uint32_t c15 = ((c & 0xFF) >> 3) | (((c >> 8) & 0xFF) >> 3) << 5 | (((c >> 16) & 0xFF) >> 3) << 10;
        const int uL = o->u * 16 + 1, uR = (o->u + o->w) * 16 - 1, vT = o->v * 16 + 1, vB = (o->v + o->h) * 16 - 1;
        const int z = -3900 - i;
        GFX_BEGIN = 1;
        GFX_COLOR = gxColour(c15);
        /* a small element (the ring counter, the ring, the timer, the pause menu's lines) at integer scale: one PlayStation
         * pixel = one DS pixel, kept against the nearest edge of the screen (or centred); the big ones (a screen-wide
         * dimming, a bar) keep the 0.8 scale */
        const int hw = o->x1 - o->x0, hh = o->y1 - o->y0;
        const int whole = hw <= 200 && hh <= 150;
        const int cxm = (o->x0 + o->x1) >> 1, cym = (o->y0 + o->y1) >> 1;
        const int ax = cxm < 107 ? 0 : cxm > 213 ? -64 : -32, ay = cym < 80 ? 0 : cym > 160 ? -48 : -24;
        for (int k = 0; k < 4; k++) {
            const int x = k == 0 || k == 3 ? o->x0 : o->x1, y = k < 2 ? o->y0 : o->y1;
            GFX_TEX_COORD = (uint32_t)((k == 0 || k == 3 ? uL : uR) & 0xFFFF) | ((uint32_t)(k < 2 ? vT : vB) << 16);
            const int gx = whole ? (x + ax) * 32 - 4096 + HUD_DX : skyX(x);
            const int gy = whole ? 4096 - ((y + ay) * 128) / 3 - HUD_DY : skyY(y);
            GFX_VERTEX16 = ((uint32_t)(uint16_t)gy << 16) | (uint16_t)gx;
            GFX_VERTEX16 = (uint16_t)z;
        }
        GFX_END = 0;
    }
    if (use2d) ndsHud2dEnd();
    if (g_srIrisCount > 0) {
        GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(9);
        GFX_TEX_FORMAT = 0; /* flat black */
        s_lastTex = 0;
        GFX_BEGIN = 1;
        GFX_COLOR = 0;
        for (int i = 0; i < g_srIrisCount; i++) {
            const struct SrIrisQuad *q = &g_srIris[i];
            static const unsigned order[4] = {0, 1, 3, 2};
            for (int k = 0; k < 4; k++) {
                GFX_VERTEX16 = ((uint32_t)(uint16_t)skyY(q->y[order[k]]) << 16) | (uint16_t)skyX(q->x[order[k]]);
                GFX_VERTEX16 = (uint16_t)(-4050 - i);
            }
        }
        GFX_END = 0;
    }
}

/* ---- the sky: the game's 2D backdrop (World::drawBackdrop in render/world.cpp) -------------------------------- */

#define SKY_PAN_W 1664 /* g_parallaxWidth: 6.5 strips of 256 */
#define SKY_BAND  256
#define SKY_H     128
static const uint8_t kPanMult[6] = {0, 0x60, 0x46, 0x6F, 0x66, 0x4D};

/* heading of the view in 4096ths of a turn from (cos h, sin h) in 4.12: the angle whose table sine matches */
static int32_t heading(int32_t c, int32_t s)
{
    const int32_t ac = c < 0 ? -c : c, as = s < 0 ? -s : s;
    int32_t a;
    {
        const int32_t v = as <= ac ? as : ac;
        int lo = 0, hi = 1024;
        while (lo < hi) {
            const int mid = (lo + hi + 1) >> 1;
            if (((int32_t)g_sinTable[mid] >> 2) <= v) lo = mid;
            else hi = mid - 1;
        }
        a = as <= ac ? lo : 1024 - lo;
    }
    if (c >= 0) return s >= 0 ? a : (4096 - a) & 4095;
    return s >= 0 ? 2048 - a : 2048 + a;
}

/* a point of the PlayStation's 320 x 240 screen as GX clip coordinates (1.3.12) under an identity projection */
static int s_skyWide; /* drawing the sky in the squash (the world is 5/6 as wide per angle: the panorama shows 6/5 as much) */
static inline int skyX(int x) { return s_skyWide ? (x - 160) * 64 / 3 : x * 128 / 5 - 4096; }
static inline int skyY(int y) { return 4096 - y * 512 / 15; }

extern int g_ndsSkyShift; /* tex_nds.c */
static inline void skyVtx(int x, int y, int u, int v)
{
    const int sh = 4 - g_ndsSkyShift; /* the sky page is half size: its texels are half as many */
    GFX_TEX_COORD = (uint32_t)((u << sh) & 0xFFFF) | ((uint32_t)(v << sh) << 16);
    GFX_VERTEX16 = ((uint32_t)(uint16_t)skyY(y) << 16) | (uint16_t)skyX(x);
    GFX_VERTEX16 = 0x0FFF; /* the far end of the depth range: everything else is in front */
}

/* ---- the water (FUN_0045ca28 in render/world.cpp): rows of the panorama mirrored under the horizon, in 32-pixel
 * substrips whose corners the game's ripple moves, tinted by the blue gradient, over a flat fill. Simplified for the
 * DS (plan D17): the gradient's part above 1/2 (an additive pass on the PlayStation) is left out, so the water is a
 * little darker than the game's; 6 rows of the 8. ---- */
#define WATER_ROW_H 16
#define WATER_SUB   32
#define WATER_ROWS  6
extern int g_isPaused, g_weatherType;
static uint16_t s_waterScroll[5];
static const uint32_t kWaterArgb[9] = {0x3F5F7F, 0x4F6F8F, 0x5F7F9F, 0x6F8FAF, 0x7F9FBF,
                                       0x8FAFCF, 0x9FBFDF, 0xAFCFEF, 0xBFDFFF};

/* the gradient's modulating part (each channel up to 1/2) as a GX colour */
static inline uint32_t waterCol(uint32_t argb)
{
    uint32_t r = argb & 0xFF, g = (argb >> 8) & 0xFF, b = (argb >> 16) & 0xFF;
    r = (r < 128 ? r : 128) >> 3; g = (g < 128 ? g : 128) >> 3; b = (b < 128 ? b : 128) >> 3;
    return gxColour(r | (g << 5) | (b << 10));
}
#define WATER_CH(k, shift) (((kWaterArgb[k] >> (shift)) & 0xFF))

static inline void skyFlat(int x, int y, uint32_t colour)
{
    GFX_COLOR = colour;
    GFX_VERTEX16 = ((uint32_t)(uint16_t)skyY(y) << 16) | (uint16_t)skyX(x);
    GFX_VERTEX16 = 0x0FFF;
}

/* The background, all at the far end of the depth range and drawn in the order that the first one drawn stays
 * (equal depth does not overwrite): the water rows, the panorama strips above the horizon, the water's flat fill.
 * The sky colour is the clear colour. Run before the 3D projection is loaded. */
static void drawSkyImpl(const int16_t m[9])
{
    const struct SrSkyStats *sk = sr_courseSky();
    if (!sk || !sk->valid) return;
    {
        const uint16_t c = sk->clut[sk->texel0];
        glClearColor((uint8_t)(c & 31), (uint8_t)((c >> 5) & 31), (uint8_t)((c >> 10) & 31), 31);
    }
    const NdsTexSlot *ts = ndsSkyTex();
    if (!ts->tex || m[4] <= 0) return;
    int32_t horizon = 120 + (256 * m[7]) / m[4];
    if (s_info->course == 5) horizon += 64;
    const int top = horizon - SKY_H;
    const int water = s_info->course != 5 && horizon <= 239 && horizon >= -2000;
    const int strips = !(horizon < -400 || top > 640 || horizon > 900 || top < -900); /* inside the GX vertex range */
    if (!water && !strips) return;
    const int32_t h = heading(m[0], m[2]);
    int32_t scroll = (SKY_PAN_W - 1) - ((h * SKY_PAN_W) >> 12) + (SKY_PAN_W * kPanMult[s_info->course % 6]) / 256;
    while (scroll >= SKY_PAN_W) scroll -= SKY_PAN_W;
    while (scroll < 0) scroll += SKY_PAN_W;
    int startX = -(scroll & 255), band0 = scroll >> 8;
    const int skyR = s_skyWide ? 360 : 320, skyL = s_skyWide ? -40 : 0; /* the squash shows 6/5 of the panorama: 40 pixels more a side */
    if (s_skyWide) { /* start one band earlier */
        band0 = band0 == 0 ? 6 : band0 - 1;
        startX -= band0 == 6 ? SKY_BAND / 2 : SKY_BAND;
    }

    MATRIX_CONTROL = GL_PROJECTION;
    MATRIX_IDENTITY = 0;
    MATRIX_CONTROL = GL_MODELVIEW;
    MATRIX_IDENTITY = 0;
    GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(3);
    s_lastTex = s_lastPal = 0xFFFFFFFFu;
    bindTex(ts);

    /* ripple: five scroll counters, eight octaves of four samples (the game's, steps skipped while paused or in snow) */
    int16_t nx[37], ny[37];
    if (water) {
        if (g_isPaused == 0 && g_weatherType != 2) {
            s_waterScroll[0] = (s_waterScroll[0] + 0x13) & 0xfff;
            s_waterScroll[1] = (s_waterScroll[1] - 0x22) & 0xfff;
            s_waterScroll[2] = (s_waterScroll[2] + 0x19) & 0xfff;
            s_waterScroll[3] = (s_waterScroll[3] - 0x2A) & 0xfff;
            s_waterScroll[4] = (s_waterScroll[4] + 0x1B) & 0xfff;
        }
        int32_t sA = s_waterScroll[0], sB = s_waterScroll[1], sC = s_waterScroll[2], sD = s_waterScroll[3], sE = s_waterScroll[4];
        for (int k = 0; k < 5; k++) nx[k] = ny[k] = 0;
        for (int f = 0; f < 8; f++) {
            const int32_t amp = 128 * (2 + f) / 10;
            for (int sp = 0; sp < 4; sp++) {
                sA = (sA + 0x190) & 0xfff;
                sB = (sB - 0x385) & 0xfff;
                sC = (sC + 0x58D) & 0xfff;
                const int32_t v1 = g_sinTable[((sA << 2) + (sB << 1) + sC * 3) & 0xfff] / 2048;
                sD = (sD - 0x4B) & 0xfff;
                sE = (sE + 0x1EA) & 0xfff;
                const int32_t v2 = g_sinTable[((sE << 2) + sD) & 0xfff] / 2048;
                const int idx = (f + 1) * 4 + sp + 1;
                ny[idx] = (int16_t)((v1 * amp) >> 8); /* x displacement (the game's noiseY) */
                nx[idx] = (int16_t)((v2 * amp) >> 8); /* y displacement (noiseX) */
            }
        }

        GFX_BEGIN = 1;
        for (int j = 0; j < WATER_ROWS; j++) {
            /* row j of WATER_ROWS covers the game's rows 8 j / n .. 8 (j + 1) / n */
            const int row = 8 * j / WATER_ROWS, rowE = 8 * (j + 1) / WATER_ROWS;
            const int yT = horizon + row * WATER_ROW_H, yB = horizon + rowE * WATER_ROW_H;
            if (yB + 4 < 0 || yT - 4 >= 240) continue;
            const uint32_t cT = waterCol(kWaterArgb[row]), cB = waterCol(kWaterArgb[rowE]);
            const int rB = rowE < 8 ? rowE : 7;
            int bx = startX, bandIdx = band0;
            while (bx - WATER_SUB / 2 <= skyR) {
                const int p = bandIdx >> 1;
                const int u0 = ((bandIdx & 1) && bandIdx != 6) ? 128 : 0;
                /* mirrored rows: the horizon row samples the panel's bottom (v 63), row 7 its top (v 1) */
                const int vT = p * 64 + 64 - 8 * row - (row == 0), vB = p * 64 + 64 - 8 * rowE + (rowE == 8);
                const int subs = bandIdx == 6 ? 4 : 8;
                for (int sub = 0; sub < subs; sub++) {
                    const int iL = 1 + row * 4 + (sub & 3), iR = 1 + row * 4 + ((sub + 1) & 3);
                    const int jL = 1 + rB * 4 + (sub & 3), jR = 1 + rB * 4 + ((sub + 1) & 3);
                    const int xL = bx + sub * WATER_SUB, xR = xL + WATER_SUB;
                    const int xTL = xL + ny[iL], xTR = xR + ny[iR], xBL = xL + ny[jL], xBR = xR + ny[jR];
                    if (xTL > skyR && xBR > skyR) continue;
                    if (xTR < skyL && xBL < skyL) continue;
                    const int uL = u0 + sub * 16, uR = uL + 15 + 1;
                    GFX_COLOR = cT;
                    skyVtx(xTL, yT + nx[iL], uL, vT + 1);
                    skyVtx(xTR, yT + nx[iR], uR, vT + 1);
                    GFX_COLOR = cB;
                    skyVtx(xBR, yB + nx[jR], uR, vB);
                    skyVtx(xBL, yB + nx[jL], uL, vB);
                }
                bx += bandIdx == 6 ? SKY_BAND / 2 : SKY_BAND;
                bandIdx = bandIdx == 6 ? 0 : bandIdx + 1;
            }
        }
        GFX_END = 0;
    }

    if (strips) {
        GFX_BEGIN = 1;
        GFX_COLOR = 0x7FFF; /* white: the texel as it is */
        int bx = startX, bandIdx = band0;
        while (bx <= skyR) {
            const int wdt = bandIdx == 6 ? SKY_BAND / 2 : SKY_BAND;
            if (bx + wdt > 0) {
                const int p = bandIdx >> 1;
                const int u0 = ((bandIdx & 1) && bandIdx != 6) ? 128 : 0, u1 = u0 + (bandIdx == 6 ? 63 : 127) + 1;
                const int v0 = p * 64 + 1, v1 = p * 64 + 63 + 1;
                skyVtx(bx, top, u0, v0);
                skyVtx(bx + wdt, top, u1, v0);
                skyVtx(bx + wdt, horizon, u1, v1);
                skyVtx(bx, horizon, u0, v1);
            }
            bx += wdt;
            bandIdx = bandIdx == 6 ? 0 : bandIdx + 1;
        }
        GFX_END = 0;
    }

    if (water) {
        /* the fill under the rows: texel (0, 0) with the gradient's last entry, as a plain colour (no texture) */
        const uint16_t c = sk->clut[sk->texel0];
        const int tr = (c & 31) << 3, tg = ((c >> 5) & 31) << 3, tb = ((c >> 10) & 31) << 3;
        int fr = tr + 0xBF - 128, fg = tg + 0xDF - 128, fb = tb + 0xFF - 128;
        fr = fr < 0 ? 0 : fr > 255 ? 255 : fr; fg = fg < 0 ? 0 : fg > 255 ? 255 : fg; fb = fb < 0 ? 0 : fb > 255 ? 255 : fb;
        const uint32_t fill = (uint32_t)(fr >> 3) | ((uint32_t)(fg >> 3) << 5) | ((uint32_t)(fb >> 3) << 10);
        int fillTop = horizon + 8 * WATER_ROW_H;
        int mn = nx[29];
        for (int k = 30; k <= 32; k++) mn = nx[k] < mn ? nx[k] : mn;
        fillTop += mn;
        if (fillTop < 240) {
            if (fillTop < 0) fillTop = 0;
            GFX_TEX_FORMAT = 0; /* untextured */
            s_lastTex = 0;
            GFX_BEGIN = 1;
            skyFlat(-48, fillTop, fill);
            skyFlat(368, fillTop, fill);
            skyFlat(368, 240, fill);
            skyFlat(-48, 240, fill);
            GFX_END = 0;
        }
    }
}

static void drawSky(const int16_t m[9])
{
    s_skyWide = g_ndsWide;
    drawSkyImpl(m);
    s_skyWide = 0;
}


#ifndef NDS_NO_DLIST
/* everything is baked display lists for DS, because, well, it's the best.
 * parts and decorations are packed once into a ring and sent by DMA from then on,
 * so the per-frame calculation is only view test and mtx. */
#define WL_ENTRIES 1536 /* parts + decorations + pieces: 1418 on the largest course */
#define WL_BAKES   12
#define WL_WORDS   (192 * 1024 / 4)
struct WorldList {
    uint32_t key;   /* 0: none */
    uint32_t start; /* monotonic word offset into the ring */
    uint16_t nverts, nfaces, elF, elV, merged, strips, notex;
};
static struct WorldList s_wl[WL_ENTRIES];
static uint32_t *s_ring, s_ringWords, s_ringHead;
static unsigned s_bakes;

static void worldListsReset(void) /* a course change */
{
    memset(s_wl, 0, sizeof s_wl);
    s_ringHead = 0;
    if (!s_ring) /* kept from course to course; less, or nothing (drawn by hand), if memory is short */
        for (s_ringWords = WL_WORDS; s_ringWords >= WL_WORDS / 4 && !(s_ring = (uint32_t *)malloc(s_ringWords * 4)); s_ringWords /= 2) {}
}

static inline uint32_t wlKey(unsigned step) { return (((g_ndsBindGen + 1u) << 4) | ((unsigned)g_ndsCull << 2) | step); }

/* the finished list (s_rlTmp[1..]) into the ring */
static void wlStore(struct WorldList *e, const DlBuild *b, uint32_t key)
{
    if (b->over) return;
    e->key = key;
    if (!e->nfaces) return;
    const uint32_t n = b->n + 1;
    uint32_t off = s_ringHead % s_ringWords;
    if (off + n > s_ringWords) s_ringHead += s_ringWords - off, off = 0;
    e->start = s_ringHead;
    s_ringHead += n;
    s_rlTmp[0] = b->n;
    memcpy(s_ring + off, s_rlTmp, n * 4);
    DC_FlushRange(s_ring + off, n * 4);
}

static void wlVertex(DlBuild *b, const struct SrVertex *v, uint32_t colour, int u, int t, int sh)
{
    dlVertex(b, colour, u >> sh, t >> sh, ((uint32_t)(uint16_t)v->y << 16) | (uint16_t)v->x, (uint16_t)v->z);
}

/* the same faces, strips and formats as the hand-written loop in ndsWorldDraw */
static void bakePart(struct WorldList *e, const struct SrPart *p, unsigned lodStep, const NdsTexSlot *slot, unsigned slotCount, uint32_t key)
{
    DlBuild b;
    dlInit(&b, s_rlTmp + 1, RL_TMP_WORDS);
    memset(e, 0, sizeof *e);
    const struct SrVertex *v = &s_pv[p->vfirst];
    const struct SrStripFace *f = &s_pf[p->ffirst];
    int open = 0, stU3 = 0, stW3 = 0, stU2 = 0, stW2 = 0;
    const struct SrVertex *stQ3 = 0, *stQ2 = 0;
    uint32_t stC3 = 0, stC2 = 0, stTex = 0, stPal = 0, stCull = 0, lt = 0xFFFFFFFFu, lp = 0xFFFFFFFFu, lf = 0xFFFFFFFFu;
    for (unsigned k = 0; k < p->fcount;) {
        const unsigned ti = f[k].tref;
        unsigned run = 1;
        while (run < lodStep && k + run < p->fcount && f[k + run].tref == ti && ((f[k + run].flags ^ f[k].flags) & 0x83) == 0) run++;
        const unsigned last = k + run - 1;
        const struct SrStripFace *fk = &f[k];
        k += run;
        if (ti >= slotCount || !slot[ti].tex) { e->notex++; continue; }
        const struct SrVertex *q0 = &v[2 * (k - run)], *q1 = &v[2 * (k - run) + 1], *q2 = &v[2 * last + 3], *q3 = &v[2 * last + 2];
        int u[4], w[4];
        texCorners(&s_tref[ti], 4, u, w);
        uint32_t c0, c1, c2, c3;
        if (fk->flags & 0x80) c0 = c1 = c2 = c3 = gxColour(fk->flat);
        else c0 = gxColour(q0->rgb & 0x7FFF), c1 = gxColour(q1->rgb & 0x7FFF), c2 = gxColour(q2->rgb & 0x7FFF), c3 = gxColour(q3->rgb & 0x7FFF);
        const uint32_t cb = cullFor(fk->flags, s_ccT ? &s_ccT[fk - s_pf] : 0, &v[2 * (k - run)], &v[2 * (k - run) + 1], &v[2 * (k - run) + 3]);
        const uint32_t tex = slot[ti].tex, pal = slot[ti].pal;
        const int sh = (int)UVSH(tex);
        const int cont = open && q0 == stQ3 && q1 == stQ2 && u[0] == stU3 && w[0] == stW3 && u[1] == stU2 && w[1] == stW2
                         && c0 == stC3 && c1 == stC2 && tex == stTex && pal == stPal && cb == stCull;
        if (cont) {
            if (cb != POLY_CULL_NONE) e->elF++, e->elV += 2;
            wlVertex(&b, q3, c3, u[3], w[3], sh);
            wlVertex(&b, q2, c2, u[2], w[2], sh);
            e->nverts += 2, e->strips++;
        } else {
            if (tex != lt) dlCmd(&b, DL_OP_TEXFMT, 1, TEXWORD(tex), 0), lt = tex;
            if (pal != lp) dlCmd(&b, DL_OP_PALFMT, 1, pal, 0), lp = pal;
            if (TRACK_FMT(s_trackAlpha, cb) != lf) lf = TRACK_FMT(s_trackAlpha, cb), dlCmd(&b, DL_OP_POLYFMT, 1, lf, 0);
            if (cb != POLY_CULL_NONE) e->elF++, e->elV += 4;
            dlCmd(&b, DL_OP_BEGIN, 1, 3, 0);
            wlVertex(&b, q0, c0, u[0], w[0], sh);
            wlVertex(&b, q1, c1, u[1], w[1], sh);
            wlVertex(&b, q3, c3, u[3], w[3], sh);
            wlVertex(&b, q2, c2, u[2], w[2], sh);
            e->nverts += 4;
        }
        open = 1, stQ3 = q3, stQ2 = q2, stU3 = u[3], stW3 = w[3], stU2 = u[2], stW2 = w[2];
        stC3 = c3, stC2 = c2, stTex = tex, stPal = pal, stCull = cb;
        e->nfaces++;
        if (run > 1) e->merged += (uint16_t)run;
    }
    if (open) dlCmd(&b, DL_OP_END, 0, 0, 0);
    dlGroup(&b);
    wlStore(e, &b, key);
}

static void bakeDeco(struct WorldList *e, const struct SrVertex *dv, const struct SrDecoFace *df, unsigned nf, const NdsTexSlot *slot,
                     unsigned slotCount, uint32_t key)
{
    DlBuild b;
    dlInit(&b, s_rlTmp + 1, RL_TMP_WORDS);
    memset(e, 0, sizeof *e);
    uint32_t lt = 0xFFFFFFFFu, lp = 0xFFFFFFFFu, lf = 0xFFFFFFFFu;
    for (int quad = 0; quad < 2; quad++) {
        int open = 0;
        const struct SrDecoFace *f = df;
        for (unsigned k = 0; k < nf; k++, f++) {
            if (((f->flags & 0x80) != 0) != (quad != 0)) continue;
            const unsigned ti = f->tref;
            if (ti >= slotCount || !slot[ti].tex) { e->notex++; continue; }
            const unsigned hi = f->hi;
            const unsigned s0 = f->i0 | ((hi & 1u) << 8), s1 = f->i1 | ((hi & 2u) << 7),
                           s2 = f->i2 | ((hi & 4u) << 6), s3 = quad ? f->i3 | ((hi & 8u) << 5) : s2;
            const uint32_t cb = cullFor(f->flags, s_ccD ? &s_ccD[f - s_df] : 0, &dv[s0], &dv[s1], &dv[s2]);
            const uint32_t tex = slot[ti].tex, pal = slot[ti].pal;
            const int sh = (int)UVSH(tex);
            if (tex != lt) dlCmd(&b, DL_OP_TEXFMT, 1, TEXWORD(tex), 0), lt = tex;
            if (pal != lp) dlCmd(&b, DL_OP_PALFMT, 1, pal, 0), lp = pal;
            if (TRACK_FMT(31, cb) != lf) { /* the format is latched at BEGIN */
                lf = TRACK_FMT(31, cb);
                dlCmd(&b, DL_OP_POLYFMT, 1, lf, 0);
                open = 0;
            }
            if (!open) dlCmd(&b, DL_OP_BEGIN, 1, quad ? 1 : 0, 0), open = 1;
            if (cb != POLY_CULL_NONE) e->elF++, e->elV += quad ? 4 : 3;
            int u[4], w[4];
            texCorners(&s_tref[ti], quad ? 4 : 3, u, w);
            wlVertex(&b, &dv[s0], gxColour(dv[s0].rgb & 0x7FFF), u[0], w[0], sh);
            wlVertex(&b, &dv[s1], gxColour(dv[s1].rgb & 0x7FFF), u[1], w[1], sh);
            wlVertex(&b, &dv[s2], gxColour(dv[s2].rgb & 0x7FFF), u[2], w[2], sh);
            if (quad) wlVertex(&b, &dv[s3], gxColour(dv[s3].rgb & 0x7FFF), u[3], w[3], sh);
            e->nverts += quad ? 4 : 3, e->nfaces++;
        }
        if (open) dlCmd(&b, DL_OP_END, 0, 0, 0);
    }
    dlGroup(&b);
    wlStore(e, &b, key);
}

static inline int wlValid(const struct WorldList *e, uint32_t key)
{
    return e->key == key && (!e->nfaces || s_ringHead - e->start <= s_ringWords);
}

/* sends a valid list if all of it fits this frame's budget (else the hand-written loop draws what fits); 1 = done */
static int wlSend(const struct WorldList *e, int *verts, int *faces)
{
    if (VERTS_NOW(*verts) + e->nverts > VERTEX_BUDGET || FACES_NOW(*faces) + g_ndsGx.racerFaces + e->nfaces >= POLY_BUDGET) return 0;
    skipT += e->notex;
    if (!e->nfaces) return 1;
    glCallList(s_ring + e->start % s_ringWords);
    *verts += e->nverts, *faces += e->nfaces;
    s_elF += e->elF, s_elV += e->elV;
    s_savP += (256 - s_shareP) * (unsigned)e->elF, s_savV += (256 - s_shareV) * (unsigned)e->elV;
    g_ndsGx.strips += e->strips, g_ndsGx.stripFaces += e->merged;
    s_lastTex = s_lastPal = s_curFmt = 0xFFFFFFFFu; /* the list set its own: the next face drawn by hand sets them again */
    return 1;
}
#endif

void ndsWorldDraw(void)
{
    uint32_t gen = 0;
    const uint8_t *pack = sr_coursePack(&gen);
    if (!pack) return;
    const uint32_t t0 = ndsTicks();
    s_fq = s_fn = 0;
    if (ndsTexTaken()) s_gen = 0xFFFFFFFFu; /* the menus laid out texture memory since: bind the course again */
    if (gen != s_gen) {
        bindCourse(pack);
        s_gen = gen;
    }
    /* ndsTexAnim() is not called: it switches the texture banks to LCD while the engine renders (the screen flickered sky blue) */
    sr_courseDoors(); /* the ring doors' faces follow the game's state (P12c) */
    if (ndsRacerDirty()) {
        /* the race's characters were read after the bind (or a rematch changed them): once their uploads have stopped for
         * a few frames the texture memory is laid out again, so each page keeps only what the characters of this race
         * fill (a page nobody uses takes next to nothing) */
        static unsigned seen;
        static int stable;
        if (g_ndsRacerRev != seen) seen = g_ndsRacerRev, stable = 0;
        else if (++stable >= 3) {
            swiWaitForVBlank(); /* nothing of the last frame may still read the texture banks */
            swiWaitForVBlank();
            ndsTexBind(pack);
            stable = 0;
        }
    }
    if (!s_info || !s_parts || !s_pv || !s_pf || !s_tref) return;

    g_ndsGx.stripFaces = g_ndsGx.stripSame = g_ndsGx.stripUv = g_ndsGx.strips = 0;

    const int32_t cx = g_camIntX, cy = g_camIntY, cz = g_camIntZ;
    int16_t m[9];
    static const unsigned kUsed[9] = {0, 4, 8, 1, 5, 9, 2, 6, 10}; /* draw_frame.cpp gameCamera */
    for (unsigned i = 0; i < 9; i++) m[i] = (int16_t)g_viewMtx[kUsed[i]];
    /* the frame must fit its 33 ms: the geometry engine's time per polygon is what is spent (the CPU waits on its FIFO),
     * so the polygon budget follows the measured work of the last frame (platform_frame), 2000 .. 900 */
    {   /* slow: the average of 45 frames moves the budget by one step, so that the distance does not pulse */
        static int acc, cnt;
        acc += g_ndsGx.workMs;
        if (++cnt >= 45 && ADAPT_BUDGET) {
            const int avg = acc / cnt;
            if (avg > 32) { s_polyBudget -= 100; if (s_polyBudget < 900) s_polyBudget = 900; }
            else if (avg < 27 && s_polyBudget < 2000) s_polyBudget += 50;
            acc = cnt = 0;
        }
    }
    g_ndsGx.polyBudget = s_polyBudget;
    {   /* the share of the culled-eligible faces that took room last frame: polygons / vertices in memory less those that cannot
         * be culled (the racers, the ground, the billboards, the non-eligible faces), over the eligible ones; smoothed */
        if (s_lastElF > 100) {
            int nelP = s_lastTotF - s_lastElF, nelV = s_lastTotV - s_lastElV;
            if (nelP < 0) nelP = 0;
            if (nelV < 0) nelV = 0;
            int p = (int)(((int64_t)(g_ndsGx.polyRam - nelP) * 256) / s_lastElF);
            int v = (int)(((int64_t)(g_ndsGx.vtxRam - nelV) * 256) / s_lastElV);
            if (p < 16) p = 16;
            if (p > 256) p = 256;
            if (v < 16) v = 16;
            if (v > 256) v = 256;
            s_shareP = (s_shareP * 3 + (unsigned)p) / 4, s_shareV = (s_shareV * 3 + (unsigned)v) / 4;
        } else s_shareP = s_shareV = 256;
        g_ndsShare = s_shareP;
        s_savP = s_savV = 0, s_elF = s_elV = 0, s_extraF = s_extraV = 0;
    }
    /* dynamic draw distance: count racers in view first, then scale based on poly count of last frame and if frame drops occur */
    const int32_t pcFar = (int32_t)(uint16_t)g_farClipDepth * 8;
    sr_racersLoad(); /* reads the race's racer packs when the set changed (once per race) */
    const int nRacers = sr_racersFrame(s_racers, pcFar * FAR_MAX_PCT / 100);
    static int s_fbQ = FAR_START_PCT * 4, s_farPct = FAR_START_PCT; /* s_fbQ: quarter percents */
    {
        int cap = FAR_MAX_PCT - (nRacers > 1 ? nRacers - 1 : 0) * FAR_PER_RACER;
        if (cap < FAR_MIN_PCT) cap = FAR_MIN_PCT;
        const int polys = g_ndsGx.polyRam, work = g_ndsGx.workMs;
        if (skipV + skipP > 0 || polys > POLY_FULL || g_ndsGx.vtxRam > VERTEX_BUDGET - 300) s_fbQ -= 8; /* still last frame's counts */
        else if (work > WORK_HIGH_MS || polys > POLY_HIGH || g_ndsGx.vtxRam > VERTEX_BUDGET - 700) s_fbQ -= 4;
        else if (polys < POLY_EMPTY) s_fbQ += 4;
        else if (polys < POLY_LOW) s_fbQ += 2;
        if (s_fbQ < FAR_MIN_PCT * 4) s_fbQ = FAR_MIN_PCT * 4;
        if (s_fbQ > cap * 4) s_fbQ = cap * 4;
        const int want = s_fbQ / 4;
        const int d = want - s_farPct; /* 2 % a frame at most */
        s_farPct += d > 2 ? 2 : d < -2 ? -2 : d;
    }
    g_ndsGx.farPct = s_farPct;
    int32_t far = pcFar * s_farPct / 100;
    if (far < 1024) far = 1024;

    /* parts and decorations that can be seen, nearest first (idx < nparts: a part, else decoration idx - nparts) */
    static Cand cand[MAX_CAND], raw[MAX_CAND];
    unsigned nc = 0;
    const unsigned np = s_info->nparts, nd = s_decos ? s_info->ndecs : 0;
    const int *live = (const int *)g_objectStructArray; /* the game's live objects, 17 ints each: parts, then decorations */
    for (unsigned i = 0; i < np + nd; i++) {
        int32_t ox, oy, oz, r;
        if (i < np) {
            const struct SrPart *p = &s_parts[i];
            if (p->radius == 0xFFFF || p->fcount == 0) continue;
            if (live && *(const short *)((const char *)(live + i * 17) + 0x2C) == -1) continue; /* switched off */
            ox = p->ox, oy = p->oy, oz = p->oz, r = p->radius;
        } else {
            const struct SrDeco *d = &s_decos[i - np];
            if (d->radius == 0xFFFF || (d->flags & 2)) continue; /* flags bit 1: drawn from GRDF by the objects */
            const int *go = live ? live + i * 17 : 0;
            if (go && *(const short *)((const char *)go + 0x2C) == -1) continue; /* taken / switched off */
            if (d->flags & 1) {
                if (go) ox = go[8], oy = go[9], oz = go[10];
                else ox = d->kx, oy = d->ky, oz = d->kz;
            } else {
                ox = d->px, oy = d->py, oz = d->pz;
            }
            r = d->radius;
        }
        int32_t vz;
        if (!sphereVisible(m, cx, cy, cz, ox, oy, oz, r, far, &vz)) continue;
        if (nc < MAX_CAND) { /* collected unsorted; a counting sort by depth follows (the insertion sort cost O(n^2) moves) */
            raw[nc].z = vz;
            raw[nc].key = i < KEEP_IDX && s_drawnPrev[i] ? vz - KEEP_BONUS(far) : vz;
            raw[nc].idx = (uint16_t)i;
            nc++;
        }
    }
    {   /* nearest first in 128 depth bins (order inside a bin is the file's) */
        NDS_DTCM_BSS static unsigned bins[129];
        for (int i = 0; i <= 128; i++) bins[i] = 0;
        const uint32_t inv = (uint32_t)((128u << 16) / (uint32_t)(far > 0 ? far : 1)); /* one division */
        for (unsigned i = 0; i < nc; i++) {
            int b = raw[i].key <= 0 ? 0 : (int)(((uint32_t)raw[i].key * inv) >> 16);
            if (b > 127) b = 127;
            bins[b + 1]++;
        }
        for (int i = 0; i < 128; i++) bins[i + 1] += bins[i];
        for (unsigned i = 0; i < nc; i++) {
            int b = raw[i].key <= 0 ? 0 : (int)(((uint32_t)raw[i].key * inv) >> 16);
            if (b > 127) b = 127;
            cand[bins[b]++] = raw[i];
        }
    }

    PHASE(1); /* culling and sorting */
    fogSetup(far);
    drawSky(m);

    /* The far plane sits half as far again as the cull distance, and polygons that cross it are dropped */
    loadProjection(far + far / 2, 0);
    GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(2);
    int verts = 0;
    int faces = 0, skipped = 0;
    skipV = skipP = skipT = 0;
    /* the ground first: its depth is behind everything, so only the room it takes matters, and drawn last it was
     * the first thing the full vertex memory dropped */
    drawGround(m, cx, cy, cz, far, &verts, &faces);
    PHASE(2);
    loadProjection(far + far / 2, 0);
    GFX_POLY_FORMAT = POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(6);
    s_zBias = 6;
    loadProjection(far + far / 2, 0);
    drawRacers(nRacers, &verts);
    s_elF += s_racerElF, s_elV += s_racerElV;
    s_savP += (256 - s_shareP) * (unsigned)s_racerElF, s_savV += (256 - s_shareV) * (unsigned)s_racerElV;
    PHASE(3);
    s_zBias = 0;
    loadProjection(far + far / 2, 0);

    s_trackAlpha = s_info->course == 5 ? 25 : 31; /* 25 / 31: 19 % translucent */
    s_curFmt = TRACK_FMT(s_trackAlpha, cullBits(0));
    GFX_POLY_FORMAT = s_curFmt;
    int32_t rv[9];
    for (unsigned i = 0; i < 9; i++) rv[i] = m[i];

    unsigned slotCount = 0;
    const NdsTexSlot *slot = ndsTexSlots(&slotCount);
#ifndef NDS_NO_DLIST
    s_bakes = 0;
#endif
    s_lastTex = s_lastPal = 0xFFFFFFFFu;

    /* the track first (nearest to farthest), then the decorations with what is left, at most 35 % of the budget: the
     * trees near the player used to take the polygons that the road ahead needed */
    int decoFaces = 0;
    for (int pass = 0; pass < 2; pass++) {
    for (unsigned c = 0; c < nc; c++) {
        const unsigned idx = cand[c].idx;
        if ((idx < np) != (pass == 0)) continue;
        if (idx < np) {
            const struct SrPart *p = &s_parts[idx];
            const struct SrVertex *v = &s_pv[p->vfirst];
            const struct SrStripFace *f = &s_pf[p->ffirst];
            loadMat(rv, rv, -cx, -cy, -cz);
            const int fading = s_fogOn && cand[c].z + (int32_t)p->radius > s_fog0;
            const ZRow zr = zRow(rv, rv, -cx, -cy, -cz);
            /* A part is a strip: face k has the cross-sections (vertices 2k, 2k+1) and (2k+2, 2k+3). Far parts are drawn
             * with merged faces: a run of faces on one texture becomes one quad from the first near edge to the last far
             * edge (the texel cell stretched over the run), 2 faces a quad beyond 35 % of the draw distance and 3 beyond
             * 65 %. Half the polygons for the far road, and no quad that appears and vanishes one by one. */
            unsigned lodStep = cand[c].z > far * 65 / 100 ? 3u : cand[c].z > far * 35 / 100 ? 2u : 1u;
            if (idx < KEEP_IDX) { /* the step of the last frame stays until the depth is a margin past the threshold */
                const unsigned prev = s_stepPrev[idx];
                if (prev && prev != lodStep) {
                    const int32_t zz = cand[c].z, mg = LOD_MARGIN(far);
                    const int32_t t1 = far * 35 / 100, t2 = far * 65 / 100;
                    if (prev == 1 && zz < t1 + mg) lodStep = 1;
                    else if (prev == 2 && zz > t1 - mg && zz < t2 + mg) lodStep = 2;
                    else if (prev == 3 && zz > t2 - mg) lodStep = 3;
                }
                s_stepPrev[idx] = (uint8_t)lodStep;
            }
            const int facesBefore = faces;
#ifndef NDS_NO_DLIST
            if (!fading && s_ring && idx < WL_ENTRIES && !s_noBake[idx]) {
                struct WorldList *e = &s_wl[idx];
                const uint32_t key = wlKey(lodStep);
                if (!wlValid(e, key) && s_bakes < WL_BAKES) s_bakes++, bakePart(e, p, lodStep, slot, slotCount, key);
                if (wlValid(e, key) && wlSend(e, &verts, &faces)) {
                    if (faces > facesBefore && idx < KEEP_IDX) s_drawnNow[idx] = 1;
                    continue;
                }
            }
#endif
            /* Quad strips: a part is a row of quads whose vertices 2k, 2k + 1 are shared with the next face. When the next face
             * carries the same texture slot, culling, colours and texture coordinates on the shared edge, it goes out as the
             * strip's next pair of vertices (2 instead of 4); anything else starts a new strip. (user + a reviewer, 2026-12-20) */
            int stOpen = 0, stU3 = 0, stW3 = 0, stU2 = 0, stW2 = 0;
            const struct SrVertex *stQ3 = 0, *stQ2 = 0;
            uint32_t stC3 = 0, stC2 = 0, stTex = 0, stPal = 0, stCull = 0;
            for (unsigned k = 0; k < p->fcount;) {
                FIFO_SAMPLE();
                if (VERTS_NOW(verts) + 4 > VERTEX_BUDGET) { skipped += (int)(p->fcount - k); skipV += (int)(p->fcount - k); break; }
                if (FACES_NOW(faces) + g_ndsGx.racerFaces >= POLY_BUDGET) { skipped += (int)(p->fcount - k); skipP += (int)(p->fcount - k); break; }
                const unsigned ti = f[k].tref;
                unsigned run = 1;
                while (run < lodStep && k + run < p->fcount && f[k + run].tref == ti && ((f[k + run].flags ^ f[k].flags) & 0x83) == 0) run++;
                const unsigned last = k + run - 1;
                const struct SrStripFace *fk = &f[k];
                k += run;
                if (ti >= slotCount || !slot[ti].tex) { skipped++; skipT++; continue; }
                const struct SrVertex *q0 = &v[2 * (k - run)], *q1 = &v[2 * (k - run) + 1], *q2 = &v[2 * last + 3], *q3 = &v[2 * last + 2];
                int32_t z0 = 0, z1 = 0, z2 = 0, z3 = 0;
                if (fading) {
                    z0 = zOf(&zr, q0->x, q0->y, q0->z); z1 = zOf(&zr, q1->x, q1->y, q1->z);
                    z2 = zOf(&zr, q2->x, q2->y, q2->z); z3 = zOf(&zr, q3->x, q3->y, q3->z);
                    int32_t zmin = z0 < z1 ? z0 : z1; if (z2 < zmin) zmin = z2; if (z3 < zmin) zmin = z3;
                    if (zmin > s_fog1) continue; /* wholly past the fog end */
                }
                int u[4], w[4];
                texCorners(&s_tref[ti], 4, u, w);
                uint32_t c0, c1, c2, c3;
                if (fk->flags & 0x80) {
                    uint32_t fc = fk->flat;
                    if (fading) fc = fade15(fc, (z0 + z1 + z2 + z3) >> 2);
                    c0 = c1 = c2 = c3 = gxColour(fc);
                } else if (fading) {
                    c0 = gxColour(fade15(q0->rgb & 0x7FFF, z0)); c1 = gxColour(fade15(q1->rgb & 0x7FFF, z1));
                    c2 = gxColour(fade15(q2->rgb & 0x7FFF, z2)); c3 = gxColour(fade15(q3->rgb & 0x7FFF, z3));
                } else {
                    c0 = gxColour(q0->rgb & 0x7FFF); c1 = gxColour(q1->rgb & 0x7FFF);
                    c2 = gxColour(q2->rgb & 0x7FFF); c3 = gxColour(q3->rgb & 0x7FFF);
                }
                const uint32_t cb = cullFor(fk->flags, s_ccT ? &s_ccT[fk - s_pf] : 0, &v[2 * (k - run)], &v[2 * (k - run) + 1], &v[2 * (k - run) + 3]);
                const int cont = stOpen && q0 == stQ3 && q1 == stQ2 && u[0] == stU3 && w[0] == stW3 && u[1] == stU2 && w[1] == stW2
                                 && c0 == stC3 && c1 == stC2 && slot[ti].tex == stTex && slot[ti].pal == stPal && cb == stCull;
                if (cont) {
                    if (cb != POLY_CULL_NONE) noteEligible(2);
                    vtx(q3, c3, u[3], w[3]); /* the strip's next pair: the far edge, left then right */
                    vtx(q2, c2, u[2], w[2]);
                    verts += 2;
                    g_ndsGx.strips++;
                } else {
                    bindTex(&slot[ti]);
                    if (TRACK_FMT(s_trackAlpha, cb) != s_curFmt) s_curFmt = TRACK_FMT(s_trackAlpha, cb), GFX_POLY_FORMAT = s_curFmt;
                    if (cb != POLY_CULL_NONE) noteEligible(4);
                    GFX_BEGIN = 3; /* quad strip: the first quad is v0 v1 v3 v2 of the pairs sent, i.e. q0 q1 q2 q3 */
                    vtx(q0, c0, u[0], w[0]);
                    vtx(q1, c1, u[1], w[1]);
                    vtx(q3, c3, u[3], w[3]);
                    vtx(q2, c2, u[2], w[2]);
                    verts += 4;
                }
                stOpen = 1, stQ3 = q3, stQ2 = q2, stU3 = u[3], stW3 = w[3], stU2 = u[2], stW2 = w[2];
                stC3 = c3, stC2 = c2, stTex = slot[ti].tex, stPal = slot[ti].pal, stCull = cb;
                faces++;
                if (run > 1) g_ndsGx.stripFaces += (int)run; /* now: faces that were merged into a far quad */
            }
            GFX_END = 0;
            if (faces > facesBefore && idx < KEEP_IDX) s_drawnNow[idx] = 1;
        } else {
            const unsigned di = idx - np;
            const int facesBeforeD = faces;
            const struct SrDeco *d = &s_decos[di];
            int32_t kx = d->kx, ky = d->ky, kz = d->kz;
            int rx = d->rx, ry = d->ry, rz = d->rz;
            const int rotating = d->flags & 1;
            if (live && rotating) {
                const char *go = (const char *)(live + idx * 17);
                rx = *(const short *)(go + 0x18), ry = *(const short *)(go + 0x1A), rz = *(const short *)(go + 0x1C);
                kx = ((const int *)go)[8], ky = ((const int *)go)[9], kz = ((const int *)go)[10];
            }
            int32_t rm[9];
            if (rotating) composeEuler(rm, rv, rx, ry, rz);
            else memcpy(rm, rv, sizeof(rm));
            loadMat(rm, rv, kx - cx, ky - cy, kz - cz);
            const int fading = s_fogOn && cand[c].z + (int32_t)d->radius > s_fog0;
            const ZRow zr = zRow(rm, rv, kx - cx, ky - cy, kz - cz);
            const struct SrVertex *dv = &s_dv[d->vfirst];
            /* a large static decoration is cut into pieces, each culled on its own; its faces index the whole */
            unsigned npieces = d->ccount && s_dcl ? d->ccount : 1;
            for (unsigned pc = 0; pc < npieces; pc++) {
                const struct SrDecoFace *df = &s_df[d->ffirst];
                unsigned nf = (unsigned)d->ntris + d->nquads;
                if (d->ccount && s_dcl) {
                    const struct SrDecoCluster *cl = &s_dcl[d->cfirst + pc];
                    int32_t vz;
                    if (!sphereVisible(m, cx, cy, cz, kx + cl->cx, ky + cl->cy, kz + cl->cz, cl->radius, far, &vz)) continue;
                    df += cl->ffirst;
                    nf = cl->nfaces;
                }
#ifndef NDS_NO_DLIST
                const unsigned wli = d->ccount && s_dcl ? np + nd + d->cfirst + pc : np + di;
                if (!fading && s_ring && wli < WL_ENTRIES && !s_noBake[wli]) {
                    struct WorldList *e = &s_wl[wli];
                    const uint32_t key = wlKey(1);
                    if (!wlValid(e, key) && s_bakes < WL_BAKES) s_bakes++, bakeDeco(e, dv, df, nf, slot, slotCount, key);
                    const int before = faces;
                    if (wlValid(e, key) && wlSend(e, &verts, &faces)) { decoFaces += faces - before; continue; }
                }
#endif
                for (int quad = 0; quad < 2; quad++) {
                    GFX_BEGIN = quad ? 1 : 0;
                    const struct SrDecoFace *f = df;
                    for (unsigned k = 0; k < nf; k++, f++) {
                        FIFO_SAMPLE();
                        if (((f->flags & 0x80) != 0) != (quad != 0)) continue;
                        /* no separate cap for the decorations any more (user, 2026-12-18): they come last, after the ground, the racers and the track */
                        if (VERTS_NOW(verts) + 4 > VERTEX_BUDGET) { skipped++; skipV++; continue; }
                        if (FACES_NOW(faces) + g_ndsGx.racerFaces >= POLY_BUDGET) { skipped++; skipP++; continue; }
                        unsigned ti = f->tref;
                        if (ti >= slotCount || !slot[ti].tex) { skipped++; skipT++; continue; }
                        const unsigned hi = f->hi;
                        const unsigned s0 = f->i0 | ((hi & 1u) << 8), s1 = f->i1 | ((hi & 2u) << 7),
                                       s2 = f->i2 | ((hi & 4u) << 6), s3 = quad ? f->i3 | ((hi & 8u) << 5) : s2;
                        int32_t z0 = 0, z1 = 0, z2 = 0, z3 = 0;
                        if (fading) {
                            z0 = zOf(&zr, dv[s0].x, dv[s0].y, dv[s0].z); z1 = zOf(&zr, dv[s1].x, dv[s1].y, dv[s1].z);
                            z2 = zOf(&zr, dv[s2].x, dv[s2].y, dv[s2].z);
                            z3 = quad ? zOf(&zr, dv[s3].x, dv[s3].y, dv[s3].z) : z2;
                            int32_t zmin = z0 < z1 ? z0 : z1; if (z2 < zmin) zmin = z2; if (z3 < zmin) zmin = z3;
                            if (zmin > s_fog1) continue;
                        }
                        bindTex(&slot[ti]);
                        {   /* a face of the other cull setting starts a new run of polygons (the format is latched at BEGIN) */
                            const uint32_t cb = cullFor(f->flags, s_ccD ? &s_ccD[f - s_df] : 0, &dv[s0], &dv[s1], &dv[s2]);
                            if (TRACK_FMT(31, cb) != s_curFmt) {
                                s_curFmt = TRACK_FMT(31, cb); /* decorations are opaque */
                                GFX_POLY_FORMAT = s_curFmt;
                                GFX_BEGIN = quad ? 1 : 0;
                            }
                            if (cb != POLY_CULL_NONE) noteEligible(quad ? 4 : 3);
                        }
                        int u[4], w[4];
                        texCorners(&s_tref[ti], quad ? 4 : 3, u, w);
                        vtx(&dv[s0], gxColour(fading ? fade15(dv[s0].rgb & 0x7FFF, z0) : dv[s0].rgb & 0x7FFF), u[0], w[0]);
                        vtx(&dv[s1], gxColour(fading ? fade15(dv[s1].rgb & 0x7FFF, z1) : dv[s1].rgb & 0x7FFF), u[1], w[1]);
                        vtx(&dv[s2], gxColour(fading ? fade15(dv[s2].rgb & 0x7FFF, z2) : dv[s2].rgb & 0x7FFF), u[2], w[2]);
                        if (quad) vtx(&dv[s3], gxColour(fading ? fade15(dv[s3].rgb & 0x7FFF, z3) : dv[s3].rgb & 0x7FFF), u[3], w[3]);
                        verts += quad ? 4 : 3;
                        faces++;
                        decoFaces++;
                    }
                    GFX_END = 0;
                }
            }
            if (faces > facesBeforeD && idx < KEEP_IDX) s_drawnNow[idx] = 1;
        }
    }
    PHASE(4 + pass); /* 4: the track, 5: the decorations */
    }
    {   /* what this frame drew is what the next one keeps in front */
        const unsigned tot = np + nd < KEEP_IDX ? np + nd : KEEP_IDX;
        memcpy(s_drawnPrev, s_drawnNow, tot);
        memset(s_drawnNow, 0, tot);
    }

    drawObjects(pcFar * OBJ_FAR_PCT / 100);
    s_lastElF = s_elF, s_lastElV = s_elV;
    s_lastTotF = faces + g_ndsGx.racerFaces + s_extraF, s_lastTotV = verts + s_extraV; /* verts already holds the racers' */
    PHASE(6);
    drawHud();
    PHASE(7);

    g_ndsGx.parts = (int)nc;
    g_ndsGx.faces = faces;
    g_ndsGx.skipped = skipped;
    g_ndsGx.skipV = skipV, g_ndsGx.skipP = skipP, g_ndsGx.skipT = skipT;

    /* frame's poly/vtx count, read before stale */
    while (GFX_STATUS & (1u << 27)) {} /* wait for gx fifo empty */
    g_ndsGx.polyRam = GFX_POLYGON_RAM_USAGE;
    g_ndsGx.vtxRam = GFX_VERTEX_RAM_USAGE;
    glFlush(1); /* translucent polygons in submission order (GL_TRANS_MANUALSORT); swap at the next vertical blank */
}

void sr_consoleFrameReady(void)
{
    ndsWorldDraw();
}


/* ---- the racers on the menus' podiums (RenderCharacterOnPodium: front.c's g_srFrontPodium, limb matrices and the projection in the
 * GTE's form) as projected, lit faces for the front end (front_nds.c merges them with the scene's by depth). The same rules as
 * render/racers.cpp limbFaces: back faces (the game's cross product test, mirror flips it), corners nearer than 128, faces wholly
 * past one edge. The light is the lighting row normalised by the model's brightest value, as in the race. ---- */
#include "game/front.h"
#define POD_MAXV 512
static int16_t s_pdx[POD_MAXV], s_pdy[POD_MAXV];
static int32_t s_pdz[POD_MAXV];
static uint16_t s_pdc[POD_MAXV];

static inline int32_t podCross(int ax, int ay, int bx, int by, int cx, int cy)
{
    return (by - ay) * (cx - ax) - (cy - ay) * (bx - ax);
}

int ndsPodiumFaces(struct NdsFrontFace *out, int max)
{
    if (!g_srFront || !g_srFrontPodium || g_srFrontPodiumCount <= 0) return 0;
    const int32_t H = g_srFrontPodiumProj[0], OFX = g_srFrontPodiumProj[1], OFY = g_srFrontPodiumProj[2];
    int n = 0;
    for (int r = 0; r < g_srFrontPodiumCount; r++) {
        const struct SrRacerDraw *rd = &g_srFrontPodium[r];
        const struct SrRacerModel *m = rd->model;
        if (!m || !rd->light) continue;
        const unsigned nv = m->info->nverts < POD_MAXV ? m->info->nverts : POD_MAXV;
        const unsigned lmx = ((31u << 16) + lightMax(m) - 1) / lightMax(m);
        const int mir = rd->mirror ? 1 : 0;
        for (unsigned i = 0; i < nv; i++) s_pdc[i] = (uint16_t)gxLight(rd->light[i], lmx);
        for (unsigned l = 0; l < rd->nlimbs && l < SR_RACER_LIMBS; l++) {
            const struct SrCharLimb *L = &m->limbs[l];
            if ((rd->lodCut && L->fcount < rd->lodCut) || !L->vcount || L->vfirst + L->vcount > nv) continue;
            const struct SrRacerLimb *K = &rd->limb[l];
            const int32_t r0 = K->r[0], r1 = K->r[1], r2 = K->r[2], r3 = K->r[3], r4 = K->r[4], r5 = K->r[5], r6 = K->r[6], r7 = K->r[7], r8 = K->r[8];
            for (unsigned i = L->vfirst; i < L->vfirst + L->vcount; i++) {
                const struct SrCharVertex *v = &m->verts[i];
                const int32_t vx = v->x, vy = v->y, vz = v->z;
                const int32_t cx = K->t[0] + ((r0 * vx + r1 * vy + r2 * vz) >> 12);
                const int32_t cy = K->t[1] + ((r3 * vx + r4 * vy + r5 * vz) >> 12);
                int32_t cz = K->t[2] + ((r6 * vx + r7 * vy + r8 * vz) >> 12);
                cz = cz < 0 ? 0 : cz > 0xFFFF ? 0xFFFF : cz;
                s_pdz[i] = cz;
                int32_t q = 0x1FFFF;
                if (cz * 2 > H) q = (int32_t)(((int64_t)H << 16) / (cz ? cz : 1));
                if (q > 0x1FFFF) q = 0x1FFFF;
                const int32_t ix = cx > 32767 ? 32767 : cx < -32768 ? -32768 : cx, iy = cy > 32767 ? 32767 : cy < -32768 ? -32768 : cy;
                int32_t sx = (int32_t)(((int64_t)OFX + (int64_t)ix * q) >> 16), sy = (int32_t)(((int64_t)OFY + (int64_t)iy * q) >> 16);
                if (g_ndsWide) sx = 160 + (sx - 160) * 5 / 6;
                s_pdx[i] = (int16_t)(sx > 1023 ? 1023 : sx < -1024 ? -1024 : sx);
                s_pdy[i] = (int16_t)(sy > 1023 ? 1023 : sy < -1024 ? -1024 : sy);
            }
            const struct SrCharFace *f = &m->faces[L->ffirst];
            for (unsigned k = 0; k < L->fcount && n < max; k++, f++) {
                const unsigned ix[4] = {f->v0, f->v1, f->v2, f->v3};
                const int quad = (f->flags & 1) != 0, nc = quad ? 4 : 3;
                int ok = 1;
                for (int c = 0; c < nc; c++)
                    if (ix[c] >= nv || ix[c] < L->vfirst || ix[c] >= L->vfirst + L->vcount || s_pdz[ix[c]] < 128) { ok = 0; break; }
                if (!ok) continue;
                if (!(f->flags & 4)) {
                    int32_t cr = podCross(s_pdx[ix[0]], s_pdy[ix[0]], s_pdx[ix[1]], s_pdy[ix[1]], s_pdx[ix[2]], s_pdy[ix[2]]);
                    if (mir) cr = -cr;
                    if (cr > 0) {
                        if ((f->flags & 3) != 3) continue;
                        int32_t c2 = podCross(s_pdx[ix[0]], s_pdy[ix[0]], s_pdx[ix[2]], s_pdy[ix[2]], s_pdx[ix[3]], s_pdy[ix[3]]);
                        if (mir) c2 = -c2;
                        if (c2 > 0) continue;
                    }
                }
                int x0 = s_pdx[ix[0]], x1 = x0, y0 = s_pdy[ix[0]], y1 = y0;
                for (int c = 1; c < nc; c++) {
                    const int px = s_pdx[ix[c]], py = s_pdy[ix[c]];
                    x0 = px < x0 ? px : x0, x1 = px > x1 ? px : x1, y0 = py < y0 ? py : y0, y1 = py > y1 ? py : y1;
                }
                if (x1 < 0 || y1 < 0 || x0 > 319 || y0 > 239) continue;
                struct NdsFrontFace *o = &out[n++];
                const int32_t sum = quad ? s_pdz[ix[0]] + s_pdz[ix[1]] + s_pdz[ix[2]] + s_pdz[ix[3]]
                                         : s_pdz[ix[0]] + s_pdz[ix[1]] + 2 * s_pdz[ix[2]];
                o->z = (uint16_t)((sum >> 7) > 65535 ? 65535 : (sum >> 7));
                o->quad = (uint8_t)quad, o->racer = 1;
                const unsigned pg = f->page & 1;
                o->tpage = pg ? (448 / 64) | (1 << 4) | (1 << 7) : (320 / 64) | (1 << 4) | (1 << 7);
                o->clut = (uint16_t)((pg ? 510u : 509u) << 6);
                const uint8_t fu[4] = {f->u0, f->u1, f->u2, f->u3}, ft[4] = {f->t0, f->t1, f->t2, f->t3};
                int umn = fu[0], umx = fu[0], tmn = ft[0], tmx = ft[0];
                for (int c = 1; c < nc; c++) {
                    if (fu[c] < umn) umn = fu[c];
                    if (fu[c] > umx) umx = fu[c];
                    if (ft[c] < tmn) tmn = ft[c];
                    if (ft[c] > tmx) tmx = ft[c];
                }
                for (int c = 0; c < nc; c++) {
                    o->x[c] = s_pdx[ix[c]], o->y[c] = s_pdy[ix[c]], o->rgb[c] = s_pdc[ix[c]];
                    o->u[c] = (uint16_t)(umx == umn ? umn * 16 + 8 : umn * 16 + 2 + ((fu[c] - umn) * ((umx + 1) * 16 - 2 - (umn * 16 + 2))) / (umx - umn));
                    o->v[c] = (uint16_t)(tmx == tmn ? tmn * 16 + 8 : tmn * 16 + 2 + ((ft[c] - tmn) * ((tmx + 1) * 16 - 2 - (tmn * 16 + 2))) / (tmx - tmn));
                }
            }
        }
    }
    return n;
}
