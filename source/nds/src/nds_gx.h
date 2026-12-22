/**
 * nds_gx.h — the DS's 3D side (phase N1a): VRAM shadow and texture conversion (tex_nds.c), world drawing (world_nds.c).
 */
#ifndef NDS_GX_H
#define NDS_GX_H
/* the hot drawing loops run from ITCM (32 KB, single cycle); make ITCM=0 leaves them in main RAM (a link error "ITCM overflowed" = take some out) */
#if !defined(NDS_NO_ITCM) && defined(__arm__)
#define NDS_ITCM __attribute__((section(".itcm.text.nds")))
#else
#define NDS_ITCM
#endif

#include <stdint.h>

/* Fast lookup data for general purpose drawing; use DTCM=0 for putting in main ram instead */
#if !defined(NDS_NO_DTCM) && defined(__arm__)
#define NDS_DTCM_BSS  __attribute__((section(".sbss.nds")))
#define NDS_DTCM_DATA __attribute__((section(".dtcm.nds")))
#else
#define NDS_DTCM_BSS
#define NDS_DTCM_DATA
#endif

/* One TREF entry resolved for the DS: GFX_TEX_FORMAT word (0 = the page did not fit / is missing) and GFX_PAL_FORMAT word. */
typedef struct {
    uint32_t tex;
    uint16_t pal;
    uint16_t pad;
} NdsTexSlot;

/* a menu face already projected to the 320 x 240 screen and lit (front_nds.c draws them by depth): the scene models' faces
 * and the podium racers' (world_nds.c ndsPodiumFaces). u / v in 1/16 texel of the full-size page; racer = whole page, else
 * the model's half-size one */
struct NdsFrontFace {
    uint16_t z;           /* the bucket: the game's depth / 2 */
    uint8_t quad, racer;
    uint16_t tpage, clut;
    int16_t x[4], y[4];
    uint16_t rgb[4];      /* 15-bit GX colours */
    uint16_t u[4], v[4];
};
int ndsPodiumFaces(struct NdsFrontFace *out, int max);  /* world_nds.c: the character select's / results' racers */

/* Statistics shown on the sub screen (world_nds.c fills them, platform_nds.c prints them). */
typedef struct {
    int parts;        /* parts that passed the cull */
    int faces;        /* faces sent */
    int skipV, skipP, skipT; /* of the skipped: vertex budget, polygon budget, no texture */
    int skipped;      /* faces dropped: vertex budget or no texture */
    int polyRam;      /* GFX_POLYGON_RAM_USAGE read at the start of a frame (the previous frame's) */
    int vtxRam;       /* GFX_VERTEX_RAM_USAGE, same */
    int pages;        /* texture pages in VRAM */
    int pals;         /* palettes in VRAM */
    int texFail;      /* pages that did not fit */
    int needKb, shrunk; /* texture memory the course's pages would take at full size; pages laid out at half size to fit */
    int pg4, pg8;     /* pages laid out: 4-bit (32 KiB), 8-bit (64 KiB) */
    uint16_t failPg[6]; /* the first that did not fit: tpage low 5 bits | depth << 5 */
    int texKb;        /* texture VRAM used, KiB */
    int racers;       /* racers drawn */
    int racerFaces;   /* faces of theirs sent */
    int farPct;       /* the adaptive draw distance, percent of the PC's */
    int fifoAvg[8];   /* average commands queued in the geometry engine while a phase ran (0..256; -1 none sampled) */
    int prof[8];      /* ticks (32.7 kHz) from the world draw's start: [1] cull+sort [2] ground [3] racers [4] track+decos [5] objects+HUD [6] flush */
    int stripSame, stripUv; /* adjacent track faces on the same texture / with continuous UVs (strip candidates) */
    int workMs, polyBudget; /* last frame's work in ms (platform_frame) and the polygon budget it set */
    int strips;       /* track quads sent as a strip's next pair (2 vertices instead of 4) */
    int stripFaces;   /* track faces that continued a quad strip (2 vertices instead of 4) */
} NdsGxStats;
extern NdsGxStats g_ndsGx;

/* world_nds.c */
void ndsGxInit(void);        /* once, after videoSetMode(MODE_0_3D): the 3D engine and texture banks */
void ndsWorldDraw(void);     /* one race frame, from the game's camera; ends with the buffer swap */

/* tex_nds.c */
void ndsVramStore(const void *data, int x, int y, int w, int h);   /* the PS1 VRAM upload, kept in a shadow */
int ndsTexBind(const uint8_t *pack);                               /* convert the pages / palettes the course's TREF uses */
const NdsTexSlot *ndsTexSlots(unsigned *count);
const NdsTexSlot *ndsGroundSlots(void);                             /* 120 ground tiles (GTRF) */
const NdsTexSlot *ndsLodSlots(void);                                /* 16 cells of the ground LOD page */
const NdsTexSlot *ndsSkyTex(void);                                  /* the sky panorama page (tex 0 = none) */
const NdsTexSlot *ndsMiscTex(unsigned page, unsigned cell);         /* objects' pages: 0 = MISC00, 1 = MISC01 cell */
const NdsTexSlot *ndsHudTex(unsigned tpage, unsigned clut);          /* the race HUD's pages, or NULL */
const NdsTexSlot *ndsRacerTex(unsigned page);                      /* the racers' shared pages 0 / 1 */


