/* Host-side stand-in for the libnds names platform_nds.c uses: declarations only, so the file type-checks and links
 * on a PC (tools/nds/host_check.sh). The real header is libnds's. Keep this list equal to what platform_nds.c uses. */
#ifndef NDS_HOST_SHIM_H
#define NDS_HOST_SHIM_H
#include <stdint.h>
#include <stdbool.h>
extern volatile uint16_t nds_shim_reg[16];
#define TIMER_CR(n)        nds_shim_reg[(n)]
#define TIMER_DATA(n)      nds_shim_reg[8 + (n)]
#define TIMER_ENABLE       (1 << 7)
#define TIMER_CASCADE      (1 << 2)
#define ClockDivider_1024  3
#define KEY_A      (1 << 0)
#define KEY_B      (1 << 1)
#define KEY_SELECT (1 << 2)
#define KEY_START  (1 << 3)
#define KEY_RIGHT  (1 << 4)
#define KEY_LEFT   (1 << 5)
#define KEY_UP     (1 << 6)
#define KEY_DOWN   (1 << 7)
#define KEY_R      (1 << 8)
#define KEY_L      (1 << 9)
#define KEY_X      (1 << 10)
#define KEY_Y      (1 << 11)
#define KEY_TOUCH  (1 << 12)
typedef struct { int px, py; } touchPosition;
uint32_t keysDown(void);
int enterCriticalSection(void);
void leaveCriticalSection(int old);
int iprintf(const char *fmt, ...);
void touchRead(touchPosition *t);
#define IRQ_VBLANK 1
#define MODE_0_3D  0x10001
#define MODE_0_2D  0x10000
void defaultExceptionHandler(void);
void irqEnable(int irq);
void irqSet(int irq, void (*handler)(void));
void lcdMainOnTop(void);
void videoSetMode(uint32_t mode);
void videoSetModeSub(uint32_t mode);
void swiWaitForVBlank(void);
void scanKeys(void);
uint32_t keysHeld(void);
void consoleDemoInit(void);
int iprintf(const char *fmt, ...);

/* ---- 3D (tex_nds.c, world_nds.c) ---- */
extern volatile uint32_t nds_shim_gfx[16];
#define GFX_COLOR            nds_shim_gfx[0]
#define GFX_TEX_COORD        nds_shim_gfx[1]
#define GFX_VERTEX16         nds_shim_gfx[2]
#define GFX_TEX_FORMAT       nds_shim_gfx[3]
#define GFX_PAL_FORMAT       nds_shim_gfx[4]
#define GFX_POLY_FORMAT      nds_shim_gfx[5]
#define GFX_BEGIN            nds_shim_gfx[6]
#define GFX_END              nds_shim_gfx[7]
#define MATRIX_CONTROL       nds_shim_gfx[8]
#define MATRIX_LOAD4x4       nds_shim_gfx[9]
#define MATRIX_LOAD4x3       nds_shim_gfx[10]
#define GFX_POLYGON_RAM_USAGE nds_shim_gfx[11]
#define GFX_STATUS nds_shim_gfx[12]
#define GFX_VERTEX_RAM_USAGE  nds_shim_gfx[12]
#define MATRIX_IDENTITY      nds_shim_gfx[13]
#define GL_PROJECTION 0
#define GL_MODELVIEW  2
#define GL_TEXTURE    3
#define GL_TEXTURE_2D (1 << 0)
#define GL_ALPHA_TEST (1 << 2)
#define GL_BLEND      (1 << 3)
#define GL_ANTIALIAS  (1 << 4)
#define GL_MAX_DEPTH  0x7FFF
#define POLY_CULL_NONE (3 << 6)
#define POLY_CULL_BACK (1 << 6)
#define POLY_CULL_FRONT (2 << 6)
static inline uint32_t POLY_ALPHA(uint32_t n) { return n << 16; }
static inline uint32_t POLY_ID(uint32_t n) { return n << 24; }
enum { VRAM_A_LCD, VRAM_A_TEXTURE, VRAM_B_LCD, VRAM_B_TEXTURE, VRAM_C_LCD, VRAM_C_TEXTURE, VRAM_D_LCD, VRAM_D_TEXTURE,
       VRAM_E_LCD, VRAM_E_TEX_PALETTE, VRAM_H_SUB_BG, VRAM_I_SUB_BG_0x06208000 };
