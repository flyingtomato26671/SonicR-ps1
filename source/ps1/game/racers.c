/*
 * P08 WP3: the racers on the console — their packs (srconv chars) and, each frame, what the game's
 * RenderAllCharacterModels / RenderCharacterD3D (source/sdl/src/render_character_d3d.c) compute in integers before
 * the vertex loop: which racers are drawn, the culls, the body and bone matrices composed with the view, the limb
 * translations and the lighting row. render/racers.cpp turns that into GTE transforms and primitives.
 *
 * Loading runs on the game's fiber (sr_racersLoad, from the console's RenderHUD stand-in), once the race's racer set
 * is final (the ghost changes player 1's model after the course load): every model a player shows, one pack each,
 * read whole into one heap block, checked, and its lighting tinted as TintCharacterGouraudTables does with the
 * course's weather (model_load.c). Nothing here writes what the game reads.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pack_core.h"
#include "game/racers.h"
#include "game/sr_console.h"
#include "audio/sr_sound.h"
#include "sonicr_types.h"
#include "sonicr_globals.h"
#include "player_struct.h"
#include "srbuild.h"

#if SR_TEST || SR_PERF
/* D63 (ps1_perf.sh SR_LOOK fields 6 / 7): the middle racer tier's distance (lodDist units, 0 = kLodMid) and its cut
 * (limbs of fewer faces skipped, 0 = kLodMidCut); a cut over 24 also raises the far tier's */
volatile uint32_t g_srRacerMid, g_srRacerMidCut;
#endif

extern int g_raceOrder[];
extern int g_ghostToggle;
extern int g_lightingPhaseGlobal;
extern int g_weatherR, g_weatherG, g_weatherB;

static uint8_t *s_block;
int g_srPodiumRoster; /* P12b WP2: set by screen_charsel.c around its podium (SONICR_PS1_CONSOLE) */
static struct SrRacerModel s_model[SR_RACER_MODELS];
static int s_setKey = -1;
static uint32_t s_setGen;
/* P12c WP1: the block holds character select's roster (menuSet's read), not a set an earlier screen or race left */
static int s_roster;
static uint32_t s_blockBytes;

static void stopWith(const char *what, int c, unsigned code)
{
    static char msg[96];
    snprintf(msg, sizeof(msg), "racers: %s CHR%d (%u)", what, c, code); /* the pack of racer c (CHR or CHM) */
    sr_consoleStop(msg);
}

static int drawnCount(void) { return g_numPlayers < 0 ? 0 : g_numPlayers > SR_RACERS ? SR_RACERS : g_numPlayers; }

/* TintCharacterGouraudTables (model_load.c) on the 15-bit table: byte + scaled + 1 (the table's and the tint's two
 * 0x1000 halves), clamped, as the game's ClampColor13 / >> 13 leave it. */
static void tint(uint16_t *t, uint32_t n, int wr, int wg, int wb)
{
    /* (0, 0, 0) scales to 0 (the game still adds 0x1D) */
    const int z = wr == 0 && wg == 0 && wb == 0;
    const int add[3] = {(z ? 0 : wr / 8 - 0x10) + 0x1D + 1, (z ? 0 : wg / 8 - 0x10) + 0x1D + 1,
                        (z ? 0 : wb / 8 - 0x10) + 0x1D + 1};
    for (uint32_t i = 0; i < n; i++) {
        uint32_t w = t[i], out = 0;
        for (int ch = 0; ch < 3; ch++) {
            int c5 = (int)(w >> (5 * ch)) & 31;
            int b = (c5 << 3 | c5 >> 2) + add[ch];
            b = b < 0 ? 0 : b > 255 ? 255 : b;
            out |= (uint32_t)(b >> 3) << (5 * ch);
        }
        t[i] = (uint16_t)out;
    }
}

/* The bytes of a racer pack the console keeps (INFO usedw: up to the end of the last section), from its first 256
 * bytes and its file size */
static uint32_t usedOf(const uint8_t *head, uint32_t n, int c)
{
    uint32_t s = 0;
    const struct SrCharInfo *info = (const struct SrCharInfo *)sr_packSection(head, SRPK_ID('I', 'N', 'F', 'O'), &s);
    if (!info || s != sizeof(*info) || (const uint8_t *)(info + 1) > head + 256 || n == 0 || 4u * info->usedw > n ||
        4u * info->usedw < 256)
        stopWith("bad header:", c, SR_PK_TABLE);
    return 4u * info->usedw;
}

