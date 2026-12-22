/*
 * The console's course pack reader (P07 WP1/WP3): pack_twin.c's logic on the console's stdio (the CD device) and the
 * course arena. The course pack is read whole into the arena and checked (sr_packCheck); the texture pack is
 * read before it through the same arena and checked, its texels uploaded to VRAM (P08), and only its ground key mask
 * (KEYM, 15 KiB) is kept; the course's sky pack likewise, keeping its colours for the renderer.
 */
#include <stdio.h>
#include <string.h>

#include "sr_pack.h"
#include "pack_core.h"
#include "game/sr_console.h"
#include "platform/debug_overlay.h"
#include "game/front.h"
#include "sonicr_types.h"

extern int g_timeOfDay, g_weatherType;

static const uint8_t *s_pack;
static uint32_t s_generation; /* course loads so far: the renderer binds again after each (draw_frame.cpp) */
static uint32_t s_keyMask[SR_KEYM_BYTES / 4];
static int s_keyValid;
static struct SrSkyStats s_sky;
static int s_tinted; /* sr_courseTint ran on this pack */
#ifdef SONICR_ORACLE
volatile uint32_t g_srTintLines;
#endif

static void stopWith(const char *what, const char *path, unsigned code)
{
    static char msg[96];
    snprintf(msg, sizeof(msg), "%s %s (%u)", what, path, code);
    sr_consoleStop(msg);
}

/* A pack read whole into the course arena and checked (sr_packCheck). */
static uint32_t readPack(const char *path, uint32_t kind, uint8_t *arena, uint32_t room)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) stopWith("no", path, SR_PK_ABSENT);
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (size <= 0 || (uint32_t)size > room) stopWith("course arena too small for", path, SR_PK_ROOM);
    if (fread(arena, 1, (size_t)size, fp) != (size_t)size) stopWith("read failed:", path, SR_PK_READ);
    fclose(fp);
    uint32_t st = sr_packCheck(arena, (uint32_t)size, kind);
    if (st != SR_PK_OK) stopWith("check failed:", path, st);
    return (uint32_t)size;
}

static void loadTextures(int course, uint8_t *arena, uint32_t room);

/* P12b WP0 (plan D42): the course's texture animations. The game moves the UVs of the faces it animates
 * (RegisterAnimPolygons / ApplyAnimationOffsets, kept out by D26); the console instead copies each step's frame
 * over the cell those faces sample (tools/ps1/srconv/texanim.py), VRAM to VRAM, when the descriptor's step
 * (g_animDescTable row, a[0], advanced by TickAnimation in the game's logic) changes. The tables come from the
 * texture pack (TANM / TANS) at the course load; the cells start with step 0's frame. Drawing only: nothing the
 * game reads changes. */
#define SR_TANM_MAX 16  /* texanim.py MAX_PIECES */
#define SR_TANS_MAX 160 /* texanim.py MAX_STEPS */
extern intptr_t g_animDescTable[];
static struct SrTexAnim s_anim[SR_TANM_MAX];
static struct SrTexAnimStep s_animStep[SR_TANS_MAX];
static uint8_t s_animLast[SR_TANM_MAX];
static unsigned s_animCount;

static void loadTexAnim(const uint8_t *pack, const char *path)
{
    uint32_t size, ssize;
    s_animCount = 0;
    const struct SrTexAnim *a = (const struct SrTexAnim *)sr_packSection(pack, SRPK_ID('T', 'A', 'N', 'M'), &size);
    const struct SrTexAnimStep *st = (const struct SrTexAnimStep *)sr_packSection(pack, SRPK_ID('T', 'A', 'N', 'S'), &ssize);
    if (!a) return;
    const unsigned n = size / sizeof(*a), ns = st ? ssize / sizeof(*st) : 0;
    if (n > SR_TANM_MAX || ns > SR_TANS_MAX) stopWith("texture animations over the table:", path, SR_PK_COUNTS);
    for (unsigned i = 0; i < n; i++)
        if (a[i].desc >= 12 || !a[i].steps || a[i].first + a[i].steps > ns)
            stopWith("bad texture animation:", path, SR_PK_COUNTS);
    memcpy(s_anim, a, n * sizeof(*a));
    memcpy(s_animStep, st, ns * sizeof(*st));
    memset(s_animLast, 0, sizeof(s_animLast)); /* the cells hold step 0's frame */
    s_animCount = n;
}

