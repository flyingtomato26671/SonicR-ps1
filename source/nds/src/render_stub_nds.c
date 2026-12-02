/**
 * render_stub_nds.c — draw-side stand-ins for the Nintendo DS (phase N0b).
 *
 * The DS links the shared game files plus the host twin's null drawing (source/sdl/twin/null_*.c: the track, racers,
 * grid, HUD ... Render* functions that do nothing). What is left is what the PlayStation console's own files provide
 * for the shared code: the R_* state calls, the front end's page and scene hooks (game/front.c), the HUD's quads
 * (game/hud.c), a few draw entry points. All empty here. Phase N1a replaces this file with the GX backend; the
 * signatures are the headers' or the callers' (extracted by tools/nds/host_check.sh's link, which fails on a mismatch).
 */

#include <stdint.h>

#include "sonicr_types.h"
#include "sonicr_functions.h"
#include "r_state.h"
#include "game/front.h"
#include "game/racers.h"

/* ---- state shared with the front end / racers (console globals) ---- */
int g_srFrameskip;
int g_srUiLang;
int g_srPodiumRoster;

/* ---- r_state.h ---- */
void R_PushState(void) {}
void R_PopState(void) {}
void R_SetBlendMode(R_BlendMode mode) { (void)mode; }

/* ---- sonicr_functions.h: draw entry points the console's files supply ---- */
void ColorizeTpageHiColor(int r, int g, int b) { (void)r; (void)g; (void)b; }
void Draw3DModelD3D(int xOffset, int yOffset, int zBase, int angleA, int rotation, int angleC, intptr_t objPtr, int scale)
{
    (void)xOffset; (void)yOffset; (void)zBase; (void)angleA; (void)rotation; (void)angleC; (void)objPtr; (void)scale;
}
void DrawTexturedQuad(int xPos, int yPos, int depth, int width, int height, int tpage, int uvX, int uvY, int uvW,
                      int uvH, unsigned int color)
{
    (void)xPos; (void)yPos; (void)depth; (void)width; (void)height; (void)tpage; (void)uvX; (void)uvY; (void)uvW;
    (void)uvH; (void)color;
}
void RenderWavingMenuBackground(void) {}
void RenderCharacterCredits(int a, int b, int c, int d, int e, int f, Player *p)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)p;
}
void RenderCharacterOnPodium(int xOff, int yOff, int zOffset, int angleC, int angleD, int angleE, Player *player)
{
    (void)xOff; (void)yOff; (void)zOffset; (void)angleC; (void)angleD; (void)angleE; (void)player;
}
void sr_irisQuad(int x0, int y0, int x1, int y1, int x2, int y2, int x3, int y3)
{
    (void)x0; (void)y0; (void)x1; (void)y1; (void)x2; (void)y2; (void)x3; (void)y3;
}

/* ---- the frame's end (twin/null_hud_full.c calls it after the logic step) ---- */
void sr_consoleFrameReady(void) {}

/* ---- front end and pages (game/front.h, game/hud.c) ---- */
void sr_frontRaceLoad(void) {}
void sr_frontSceneTint(int r, int g, int b) { (void)r; (void)g; (void)b; }
void sr_frontPlayersInVram(void) {}
void sr_frontPictureDraw(void) {}
void sr_frontPictureLoad(const char *filename, int tbase) { (void)filename; (void)tbase; }
void sr_frontPresent(void) {}
void sr_frontSceneLoad(const char *filename) { (void)filename; }
void sr_frontTint(int r, int g, int b) { (void)r; (void)g; (void)b; }
void sr_frontNextLang(void) {}
void sr_frontParticles(void) {}
void sr_frontSubRect(int tpage, const char *filename) { (void)tpage; (void)filename; }
void sr_tpageLoaded(int tpage, const char *filename) { (void)tpage; (void)filename; }
void sr_frontEnvModel(int a, int b, int c, int d, int e, int f, int g, int h)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h;
}
void sr_frontTitleLogo(const int *x, const int *y, const unsigned *bgr, int zTop, int zBot)
{
    (void)x; (void)y; (void)bgr; (void)zTop; (void)zBot;
}

/* The front end's scratch memory: a fixed buffer until the front end is ported. */
void *sr_frontScratch(unsigned int bytes)
{
    static uint8_t s_scratch[64 * 1024] __attribute__((aligned(32)));
    return bytes <= sizeof(s_scratch) ? s_scratch : (void *)0;
}