/* P13 WP1: character select's roster comes from the menu packs CHM<n>.PAK (lighting row 0, its two poses: srconv
 * chars.py menu_frames), the other screens and the race from the full CHR<n>.PAK */
static void packPath(char *path, unsigned n, int c, int menu) { snprintf(path, n, menu ? "CHR/CHM%d.PAK" : "CHR/CHR%d.PAK", c); }

static uint32_t fileBytes(int c, int menu)
{
    char path[20];
    packPath(path, sizeof(path), c, menu);
    FILE *fp = fopen(path, "rb");
    if (!fp) stopWith("no", c, SR_PK_ABSENT);
    fseek(fp, 0, SEEK_END);
    const long n = ftell(fp);
    fclose(fp);
    return n > 0 ? (uint32_t)n : 0;
}

/* A racer pack's file size and the bytes the console keeps */
static uint32_t packSizes(int c, uint32_t *used)
{
    char path[20];
    uint8_t head[256];
    snprintf(path, sizeof(path), "CHR/CHR%d.PAK", c);
    FILE *fp = fopen(path, "rb");
    if (!fp) stopWith("no", c, SR_PK_ABSENT);
    if (fread(head, 1, sizeof(head), fp) != sizeof(head)) stopWith("read failed:", c, SR_PK_READ);
    fseek(fp, 0, SEEK_END);
    const long n = ftell(fp);
    fclose(fp);
    *used = usedOf(head, n > 0 ? (uint32_t)n : 0, c);
    return (uint32_t)n;
}

#ifdef SONICR_NDS
extern void ndsRacerListsFree(void);
#endif
static void racersRead(int key);

void sr_racersLoad(void)
{
    uint32_t gen = 0;
    sr_coursePack(&gen);
    const int n = drawnCount();
    int key = 0;
    for (int i = 0; i < n; i++) {
        const int c = g_playerBase[i]._unk_0x1E0;
        if (c >= 0 && c < SR_RACER_MODELS) key |= 1 << c;
    }
    if (key == s_setKey && gen == s_setGen) return;
    s_setKey = key;
    s_setGen = gen;
    /* P10: a new set loads at race setup, after the DC port's brackets: the music is held while it reads
     * (audio/cdda.cpp), keeping a hold an outer load already has */
    const int held = sr_cdaHoldPush();
    racersRead(key);
    sr_cdaHoldPop(held);
}

#ifdef SONICR_ORACLE
/* P12b WP2 (gametest): the block's reads: count, bytes, vertical blanks in all, the longest; then the menu's
 * (sr_racersMenuModel) count, bytes, vertical blanks */
volatile uint32_t g_srRacerReads[10];
/* P12c WP1: [8] character select reads made after the screen showed a racer (a move that loaded: the gate is 0),
 * [9] the longest of its opening reads, vertical blanks; s_selShown = the screen has shown a racer since it opened */
static int s_selShown;
uint32_t sr_consoleLiveFrames(void);
#endif
static void racersReadTimed(int key, int menu, int whole);
static void racersRead(int key) { racersReadTimed(key, 0, 0); }

static void racersReadOnce(int key, int whole);
/* whole = the roster read (menu packs, read whole) */
static void racersReadTimed(int key, int menu, int whole)
{
#ifdef SONICR_ORACLE
    const uint32_t t0 = sr_consoleLiveFrames();
#endif
    racersReadOnce(key, whole);
#ifdef SONICR_ORACLE
    const uint32_t t = sr_consoleLiveFrames() - t0;
    g_srRacerReads[0] = g_srRacerReads[0] + 1;
    g_srRacerReads[1] = g_srRacerReads[1] + s_blockBytes;
    g_srRacerReads[2] = g_srRacerReads[2] + t;
    if (t > g_srRacerReads[3]) g_srRacerReads[3] = t;
    if (menu) {
        g_srRacerReads[4] = g_srRacerReads[4] + 1;
        g_srRacerReads[5] = g_srRacerReads[5] + s_blockBytes;
        g_srRacerReads[6] = g_srRacerReads[6] + t;
        if (t > g_srRacerReads[7]) g_srRacerReads[7] = t;
    }
#else
    (void)menu;
#endif
}