/* the front end's uploads reuse the course's VRAM: no copy until the next course load (game/front.c) */
void sr_courseTexAnimOff(void) { s_animCount = 0; }

unsigned sr_courseTexAnim(uint32_t *words, unsigned room)
{
    unsigned n = 0;
    for (unsigned i = 0; i < s_animCount; i++) {
        const struct SrTexAnim *a = &s_anim[i];
        const unsigned step = (unsigned)g_animDescTable[a->desc * 10];
        if (step == s_animLast[i] || step >= a->steps) continue;
        if (n + 4 > room) break; /* left for the next frame */
        const struct SrTexAnimStep *f = &s_animStep[a->first + step];
        words[n++] = 0x80000000u;                                   /* GP0(80h): VRAM to VRAM */
        words[n++] = (uint32_t)f->sy << 16 | f->sx;
        words[n++] = (uint32_t)a->dy << 16 | a->dx;
        words[n++] = (uint32_t)a->h << 16 | a->w;
        s_animLast[i] = (uint8_t)step;
    }
    return n;
}

/* P12c WP2 (plan D44): the ring doors. The game opens a door (CollectibleCollision: rings taken, collision swapped,
 * the item's activeFlag cleared) and AnimateTrackGeometry then rewrites the UVs of the door's faces on the course's
 * extra page: the four quadrants step to the open picture (pass 2, the group's counter 1..3), the ring sign blinks
 * (pass 1, g_animFrameCounter / 4). D26 keeps no face lists, so the console does it by switching each face's TexRef
 * index in the pack (PFAC / DFAC, read by the renderer at draw time) to the one the converter made for that step
 * (tools/ps1/srconv/doors.py; DOOR / DORF). It is written from the game's state every race frame, before the world
 * is drawn: a restart or a replay shows the doors closed again. Read-only on game state. */
#define SR_DOOR_FACES 256 /* doors.py MAX_FACES */
extern void *g_itemStateTable;
extern int g_stateBlock92528C[];
extern int g_menuAnimY;
extern int g_animFrameCounter;
static const struct SrDoorGroup *s_doorGroup;
static const struct SrDoorFace *s_doorFace;
static unsigned s_doorGroups;
static struct SrStripFace *s_doorPfac;
static struct SrDecoFace *s_doorDfac;
#ifdef SONICR_ORACLE
/* test build: [0] groups opened (bit per group), [1] race frames with a door open, [2] face TexRefs written with an
 * opening step or a blink phase (summed over the frames), [3] the door faces of the course */
volatile uint32_t g_srDoor[4];
#endif

static int *doorState(unsigned k)
{
    switch (k) { /* doors.py STATES */
    case 0: return &g_stateBlock92528C[15]; /* g_animStateC8 */
    case 1: return &g_stateBlock92528C[17]; /* g_animStateD0 */
    case 2: return &g_stateBlock92528C[21]; /* g_animStateE0 */
    case 3: return &g_stateBlock92528C[22]; /* g_animStateE4 */
    default: return &g_menuAnimY;
    }
}

