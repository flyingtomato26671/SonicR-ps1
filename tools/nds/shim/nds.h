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
#define IRQ_VBLANK 1
#define MODE_0_3D  0x10001
#define MODE_0_2D  0x10000
void defaultExceptionHandler(void);
void irqEnable(int irq);
void lcdMainOnTop(void);
void videoSetMode(uint32_t mode);
void videoSetModeSub(uint32_t mode);
void swiWaitForVBlank(void);
void scanKeys(void);
uint32_t keysHeld(void);
void consoleDemoInit(void);
int iprintf(const char *fmt, ...);
#endif