/* whole (P12b WP2, the menus): each pack read whole, in disc order (mkdisc.sh puts CHR0..CHR9 one after another), with
 * no header read first (a seek each); the block is sized by the files and trimmed in place to the bytes kept. The
 * race's set keeps the exact size (its heap peak is the D31 reserve). */
static void racersReadOnce(int key, int whole)
{
    s_roster = 0;
    free(s_block);
    s_block = NULL;
    s_blockBytes = 0;
    memset(s_model, 0, sizeof(s_model));
#ifdef SONICR_NDS
    ndsRacerListsFree();
#endif
    uint32_t size[SR_RACER_MODELS], used[SR_RACER_MODELS], total = 0;
    for (int c = 0; c < SR_RACER_MODELS; c++) {
        if (!(key >> c & 1)) continue;
        if (whole) {
            size[c] = fileBytes(c, 1);
            total += size[c];
        } else {
            size[c] = packSizes(c, &used[c]);
            total += used[c];
        }
    }
    if (!total) return;
    s_block = (uint8_t *)malloc(total);
    if (!s_block) stopWith("no heap for the racer packs, set", key, total);
    s_blockBytes = total;
    uint8_t *at = s_block;
    char path[20];
    for (int c = 0; c < SR_RACER_MODELS; c++) {
        if (!(key >> c & 1)) continue;
        packPath(path, sizeof(path), c, whole);
        FILE *fp = fopen(path, "rb");
        const uint32_t want = whole ? size[c] : used[c];
        if (!fp || fread(at, 1, want, fp) != want) stopWith("read failed:", c, SR_PK_READ);
        fclose(fp);

        if (whole) used[c] = usedOf(at, size[c], c);
        uint32_t st = sr_packCheckRead(at, used[c], size[c], SRPK_KIND_CHAR);
        if (st != SR_PK_OK) stopWith("check failed:", c, st);
        struct SrRacerModel *m = &s_model[c];
        uint32_t s;
        m->info = (const struct SrCharInfo *)sr_packSection(at, SRPK_ID('I', 'N', 'F', 'O'), &s);
        m->limbs = (const struct SrCharLimb *)sr_packSection(at, SRPK_ID('L', 'I', 'M', 'B'), &s);
        m->verts = (const struct SrCharVertex *)sr_packSection(at, SRPK_ID('C', 'V', 'T', 'X'), &s);
        m->faces = (const struct SrCharFace *)sr_packSection(at, SRPK_ID('C', 'F', 'A', 'C'), &s);
        m->light = (uint16_t *)sr_packSection(at, SRPK_ID('L', 'G', 'H', 'T'), &s);
        m->frames = sr_packSection(at, SRPK_ID('F', 'R', 'A', 'M'), &s);
        if (m->info->flags & 2) { /* a menu pack (P13 WP1) */
            m->fmap = (const uint16_t *)sr_packSection(at, SRPK_ID('F', 'M', 'A', 'P'), &s);
            m->nfmap = m->fmap ? s / 2u : 0;
            if (!m->fmap || !whole) stopWith("menu pack out of place:", c, SR_PK_TABLE);
        }
        /* Radiant Emerald tints with (0, 0, 0): the same + 0x1D (track_per_level.c LoadTrackData) */
        tint(m->light, (uint32_t)m->info->nverts * (m->fmap ? 1u : 32u), g_trackId == 5 ? 0 : g_weatherR, g_trackId == 5 ? 0 : g_weatherG,
             g_trackId == 5 ? 0 : g_weatherB);
        at += used[c];
    }
    if (whole) { /* the padding past each pack's kept bytes is gone: trim the tail (nugget shrinks in place) */
        const uint32_t keep = (uint32_t)(at - s_block);
        if (realloc(s_block, keep) != s_block) stopWith("racer block moved, set", key, keep);
        s_blockBytes = keep;
    }
}

uint32_t sr_racersBytes(void) { return s_block ? s_blockBytes : 0; }

/* P11: a race is about to load: a block the menus read (character select, results) goes, so the race's set is read
 * into a heap with no hole behind it (a menu block left in place fragmented it: course 4's set, 247,784 bytes, then
 * found no room) */