static void loadDoors(uint8_t *pack, const char *path)
{
    uint32_t gs = 0, fs = 0, ps = 0, ds = 0, ts = 0;
    s_doorGroups = 0;
    const struct SrDoorGroup *g = (const struct SrDoorGroup *)sr_packSection(pack, SRPK_ID('D', 'O', 'O', 'R'), &gs);
    const struct SrDoorFace *f = (const struct SrDoorFace *)sr_packSection(pack, SRPK_ID('D', 'O', 'R', 'F'), &fs);
    if (!g || !f) return;
    s_doorPfac = (struct SrStripFace *)sr_packSection(pack, SRPK_ID('P', 'F', 'A', 'C'), &ps);
    s_doorDfac = (struct SrDecoFace *)sr_packSection(pack, SRPK_ID('D', 'F', 'A', 'C'), &ds);
    sr_packSection(pack, SRPK_ID('T', 'R', 'E', 'F'), &ts);
    const unsigned ng = gs / sizeof(*g), nf = fs / sizeof(*f);
    const unsigned np = ps / sizeof(*s_doorPfac), nd = ds / sizeof(*s_doorDfac), nt = ts / sizeof(struct SrTexRef);
    if (nf > SR_DOOR_FACES) stopWith("ring doors over the table:", path, SR_PK_COUNTS);
    for (unsigned i = 0; i < ng; i++)
        if (g[i].first + g[i].count > nf || g[i].item >= 8 || g[i].state > 4) stopWith("bad door group:", path, SR_PK_COUNTS);
    for (unsigned i = 0; i < nf; i++)
        if (f[i].face >= (f[i].deco ? nd : np) || f[i].t0 >= nt || f[i].t1 >= nt || f[i].t2 >= nt || f[i].t3 >= nt)
            stopWith("bad door face:", path, SR_PK_COUNTS);
    s_doorGroup = g;
    s_doorFace = f;
    s_doorGroups = ng;
#ifdef SONICR_ORACLE
    g_srDoor[3] = nf;
#endif
}

#ifdef SONICR_NDS
/* the DS bakes display lists of the parts / decorations: the ones holding a door's faces must not be (world_nds.c) */
unsigned sr_courseDoorList(const struct SrDoorGroup **g, const struct SrDoorFace **f)
{
    *g = s_doorGroup, *f = s_doorFace;
    return s_doorGroups;
}
#endif

void sr_courseDoors(void)
{
#ifdef SONICR_ORACLE
    unsigned open = 0;
#endif
    for (unsigned i = 0; i < s_doorGroups; i++) {
        const struct SrDoorGroup *g = &s_doorGroup[i];
        /* AnimateTrackGeometry: the item's activeFlag (g_itemStateTable + group * 12 + 8) != 0 = closed */
        const int closed = *(const short *)((const char *)g_itemStateTable + g->item * 12 + 8) != 0;
        int step = *doorState(g->state);
        step = step < 0 ? 0 : step > 3 ? 3 : step;
        const unsigned phase = ((unsigned)g_animFrameCounter >> 2) & 1;
#ifdef SONICR_ORACLE
        if (!closed) {
            open = 1;
            g_srDoor[0] = g_srDoor[0] | 1u << i;
        }
#endif
        for (unsigned k = 0; k < g->count; k++) {
            const struct SrDoorFace *f = &s_doorFace[g->first + k];
            uint16_t t = f->t0;
            if (!closed) {
                if (f->kind) t = phase ? f->t2 : f->t1;  /* the sign: pass 1 */
                else if (step) t = (&f->t0)[step];       /* a quadrant: pass 2's step */
            }
#ifdef SONICR_ORACLE
            if (t != f->t0) g_srDoor[2] = g_srDoor[2] + 1;
#endif
            if (f->deco) s_doorDfac[f->face].tref = t;
            else s_doorPfac[f->face].tref = t;
        }
    }
#ifdef SONICR_ORACLE
    g_srDoor[1] = g_srDoor[1] + open;
#endif
}

const uint8_t *sr_courseLoad(int course)
{
    char path[16];
    uint32_t room = 0;
    sr_frontRaceLoad(); /* P11: the race's pages follow (game/front.c) */
    uint8_t *arena = sr_consoleCourseArena(&room);
    s_pack = NULL;
    /* P08: the texture and sky packs first, through the same arena, into VRAM (loadTextures); then the course */
    s_doorGroups = 0;
    SR_DBG(sr_dbgVramScene()); /* P12e: the debug overlay's VRAM map: a new scene */
    loadTextures(course, arena, room);
    snprintf(path, sizeof(path), "CRS%d.PAK", course);
    readPack(path, SRPK_KIND_COURSE, arena, room);
    loadDoors(arena, path);
    s_pack = arena;
    s_tinted = 0;
    s_generation++;
    return s_pack;
}

