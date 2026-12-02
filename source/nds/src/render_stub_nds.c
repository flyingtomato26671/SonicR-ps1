/**
 * render_stub_nds.c — placeholder renderer for the Nintendo DS port (phase N0).
 *
 * Provides every rendering symbol the shared game code references and the DS
 * build replaces (r_gl_backend.c, render_gl.c, render_track_sdl.c): the R_*
 * immediate-mode API, the frame hooks, and the GL-backing globals. Everything
 * draws nothing, so the program links and boots to a blank screen.
 *
 * Phase N1 replaces this file with the GX (hardware 3D) backend. Each stub
 * keeps the signature of the header or original definition it stands in for.
 */

#include <stdint.h>

#include "r_types.h"
#include "r_state.h"
#include "r_texture.h"
#include "r_draw.h"

/* Backing store geometry the HUD scales scissor rectangles by
 * (hud_full.c). The DS has one 256x192 3D screen. */
int g_glBackingWidth   = 256;
int g_glBackingHeight  = 192;
int g_glViewportOffsetX = 0;
int g_glViewportOffsetY = 0;

/* ---- frame lifecycle (sonicr_functions.h) ---- */

void BeginFrame(void)                   { }
void EndFrame(void)                     { }
void FlipD3D(void)                      { }
void D3DAppClearBackBuffer(void)        { }
void FinalizeMenuTexturesD3D(void)      { }
void ProcessTpageStates(void)           { }
void RenderTrackD3D(void)               { }
void RenderWavingMenuBackground(void)   { }
void SetViewportFromConfig(int *cfg)    { (void)cfg; }
void GL_KeepPixels(int tpage)           { (void)tpage; }

/* ---- r_draw.h ---- */

void R_DrawTri(const RenderVertex v[3])                 { (void)v; }
void R_DrawQuad(const RenderVertex v[4])                { (void)v; }
void R_DrawTriFan(const RenderVertex *v, int count)     { (void)v; (void)count; }
void R_DrawQuad2DSolid(float x0, float y0, float x1, float y1,
                       float z, uint32_t color)
{
    (void)x0; (void)y0; (void)x1; (void)y1; (void)z; (void)color;
}
void R_ClearDepth(void)                                 { }

/* ---- r_state.h ---- */

void R_SetTexture(int tpageIndex)                       { (void)tpageIndex; }
void R_SetBlendMode(R_BlendMode mode)                   { (void)mode; }
void R_SetDepthWrite(int enable)                        { (void)enable; }
void R_SetTexEnv(R_TexEnvMode mode)                     { (void)mode; }
void R_SetFilter(R_FilterMode mode)                     { (void)mode; }
void R_SetTpageFilter(int tpage, R_FilterMode mode)     { (void)tpage; (void)mode; }
void R_ClearTpageFilter(int tpage)                      { (void)tpage; }
void R_SetTpageSatBoost(int tpage, int k256)            { (void)tpage; (void)k256; }
void R_SetScissor(int x, int y, int w, int h)           { (void)x; (void)y; (void)w; (void)h; }
void R_DisableScissor(void)                             { }
void R_PushState(void)                                  { }
void R_PopState(void)                                   { }
void R_FlushState(void)                                 { }

/* ---- r_texture.h ---- */

void R_UploadTextureSubRect(int tpage, int x, int y, int w, int h)
{
    (void)tpage; (void)x; (void)y; (void)w; (void)h;
}
void R_MarkTextureDirty(int tpage)                      { (void)tpage; }
void R_ClearTextureDirty(int tpage)                     { (void)tpage; }
void R_FreezeTexture(int tpage)                         { (void)tpage; }
void R_ThawTexture(int tpage)                           { (void)tpage; }
void R_SetPendingRGBA(int tpage, unsigned char *rgba, int w, int h)
{
    (void)tpage; (void)rgba; (void)w; (void)h;
}
void R_SetNoColorKey(int tpage)                         { (void)tpage; }
void R_ClearNoColorKey(int tpage)                       { (void)tpage; }
void R_SetTpageGreen6(int tpage, int on)                { (void)tpage; (void)on; }
void R_SetTpageRGBA8(int tpage, unsigned char *rgba)    { (void)tpage; (void)rgba; }