void sr_racersDropMenu(void)
{
    if (s_setKey != -2) return;
    sr_frontRacersMoving();
    free(s_block);
    s_block = NULL;
    s_blockBytes = 0;
    memset(s_model, 0, sizeof(s_model));
    s_setKey = -1;
    s_roster = 0;
#ifdef SONICR_ORACLE
    s_selShown = 0;
#endif
}

/* P11: a racer shown in the menus (RenderCharacterOnPodium: character select, results). Packs already in the block
 * (the last race's set, or one loaded here) are used as they are; else the block is read again with `keep` (the
 * models this menu frame already uses) and c. The race's own set is read again at its setup (s_setKey invalid). */
const struct SrRacerModel *sr_racersModel(int c)
{
    return c >= 0 && c < SR_RACER_MODELS && s_model[c].info ? &s_model[c] : NULL;
}

/* P12b WP2: the heap a menu read leaves for the rest of the front end (its other allocations; measured over the menu
 * logs: docs/ps1/p12b-report.md) */
#define SR_MENU_SPARE (64u * 1024u)


/* whether `bytes` and the spare fit the heap now (the block is freed first) */
static int heapFits(uint32_t bytes)
{
    void *p = malloc(bytes + SR_MENU_SPARE);
    if (!p) return 0;
    free(p);
    return 1;
}

/* a racer character select can show: the cursor stops on unlocked ones (g_charUnlockTable 2, slots 0-8,
 * screen_charsel.c), Super Sonic (9) once every racer is unlocked (CharSelSuperSonicToggle) */
static int selectable(int n) { return n == 9 ? g_allCharsUnlocked == 2 : g_charUnlockTable[n] == 2; }

/* P12b WP2: the set a menu reads when a racer is missing: the ones this frame shows (`want`) and every racer it can
 * show (selectable) the heap holds with SR_MENU_SPARE left, nearest to c first, so moving the
 * cursor reads nothing (P11 read the block again at each move: about 1 s each on the progress disc) */
static int menuSet(int c, int want)
{
    free(s_block); /* the podiums no longer point into it (sr_frontRacersMoving) */
    s_block = NULL;
    s_blockBytes = 0;
    memset(s_model, 0, sizeof(s_model));
    uint32_t total = 0;
    for (int n = 0; n < SR_RACER_MODELS; n++)
        if (want >> n & 1) total += fileBytes(n, 1);
    for (int d = 1; d < SR_RACER_MODELS; d++)
        for (int k = 0; k < 2; k++) {
            const int n = k ? c + d : c - d;
            if (n < 0 || n >= SR_RACER_MODELS || (want >> n & 1) || !selectable(n)) continue;
            const uint32_t b = fileBytes(n, 1);
            if (!heapFits(total + b)) continue;
            want |= 1 << n;
            total += b;
        }
    return want;
}

const struct SrRacerModel *sr_racersMenuModel(int c, int keep, int all)
{
    if (c < 0 || c >= SR_RACER_MODELS) return NULL;
    /* character select reads its roster even when c is already here (an earlier screen or the last race left it):
     * else the first move to a racer not in that block read the roster, a load the player saw (P12c WP1) */
#ifdef SONICR_ORACLE
    if (!all) s_selShown = 0;
#endif
    /* the roster's menu packs serve character select only: another screen reads the full pack (P13 WP1) */
    if (s_model[c].info && (all ? s_roster : !s_model[c].fmap)) {
#ifdef SONICR_ORACLE
        s_selShown |= all;
#endif
        return &s_model[c];
    }
    sr_frontRacersMoving(); /* game/front.c: the presented podiums point into the block about to be freed */
    const int held = sr_cdaHoldPush();
    const int want = (keep | 1 << c) & ((1 << SR_RACER_MODELS) - 1);
    /* character select (all): the screen's opening read takes every racer it can show, so no move reads (P12c WP1;
     * P12b read the first racer alone and the roster at the first move, a load the player saw) */
    const int key = all ? menuSet(c, want) : want;
#ifdef SONICR_ORACLE
    const uint32_t t0 = g_srRacerReads[6];
#endif
    /* the roster: menu packs read whole (P13 WP1; whole files measured in docs/ps1/p12b-report.md); else the
     * missing racers' full packs, exact size */
    racersReadTimed(key, 1, all);
#ifdef SONICR_ORACLE
    if (all && s_selShown) g_srRacerReads[8] = g_srRacerReads[8] + 1;
    if (all && !s_selShown && g_srRacerReads[6] - t0 > g_srRacerReads[9]) g_srRacerReads[9] = g_srRacerReads[6] - t0;
    s_selShown = all;
#endif
    sr_cdaHoldPop(held);
    s_setKey = -2;
    s_roster = all;
    return sr_racersModel(c);
}

