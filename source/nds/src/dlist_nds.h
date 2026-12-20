/* Baked display lists (user + a reviewer, 2026-12-19): a group of polygons that does not change from frame to frame (a ground
 * block's full tiles, one limb of a racer's model) is written once as packed geometry-engine commands and sent by DMA with
 * glCallList, instead of the CPU writing every colour / texture coordinate / vertex register each frame. A packed list is
 * a word count, then groups of four 8-bit commands followed by their parameters. `make DLIST=0` (-DNDS_NO_DLIST) draws
 * everything by hand as before. */
#pragma once
#include <stdint.h>

#define DL_OP_COLOR  0x20
#define DL_OP_TEXCRD 0x22
#define DL_OP_VTX16  0x23
#define DL_OP_POLYFMT 0x29
#define DL_OP_TEXFMT 0x2A
#define DL_OP_PALFMT 0x2B
#define DL_OP_BEGIN  0x40
#define DL_OP_END    0x41

typedef struct {
    uint32_t *w;     /* output, after the count word */
    unsigned n, cap; /* words written / room */
    unsigned nops, npar;
    uint8_t ops[4];
    uint32_t par[8];
    int over;
} DlBuild;

static inline void dlInit(DlBuild *b, uint32_t *w, unsigned cap)
{
    b->w = w, b->n = 0, b->cap = cap, b->nops = b->npar = 0, b->over = 0;
}

static void dlGroup(DlBuild *b)
{
    if (!b->nops) return;
    if (b->n + 1 + b->npar > b->cap) { b->over = 1; b->nops = b->npar = 0; return; }
    uint32_t word = 0;
    for (unsigned i = 0; i < b->nops; i++) word |= (uint32_t)b->ops[i] << (8 * i);
    b->w[b->n++] = word;
    for (unsigned i = 0; i < b->npar; i++) b->w[b->n++] = b->par[i];
    b->nops = b->npar = 0;
}

static inline void dlCmd(DlBuild *b, uint8_t op, unsigned np, uint32_t p0, uint32_t p1)
{
    b->ops[b->nops++] = op;
    if (np > 0) b->par[b->npar++] = p0;
    if (np > 1) b->par[b->npar++] = p1;
    if (b->nops == 4) dlGroup(b);
}

/* colour, texture coordinate, then a vertex of 16-bit x y z (the same three writes as the hand-written path) */
static inline void dlVertex(DlBuild *b, uint32_t colour, int u, int v, uint32_t xy, uint32_t z)
{
    dlCmd(b, DL_OP_COLOR, 1, colour, 0);
    dlCmd(b, DL_OP_TEXCRD, 1, (uint32_t)(u & 0xFFFF) | ((uint32_t)v << 16), 0);
    dlCmd(b, DL_OP_VTX16, 2, xy, z);
}

/* the same without the colour: the vertices take the colour register as the CPU set it before the call */
static inline void dlVertexNC(DlBuild *b, int u, int v, uint32_t xy, uint32_t z)
{
    dlCmd(b, DL_OP_TEXCRD, 1, (uint32_t)(u & 0xFFFF) | ((uint32_t)v << 16), 0);
    dlCmd(b, DL_OP_VTX16, 2, xy, z);
}