/* One 15-bit colour (the file's byte >> 3 per channel, srconv rgb15) through TintTrackGourauds: the game stores a
 * byte b as b * 0x2000 + 0x1000 and adds s * 0x2000 + 0x1000, i.e. b + s + 1, clamped to 0..255 (ClampColor13). The
 * PC then draws texel + colour - 1/2 (ADD_SIGNED); the GPU modulates, texel x colour / 128, so the result is the GPU
 * colour itself: 128 = the texel as it is in both (look.md), up to 2x. Stored as that colour >> 3 (the world expands
 * << 3). */
static uint16_t tintColour(uint16_t w, const int *add)
{
    uint16_t out = 0;
    for (int k = 0; k < 3; k++) {
        int b = (int)((w >> (5 * k)) & 31) * 8 + 4 + add[k]; /* the byte the pack kept, mid-step */
        b = b < 0 ? 0 : b > 255 ? 255 : b;
        out |= (uint16_t)(b >> 3) << (5 * k);
    }
    return out;
}

/* P12 (plan D41): a colour the converter baked for the GPU (pack INFO flags bit 1, tools/ps1/srconv/txm.py). The PC
 * draws texel + c - 128 (ADD_SIGNED), the GPU texel x g / 128, so P09's g = c was exact only for a mid-grey texel
 * (Radical City's dark pages came out grey). The converter stores, per vertex, the g whose modulate best matches the
 * PC's add over the texels of that vertex's own faces, for the clear-weather add (0x1D + 1). Here the weather's
 * shift of the add moves it through the part's or decoration's T (TXMT), and on the snow textures it scales by
 * T(normal) / T(snow): g = 128 + ((g0 - 128) + (add - 30) x 128 / Tn) x Tn / Ts. */
struct TxmMap {
    int shift[3];    /* (add - 30) x 128 / T(normal) */
    int32_t ratio[3]; /* T(normal) / T(snow), 16.16; 1.0 off snow */
};

static void txmMap(const uint8_t *normal, const uint8_t *snowT, unsigned i, const int *add, struct TxmMap *m)
{
    for (int k = 0; k < 3; k++) {
        int tn = normal[i * 3 + k], ts = snowT ? snowT[i * 3 + k] : 0;
        tn = tn < 16 ? 16 : tn;
        ts = ts < 16 ? 16 : ts;
        m->shift[k] = (add[k] - (0x1D + 1)) * 128 / tn;
        m->ratio[k] = snowT ? (int32_t)(((uint32_t)tn << 16) / (uint32_t)ts) : 0x10000;
    }
}

static uint16_t tintBaked(uint16_t w, const struct TxmMap *m)
{
    uint16_t out = 0;
    for (int k = 0; k < 3; k++) {
        int v = (int)((w >> (5 * k)) & 31) * 8 + 4 - 128 + m->shift[k];
        v = (int)((v * m->ratio[k]) >> 16); /* |v| < 512, ratio < 16 x 65536: inside 32 bits */
        int g = 128 + v;
        g = g < 0 ? 0 : g > 255 ? 255 : g;
        out |= (uint16_t)(g >> 3) << (5 * k);
    }
    return out;
}

/* P09 WP1: the game's TintTrackGourauds (model_load.c) on the course pack, once per load: every track and decoration
 * vertex colour and every strip face's flat colour. The ground grid is not a gouraud model (the PC draws it with
 * MODULATE in 0xE0: texel x 0.88), so its colour becomes the GPU's 112 in the same << 3 expansion. */
/* P11: the add the last course tint used per channel (the results' decoration takes it: front.c resultsLoad) */
static int s_tintRGB[3] = {0x80, 0x80, 0x80};
void sr_courseTintAdd(int add[3])
{
    const int r = s_tintRGB[0], g = s_tintRGB[1], b = s_tintRGB[2];
    for (int k = 0; k < 3; k++) add[k] = ((r | g | b) ? (s_tintRGB[k] - 0x80) / 8 : 0) + 0x1D + 1;
}

