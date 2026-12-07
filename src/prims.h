/* GE primitives to GPU triangles, with psprecomp's software rasterizer's
 * rules (its src/render.c): culling and zero-area triangles decided on the
 * 12.4 positions, flat shading from the last vertex, near-plane cutting,
 * sprites as rectangles whose pixel centres follow DrawRectangle, and the
 * 7/16 sample point. Pure C: the GPU side is in backend.c. */
#ifndef BPR_PRIMS_H
#define BPR_PRIMS_H

#include "psprecomp/render.h"

/* One GPU vertex, 52 bytes, as shaders/ge.hlsl reads it. */
typedef struct {
    float pos[4];       /* clip space for a target tw x th pixels */
    float col[4];       /* 0..255 */
    float uv[2];        /* texels */
    float fog;
    float lin;          /* the software's sampling choice: bit 0 bilinear, bits 1-3 the mip
                           level, bits 4-7 the 1/16 toward the next; bit 8: the shader takes
                           it per pixel from sw (slope mode) */
    float sw;           /* the vertex's w, for slope mode */
} bpr_vert;

/* Most vertices bpr_triangles can write for `count` input vertices. */
#define BPR_TRIS_MAX(count) (6 * (count) + 6)

/* Appends the triangles of one primitive to `out` (room for
 * BPR_TRIS_MAX(count)) and returns how many vertices it wrote, a multiple of
 * three. Points and lines are bpr_line's: *skipped counts them. */
int bpr_triangles(int prim, const psp_vertex *v, int count, const psp_draw_state *st,
                  int tw, int th, bpr_vert *out, int *skipped);

/* A triangle primitive or sprites too long for one batch, as pieces of at
 * most `piece` vertices (a multiple of 6, so lists split on whole triangles
 * and sprites) that bpr_triangles turns into the same triangles as the whole:
 * fn gets each piece. A fan's pieces are built in `scratch` (room for piece
 * vertices). count <= piece: fn gets v as it is. */
void bpr_split(int prim, const psp_vertex *v, int count, int piece, psp_vertex *scratch,
               void (*fn)(void *ctx, const psp_vertex *v, int count), void *ctx);

/* Most vertices bpr_line writes: a line on screen covers at most 482 pixels. */
#define BPR_LINE_MAX (6 * 484)

/* One line from a to b, or the point a when b is NULL, as the software steps
 * it: a one-pixel quad, with that step's colour, texture coordinates, depth
 * and fog, for each pixel it lands on. Returns the vertices written. */
int bpr_line(const psp_vertex *a, const psp_vertex *b, const psp_draw_state *st, int tw, int th, bpr_vert *out);

/* The line from a to b for a picture drawn larger than the PSP's: one quad
 * along the path bpr_line's pixels follow, a PSP pixel wide across its minor
 * axis, so it stays straight instead of stepping by whole PSP pixels. Its
 * ends take a's and b's colour (b's when flat), texture coordinates, depth
 * and fog. Returns the vertices written: 6, or 0. */
int bpr_line_smooth(const psp_vertex *a, const psp_vertex *b, const psp_draw_state *st, int tw, int th,
                    bpr_vert *out);

#endif