/* ------------------------------------------------------------------ per frame (the scene, main stack) */
static inline int sdiv4096(int v) { return (v + ((v >> 31) & 0xFFF)) >> 12; }
static inline int sn(int a) { return g_sinTable[a & 0xFFF] >> 2; }
static inline int cs(int a) { return g_cosTable[a & 0xFFF] >> 2; }

static void bodySteps(int pitch, int roll, int yaw, int m[9])
{
    const int p = (pitch + 0x400) & 0xFFF, sp = sn(p), cp = cs(p);
    m[0] = cp, m[1] = 0, m[2] = -sp, m[3] = 0, m[4] = 0x1000, m[5] = 0, m[6] = sp, m[7] = 0, m[8] = cp;
    const int cr = cs(roll), sr = sn(roll);
    for (int i = 0; i < 3; i++) {
        const int c0 = m[i * 3], c1 = m[i * 3 + 1];
        m[i * 3] = (c0 * cr - c1 * sr) >> 12;
        m[i * 3 + 1] = (c0 * sr + c1 * cr) >> 12;
    }
    const int cy = cs(yaw), sy = sn(yaw);
    for (int i = 0; i < 3; i++) {
        const int c1 = m[i * 3 + 1], c2 = m[i * 3 + 2];
        m[i * 3 + 1] = (c1 * cy - c2 * sy) >> 12;
        m[i * 3 + 2] = (c2 * cy + c1 * sy) >> 12;
    }
}

static void boneSteps(int pitch, int roll, int yaw, int m[9])
{
    const int p = (pitch + 0x400) & 0xFFF, sp = sn(p), cp = cs(p);
    m[0] = cp, m[1] = 0, m[2] = -sp, m[3] = 0, m[4] = 0x1000, m[5] = 0, m[6] = sp, m[7] = 0, m[8] = cp;
    const int cr = cs(roll), sr = sn(roll);
    for (int i = 0; i < 3; i++) {
        const int c1 = m[i * 3 + 1], c2 = m[i * 3 + 2];
        m[i * 3 + 1] = (c1 * cr - c2 * sr) >> 12;
        m[i * 3 + 2] = (c1 * sr + c2 * cr) >> 12;
    }
    const int cy = cs(yaw), sy = sn(yaw);
    for (int i = 0; i < 3; i++) {
        const int c0 = m[i * 3], c1 = m[i * 3 + 1];
        m[i * 3] = (c0 * cy - c1 * sy) >> 12;
        m[i * 3 + 1] = (c0 * sy + c1 * cy) >> 12;
        m[i * 3 + 2] = -m[i * 3 + 2];
    }
}

/* RenderAllCharacterModels' model gates: submerged, the time-attack ghost's odd frames */
static int modelShown(int i, const Player *p)
{
    if (p->yOffset == 0x60000) return 0;
    if (i == 1 && i == g_ghostToggle && g_raceOrder[2] != 0 && g_raceType == RACE_TIMEATTACK &&
        g_raceType > g_raceSubMode && g_ghostDataExists != 0)
        return 0;
    return 1;
}

int sr_racersFrame(struct SrRacerDraw *out, int farDepth8)
{
    return sr_racersFrameView(out, farDepth8, 160, 120, 0, 0);
}