void sr_courseTint(int tintR, int tintG, int tintB)
{
    if (!s_pack) {
        sr_frontSceneTint(tintR, tintG, tintB); /* P11: the menu scene (OPTION3 / TITLES3) instead of a course */
        return;
    }
    if (s_tinted) return;
    s_tinted = 1;
    s_tintRGB[0] = tintR, s_tintRGB[1] = tintG, s_tintRGB[2] = tintB;
#ifdef SONICR_ORACLE
    const uint16_t h0 = *(volatile uint16_t *)0xBF801110; /* root counter 1: horizontal blanks (psyqo's mode) */
#endif
    const int t[3] = {tintR, tintG, tintB};
    int add[3];
    for (int k = 0; k < 3; k++) add[k] = ((tintR | tintG | tintB) ? (t[k] - 0x80) / 8 : 0) + 0x1D + 1;
    uint32_t n = 0, nv = 0, nt = 0;
    /* P12 (D41): colours baked for the GPU, when the pack has them (Radiant Emerald's are the renderer's own) */
    const struct SrCourseInfo *info = (const struct SrCourseInfo *)sr_courseSection(SR_SEC('I', 'N', 'F', 'O'), &n);
    const uint8_t *txt = sr_courseSection(SR_SEC('T', 'X', 'M', 'T'), &nt);
    const uint8_t *normal = NULL, *snowT = NULL;
    if (info && (info->flags & 3) == 2 && txt && nt >= 4) {
        const uint32_t entries = (uint32_t)txt[0] | (uint32_t)txt[1] << 8;
        if (entries && nt >= 4 + entries * 3u) normal = txt + 4;
        if (normal && g_weatherType == WEATHER_SNOW && nt >= 4 + entries * 6u) snowT = normal + entries * 3u;
    }
    struct TxmMap m;
    struct SrVertex *v = (struct SrVertex *)sr_courseSection(SR_SEC('P', 'V', 'T', 'X'), &nv);
    const struct SrPart *pp = (const struct SrPart *)sr_courseSection(SR_SEC('P', 'A', 'R', 'T'), &n);
    if (normal && v && pp) {
        struct TxmMap mb; /* a part's second entry: its vertices with bit 15 (the rails beside the road, say) */
        for (uint32_t p = 0; p < info->nparts; p++) {
            txmMap(normal, snowT, pp[p].txm & 0xFF, add, &m);
            txmMap(normal, snowT, pp[p].txm >> 8, add, &mb);
            for (uint32_t i = pp[p].vfirst; i < (uint32_t)pp[p].vfirst + pp[p].vcount && i < nv / sizeof(*v); i++)
                v[i].rgb = tintBaked(v[i].rgb, v[i].rgb & 0x8000 ? &mb : &m);
        }
    } else {
        for (uint32_t i = 0; v && i < nv / sizeof(*v); i++) v[i].rgb = tintColour(v[i].rgb, add);
    }
    v = (struct SrVertex *)sr_courseSection(SR_SEC('D', 'V', 'T', 'X'), &nv);
    const struct SrDeco *dd = (const struct SrDeco *)sr_courseSection(SR_SEC('D', 'E', 'C', 'O'), &n);
    if (normal && v && dd) {
        for (uint32_t d = 0; d < info->ndecs; d++) {
            txmMap(normal, snowT, dd[d].flags >> 8, add, &m);
            for (uint32_t i = dd[d].vfirst; i < (uint32_t)dd[d].vfirst + dd[d].vcount && i < nv / sizeof(*v); i++)
                v[i].rgb = tintBaked(v[i].rgb, &m);
        }
    } else {
        for (uint32_t i = 0; v && i < nv / sizeof(*v); i++) v[i].rgb = tintColour(v[i].rgb, add);
    }
    struct SrStripFace *f = (struct SrStripFace *)sr_courseSection(SR_SEC('P', 'F', 'A', 'C'), &n);
    for (uint32_t i = 0; f && i < n / sizeof(*f); i++) {
        if (!(f[i].flags & 0x80)) continue;
        if (normal) {
            txmMap(normal, snowT, f[i].txm, add, &m);
            f[i].flat = tintBaked(f[i].flat, &m);
        } else {
            f[i].flat = tintColour(f[i].flat, add);
        }
    }
    struct SrGridInfo *g = (struct SrGridInfo *)sr_courseSection(SR_SEC('G', 'R', 'I', 'D'), &n);
    if (g && n >= sizeof(*g)) g->rgb = (uint16_t)(14u | 14u << 5 | 14u << 10);
#ifdef SONICR_ORACLE
    g_srTintLines = (uint16_t)(*(volatile uint16_t *)0xBF801110 - h0); /* gametest: the pass's cost, scanlines */
#endif
}