/* the front end (menus, title): front_nds.c draws g_srFront's list; its textures come from tex_nds.c */
const NdsTexSlot *ndsFrontTex(unsigned tpage, unsigned clut, unsigned w15);  /* NULL until ndsFrontCommit converted it */
int ndsFrontCommit(void);                                           /* convert the requested pages (waits a frame or two) */
extern unsigned g_ndsVramRev;                                       /* uploads that changed texels / CLUTs so far */
int ndsTexIndex(unsigned tpage, int u, int v);                      /* raw index of an 8-bit page's texel, or -1 */
unsigned ndsClutColour(unsigned clut, int idx);                     /* a CLUT entry, 15-bit */
uint32_t ndsTexel(unsigned tpage, unsigned clut, int u, int v);     /* bit 31 + 15-bit colour, or 0 transparent (4 / 8-bit pages) */
struct NdsPageInfo { char role; uint8_t bits, half, kb; }; /* who owns a texture page: R racers, M objects, H HUD, G ground, L ground LOD, T the course's, m MISC01, S sky */
extern struct NdsPageInfo g_ndsPageInfo[24];
extern int g_ndsPageN;
extern unsigned g_ndsBindGen;                                        /* layouts of texture memory so far */
extern unsigned g_ndsRacerRev;                                      /* uploads that touched the racers' pages or CLUTs */
int ndsRacerDirty(void);
void ndsTexAnim(void); /* the course's texture animation frames (tex_nds.c) */                                            /* the race's characters were read after the bind */
void ndsRacerRefresh(void);                                         /* copy their pages and CLUTs again (the engine must be idle) */
int ndsTexTaken(void);                                              /* the front end laid out texture memory: a race rebinds */
void ndsFrontStats(int out[4]);                                      /* front slots: total, converted, converted without memory, pending */
const NdsTexSlot *ndsFrontTexModel(unsigned tpage, unsigned clut);     /* a model's page: laid out at half size each way */
void ndsFrontFrame(void);                                           /* a front screen frame starts */
void ndsFrontReset(void);                                           /* drop every front page and palette (the transition circle is closed) */
void ndsFrontRefreshAll(void);                                      /* copy every converted front page again (a menu transition) */
void ndsFrontDraw(void);                                            /* one menu frame (does nothing when the front end is not up) */

/* what the racer drawing did for each racer this frame (statistics page 4) */
struct NdsRacerDbg {
    uint8_t chr, nlimbs, lodCut, limbsDrawn, limbsSkipped;
    uint16_t faces, noTex, page1;
};
extern struct NdsRacerDbg g_ndsRacerDbg[5];
extern int g_ndsRacerSlots[2]; /* 1 when the racers' page 0 / 1 got its texture and palette */

/* the bottom screen (sub_nds.c): the race's minimap and position ladder, or the statistics console */
struct SrHudQuad;
void ndsSubToConsole(void);
void ndsSubToGraphics(void);
int ndsSubIsGraphics(void);
void ndsSubHud(const struct SrHudQuad *q, int n);  /* a race frame's minimap and ladder (graphics mode) */
void ndsSubCaptureBackground(unsigned tpage, unsigned clut); /* the title's picture, once */
void ndsSubInvalidate(void);                       /* a new course's HUD art: read the sprites again */
void ndsSubEndFrame(void);
/* the top screen's HUD on the 2D layer (hud2d_nds.c): sprites over the 3D layer */
void ndsHud2dInit(void);
void ndsHud2dInvalidate(void);                     /* a new course's HUD art */
void ndsHud2dBegin(void);                          /* a race frame's HUD starts */
int ndsHud2dQuad(const struct SrHudQuad *o);       /* 1: the quad is sprites; 0: draw it in 3D */
void ndsHud2dEnd(void);
void ndsHud2dEndFrame(void);                       /* after the frame's vertical blank wait */
extern unsigned g_ndsHud2dSprites, g_ndsHud2dQuads, g_ndsHud2dFallback;
/* the bottom screen's sprites (hud2d_nds.c; sub_nds.c) */
void ndsSub2dInit(void);
void ndsSub2dBegin(void);
int ndsSub2dPlace(const struct SrHudQuad *o, int x, int y, int dw, int dh);
void ndsSub2dEnd(void);
void ndsSub2dFlip(void);                         /* after each frame: blanks the picture when no race drew it */

#endif