int sr_racersFrameView(struct SrRacerDraw *out, int farDepth8, int halfW, int halfH, int midOverride, int midCutOverride)
{
    /* D61: the racer LOD's distance: half the PC's own 0x200 (g_screenScale * cz>>3) */
    const int kLodNear = 0x100;
    /* D63 (user 2026-11-28): a middle tier for racers nearer than that but past a quarter of the PC's distance (0x40):
     * limbs of fewer than 8 faces (fingers, eyes, small trim) are skipped; nearer, full detail. Ruin clear: racers
     * 66 (187) -> 59 (172) */
    const int kLodMid = 0x40, kLodMidCut = 8;
    const int minX = 160 - halfW, maxX = 160 + halfW - 1;
    const int minY = 120 - halfH, maxY = 120 + halfH - 1;
    int count = 0;
    const int n = drawnCount();
    for (int i = 0; i < n; i++) {
        const Player *p = &g_playerBase[i];
        const int c = p->_unk_0x1E0;
        if (c < 0 || c >= SR_RACER_MODELS || !s_model[c].info || !modelShown(i, p)) continue;
        const ModelMeta *meta = &g_modelMeta[c];
        const struct SrRacerModel *m = &s_model[c];
        /* RenderCharacterD3D's object culls (far at the console's distance, behind, the screen circle at 320) */
        const int dx = (p->posX - g_camOrientX) >> 12, dy = (-p->posY + 0x23000 - g_camOrientY) >> 12,
                  dz = (p->posZ - g_camOrientZ) >> 12;
        int cz = sdiv4096(g_viewMtx02 * dx + g_viewMtx12 * dy + g_viewMtx22 * dz);
        const int r = meta->boundRadius;
        if (cz - r > farDepth8 || cz < -r) continue;
        const int cx = sdiv4096(g_viewMtx00 * dx + g_viewMtx10 * dy + g_viewMtx20 * dz);
        const int cy = sdiv4096(g_viewMtx01 * dx + g_viewMtx11 * dy + g_viewMtx21 * dz);
        if (cz < 1) cz = 1;
        const int scx = 160 + (cx * 256) / cz, scy = 120 - (cy * 256) / cz, pr = (r * 256) / cz;
        if (scx - pr > maxX || scx + pr < minX || scy - pr > maxY || scy + pr < minY) continue;
        struct SrRacerDraw *d = &out[count++];
        d->model = m;
        /* D61: the racer LOD. Past half the PC's own LOD distance (source/sdl/src/render_character_d3d.c:1047, 0x200)
         * a racer's limbs of fewer than 24 faces are skipped — the far ones cover a few pixels; nearer, full detail.
         * Measured on Regal Ruin: racers 110 -> 77 lines. */
        const int lodDist = g_screenScale * (cz >> 3);
        int mid = midOverride ? midOverride : kLodMid, midCut = midCutOverride ? midCutOverride : kLodMidCut;
#if SR_TEST || SR_PERF
        if (g_srRacerMid) mid = (int)g_srRacerMid;
        if (g_srRacerMidCut) midCut = (int)g_srRacerMidCut;
#endif
        d->lodCut = lodDist > kLodNear ? (midCut > 24 ? midCut : 24) : lodDist > mid ? midCut : 0;
        d->depth = cz;
        /* UpdateVertexLightingPhase's row (render_helpers.c), on this model's table */
        const int phase = g_lightingPhaseGlobal, idx = ((phase << 12) - phase) / 0xD00;
        const int row = (0x1F - (((p->angleYaw - idx) & 0xFFF) >> 7) + 0x10) & 0x1F;
        d->light = m->light + row * m->info->nverts;
        d->tint = 0; /* P09: the lightning's add comes from render/weather.cpp's rectangle, over the racers too */
        d->tr = g_colorTintR >> 13, d->tg = g_colorTintG >> 13, d->tb = g_colorTintB >> 13;
        d->mirror = g_mirrorMode != 0;
        /* body x view */
        int b[9];
        bodySteps(p->pitchCombo + p->angleYaw, p->angleRoll, p->anglePitch, b);
        int fm[9];
        for (int k = 0; k < 3; k++) {
            fm[k * 3 + 0] = (int)(((long long)b[k * 3] * g_viewMtx00 + (long long)b[k * 3 + 1] * g_viewMtx10 +
                                   (long long)b[k * 3 + 2] * g_viewMtx20) >> 12);
            fm[k * 3 + 1] = (int)(((long long)b[k * 3] * g_viewMtx01 + (long long)b[k * 3 + 1] * g_viewMtx11 +
                                   (long long)b[k * 3 + 2] * g_viewMtx21) >> 12);
            fm[k * 3 + 2] = (int)(((long long)b[k * 3] * g_viewMtx02 + (long long)b[k * 3 + 1] * g_viewMtx12 +
                                   (long long)b[k * 3 + 2] * g_viewMtx22) >> 12);
        }
        const int pDx = (p->posX - g_camOrientX) >> 8;
        const int pDy = (-(p->posY + p->yOffset) + 0x23000 - g_camOrientY) >> 8;
        const int pDz = (p->posZ - g_camOrientZ) >> 8;
        const int nl = m->info->nlimbs < SR_RACER_LIMBS ? m->info->nlimbs : SR_RACER_LIMBS;
        const int wide = m->info->flags & 1;
        uint32_t e = (uint32_t)p->animFrameIdx * (uint32_t)m->info->nlimbs;
        if (p->animFrameIdx < 0 || e + (uint32_t)m->info->nlimbs > m->info->nentries) e = 0;
        d->nlimbs = nl;
        for (int l = 0; l < nl; l++) {
            /* D63: a limb render/racers.cpp will not draw (the LOD's cut, no vertices) gets no matrix */
            if ((d->lodCut && m->limbs[l].fcount < d->lodCut) || !m->limbs[l].vcount) continue;
            int f[6];
            if (wide) {
                for (int k = 0; k < 6; k++) f[k] = ((const int32_t *)m->frames)[(e + l) * 6 + k];
            } else { /* 9 bytes: six 12-bit fields (srconv chars), positions less the racer's bases */
                const uint8_t *q = m->frames + (e + l) * 9u;
                f[0] = (q[0] | (q[1] & 15) << 8) + m->info->bx;
                f[1] = (q[1] >> 4 | q[2] << 4) + m->info->by;
                f[2] = (q[3] | (q[4] & 15) << 8) + m->info->bz;
                f[3] = q[4] >> 4 | q[5] << 4;
                f[4] = q[6] | (q[7] & 15) << 8;
                f[5] = q[7] >> 4 | q[8] << 4;
            }
            int bm[9];
            boneSteps(f[4], f[5], f[3], bm);
            int C[9];
            for (int k = 0; k < 3; k++)
                for (int j = 0; j < 3; j++)
                    C[k * 3 + j] = (bm[k * 3] * fm[j] + bm[k * 3 + 1] * fm[3 + j] + bm[k * 3 + 2] * fm[6 + j]) >> 12;
            const int lx = f[0], ly = f[1] + meta->modelYOffset * 16, lz = -f[2];
            const int rx = (lx * b[0] + ly * b[3] + lz * b[6]) >> 12;
            const int ry = (lx * b[1] + ly * b[4] + lz * b[7]) >> 12;
            const int rz = (lx * b[2] + ly * b[5] + lz * b[8]) >> 12;
            const int tx = pDx + rx, ty = pDy + ry, tz = pDz + rz;
            const int vx = tx * g_viewMtx00 + ty * g_viewMtx10 + tz * g_viewMtx20;
            const int vy = tx * g_viewMtx01 + ty * g_viewMtx11 + tz * g_viewMtx21;
            const int vz = tx * g_viewMtx02 + ty * g_viewMtx12 + tz * g_viewMtx22;
            /* GTE (render/racers.cpp): quarter units, y down. view = (C^T v + T) / 2^16 world units, so
             * R = C^T / 4 (rows: x, -y, z) and TR = T / 2^14. */
            struct SrRacerLimb *L = &d->limb[l];
            L->r[0] = (int16_t)(C[0] >> 2), L->r[1] = (int16_t)(C[3] >> 2), L->r[2] = (int16_t)(C[6] >> 2);
            L->r[3] = (int16_t)(-C[1] >> 2), L->r[4] = (int16_t)(-C[4] >> 2), L->r[5] = (int16_t)(-C[7] >> 2);
            L->r[6] = (int16_t)(C[2] >> 2), L->r[7] = (int16_t)(C[5] >> 2), L->r[8] = (int16_t)(C[8] >> 2);
            L->t[0] = vx >> 14, L->t[1] = -(vy >> 14), L->t[2] = vz >> 14;
        }
        if (count == SR_RACERS) break;
    }
    return count;
}