/* P11: the front end takes the course arena between races (game/front.c); the next race loads its course again */
void sr_courseDrop(void)
{
    s_pack = NULL;
    s_doorGroups = 0; /* P12c: the door tables were in the pack */
    s_generation++;
}

const uint8_t *sr_coursePack(uint32_t *generation)
{
    if (generation) *generation = s_generation;
    return s_pack;
}

const uint8_t *sr_courseSection(uint32_t id, uint32_t *size)
{
    if (!s_pack) {
        if (size) *size = 0;
        return NULL;
    }
    return sr_packSection(s_pack, id, size);
}



/* P08: the course's texture pack and sky into VRAM. Each pack is read whole into the course arena (the course pack
 * comes after), checked, and its rectangles uploaded once the read is over: a GPU upload never overlaps a CD read
 * (one large read per pack, and the GPU and CD transfers never interleave). The ground key mask (KEYM, 15 KiB) and the sky's colours stay; the rest of the arena is reused. */
static void uploadRect(const uint8_t *pack, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t offset)
{
    sr_consoleVramUpload(pack + offset, (int)x, (int)y, (int)w, (int)h);
}

void sr_courseKeyLoad(int course, int snow)
{
    (void)course; (void)snow; /* done by sr_courseLoad (loadTextures), before the course pack */
}

/* P08: the shared sets (racer pages, srconv chars) once: no course page or CLUT overlaps them (tex.py). P11: the
 * front end's pages and menu scene overwrite ICON00 and MISC00 / MISC01 (docs/ps1/ui-layout.md): then again. */
static int s_shared;
void sr_courseSharedLost(void)
{
    s_shared = 0;
    SR_DBG(sr_dbgVramSharedLost());
}
extern int g_srUiLang; /* P11 WP6: game/front.c */