extern uint16_t nds_shim_vram[4];
#define VRAM_A ((uint16_t *)nds_shim_vram)
#define VRAM_E ((uint16_t *)nds_shim_vram)
void vramSetBankA(int); void vramSetBankB(int); void vramSetBankC(int); void vramSetBankD(int);
void vramSetBankE(int); void vramSetBankH(int); void vramSetBankI(int);
enum { VRAM_F_MAIN_SPRITE_0x06400000 = 100, VRAM_G_MAIN_SPRITE_0x06404000 };
void vramSetBankF(int); void vramSetBankG(int);
extern volatile uint32_t nds_shim_dispcnt;
extern uint16_t nds_shim_oam[512], nds_shim_spal[256], nds_shim_sgfx[16384];
#define REG_DISPCNT nds_shim_dispcnt
#define DISPLAY_SPR_ACTIVE (1 << 12)
#define DISPLAY_SPR_1D_LAYOUT (1 << 4)
#define OAM nds_shim_oam
#define SPRITE_PALETTE nds_shim_spal
#define SPRITE_GFX nds_shim_sgfx
int glInit(void);
void glEnable(int bits);
void glAlphaFunc(int v);
void glClearColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void glClearPolyID(uint8_t id);
void glClearDepth(int d);
void glViewport(uint8_t x1, uint8_t y1, uint8_t x2, uint8_t y2);
void glFlush(uint32_t mode);
void glCallList(const uint32_t *list);
void DC_FlushRange(const void *p, uint32_t n);
typedef enum { SoundFormat_16Bit = 1, SoundFormat_8Bit = 0, SoundFormat_PSG = 3, SoundFormat_ADPCM = 2 } SoundFormat;
int soundPlaySample(const void *data, SoundFormat format, uint32_t dataSize, uint16_t freq, uint8_t volume, uint8_t pan, int loop, uint16_t loopPoint);
void soundKill(int soundId);
void soundEnable(void);
void soundSetVolume(int soundId, uint8_t volume);
void soundSetFreq(int soundId, uint16_t freq);
typedef struct { int dummy; } PrintConsole;
enum { BgType_Text4bpp = 0 };
enum { BgSize_T_256x256 = 0 };
void consoleInit(PrintConsole *c, int layer, int type, int size, int mapBase, int tileBase, bool main, bool gfx);
/* ---- the bottom screen's bitmap (sub_nds.c) ---- */
#define MODE_5_2D 0x10005
void videoBgEnableSub(int layer);
extern volatile uint16_t nds_shim_bg[16];
extern uint16_t nds_shim_pal[256];
extern uint16_t nds_shim_sub[8];
#define BG_PALETTE_SUB nds_shim_pal
#define BG_GFX_SUB nds_shim_sub
#define BG_BMP8_256x256 0x4080
#define BG_BMP8_128x128 0x0080
#define DISPLAY_SPR_ACTIVE_SUB_UNUSED 0
#define OAM_SUB nds_shim_oam
#define SPRITE_PALETTE_SUB nds_shim_spal
#define SPRITE_GFX_SUB nds_shim_sgfx
enum { VRAM_I_SUB_SPRITE = 200 };
#define BG_BMP_BASE(n) ((n) << 8)
#define BG_PRIORITY(n) (n)
#define REG_BG3CNT_SUB nds_shim_bg[0]
#define REG_BG3PA_SUB  nds_shim_bg[1]
#define REG_BG3PB_SUB  nds_shim_bg[2]
#define REG_BG3PC_SUB  nds_shim_bg[3]
#define REG_BG3PD_SUB  nds_shim_bg[4]
#define REG_BG3X_SUB   (*(volatile int *)&nds_shim_bg[6])
#define REG_BG3Y_SUB   (*(volatile int *)&nds_shim_bg[8])
#endif