static void loadTextures(int course, uint8_t *arena, uint32_t room)
{
    char path[16];
    uint32_t size;
    s_keyValid = 0;
    if (!s_shared) {
        SR_DBG(sr_dbgVramShared(1));
        readPack("CHR/SHR.PAK", SRPK_KIND_TEX, arena, room);
        const struct SrTexInfo *si = (const struct SrTexInfo *)sr_packSection(arena, SRPK_ID('I', 'N', 'F', 'O'), &size);
        const struct SrRect *sr = (const struct SrRect *)sr_packSection(arena, SRPK_ID('R', 'E', 'C', 'T'), &size);
        if (!si || !sr) stopWith("no rectangles:", "CHR/SHR.PAK", SR_PK_COUNTS);
        for (unsigned i = 0; i < si->nrects; i++) uploadRect(arena, sr[i].x, sr[i].y, sr[i].w, sr[i].h, sr[i].offset);
        if (g_srUiLang) { /* P11 WP6: the race's ICON00 (banners, placings, pause box) in the language: ICN<n>.PAK */
            snprintf(path, sizeof(path), "CHR/ICN%d.PAK", g_srUiLang);
            readPack(path, SRPK_KIND_TEX, arena, room);
            si = (const struct SrTexInfo *)sr_packSection(arena, SRPK_ID('I', 'N', 'F', 'O'), &size);
            sr = (const struct SrRect *)sr_packSection(arena, SRPK_ID('R', 'E', 'C', 'T'), &size);
            if (!si || !sr) stopWith("no rectangles:", path, SR_PK_COUNTS);
            for (unsigned i = 0; i < si->nrects; i++) uploadRect(arena, sr[i].x, sr[i].y, sr[i].w, sr[i].h, sr[i].offset);
        }
        s_shared = 1;
        SR_DBG(sr_dbgVramShared(0));
        sr_frontPlayersInVram();
    }
    snprintf(path, sizeof(path), "TEX%d%c.PAK", course, course != 5 && g_weatherType == WEATHER_SNOW ? 'S' : 'N');
    readPack(path, SRPK_KIND_TEX, arena, room);
    const struct SrTexInfo *info = (const struct SrTexInfo *)sr_packSection(arena, SRPK_ID('I', 'N', 'F', 'O'), &size);
    const struct SrRect *r = (const struct SrRect *)sr_packSection(arena, SRPK_ID('R', 'E', 'C', 'T'), &size);
    if (!info || !r) stopWith("no rectangles:", path, SR_PK_COUNTS);
    for (unsigned i = 0; i < info->nrects; i++) uploadRect(arena, r[i].x, r[i].y, r[i].w, r[i].h, r[i].offset);
    loadTexAnim(arena, path);
    const uint8_t *key = sr_packSection(arena, SRPK_ID('K', 'E', 'Y', 'M'), &size);
    if (course != 5) { /* Radiant Emerald: no ground tiles, no key mask */
        if (!key || size != SR_KEYM_BYTES) stopWith("no ground key mask:", path, SR_PK_COUNTS);
        memcpy(s_keyMask, key, SR_KEYM_BYTES);
        s_keyValid = 1;
    }
    /* the sky the game's PickParallaxPath picks (track_per_level.c): day, night, or the sunrise / sunset image */
    memset(&s_sky, 0, sizeof(s_sky));
    const char tod = course == 5 ? 'D' : g_timeOfDay == TOD_DAY ? 'D' : g_timeOfDay == TOD_NIGHT ? 'N' : 'X';
    const char wx = course == 5 ? 'C' : g_weatherType == WEATHER_RAIN ? 'R' : g_weatherType == WEATHER_SNOW ? 'S' : 'C';
    snprintf(path, sizeof(path), "SKY/SKY%d%c%c.PAK", course, tod, wx);
    readPack(path, SRPK_KIND_SKY, arena, room);
    const struct SrSkyInfo *sk = (const struct SrSkyInfo *)sr_packSection(arena, SRPK_ID('I', 'N', 'F', 'O'), &size);
    const uint8_t *pix = sr_packSection(arena, SRPK_ID('P', 'I', 'X', 'L'), &size);
    if (!sk || !pix || size < 65536 + 512) stopWith("bad sky:", path, SR_PK_COUNTS);
    sr_consoleVramUpload(pix, sk->x, sk->y, 128, 256);
    sr_consoleVramUpload(pix + 65536, sk->clut_x, sk->clut_y, 256, 1);
    s_sky.x = sk->x, s_sky.y = sk->y, s_sky.clut_x = sk->clut_x, s_sky.clut_y = sk->clut_y;
    s_sky.texel0 = pix[0];
    memcpy(s_sky.clut, pix + 65536, 512);
    for (uint32_t t = 0; t < 65536; t += 4) s_sky.hist[pix[t]]++;
    s_sky.valid = 1;
}

const struct SrSkyStats *sr_courseSky(void) { return s_sky.valid ? &s_sky : NULL; }

const uint32_t *sr_courseKeyMask(void) { return s_keyValid ? s_keyMask : NULL; }

void sr_poolOverflow(const char *pool, int need, int capacity)
{
    static char msg[96];
    snprintf(msg, sizeof(msg), "store full: %s %d > %d", pool, need, capacity);
    sr_consoleStop(msg);
}

#if SR_DEBUG_OVERLAY
/* P12e: the course pack's bytes in the arena (its header's size), 0 while none is loaded */
uint32_t sr_dbgCourseBytes(void) { return s_pack ? ((const struct SrPackHeader *)s_pack)->size : 0; }
#endif
