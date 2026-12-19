/* SPDX-License-Identifier: MPL-2.0 */
/* GE primitives to GPU triangles, with psprecomp's software rasterizer's
 * rules (its src/render.c): culling and zero-area triangles decided on the
 * 12.4 positions, flat shading from the last vertex, near-plane cutting,
 * sprites as rectangles whose pixel centres follow DrawRectangle, and the
 * 7/16 sample point. Pure C: the GPU side is in backend.c. */
#ifndef BPR_PRIMS_H
#define BPR_PRIMS_H

#include "psprecomp/render.h"

/* A triangle as the software's sw_tri takes it, carried by each of its vertices: the shader
 * computes the software's barycentrics from it (integer edge functions at the 7/16 sample
 * point, times 1 / area in float) and the attributes from them, so they come out as the
 * software's. 128 bytes. */
typedef struct {
    int32_t pos[6];     /* a, b, c: 12.4 x and y, b and c swapped to the one winding */
    float inv;          /* 1 / area */
    uint32_t flags;     /* BPR_EX_* */
    uint32_t rgba[3];
    float pq_a;         /* texture projection's q of a, b, c */
    float z[3], w_a;    /* depth, and w (slope mode) */
    float fog[3], w_b;
    float u[3], w_c;
    float v[3], pq_b;
    float q[3], pq_c;   /* 1 / w (perspective) */
} bpr_exact;
/* BPR_EX_SPRITE: a sprite's u and v as DrawRectangle's, from a's position (pos[0], pos[1]),
 * u[0] and v[0], and the steps per 16 subpixels in u[1] and v[1]; b's position in pos[2], pos[3]. */
/* BPR_EX_FLAT: a through-mode triangle with two sides along the axes (half of a 2D quad), its
 * u and v linear on the screen (no texture projection). Drawn larger than the PSP's, such a
 * triangle or a sprite is sampled between its edges and the PSP's outermost samples as at
 * those samples (or half a texel in, if nearer), where the texture is more transparent
 * there: a sprite from a sheet doesn't take more of the texels beyond its rectangle than
 * the PSP shows. */
/* BPR_EX_COVER: drawn as its pixel box, the shader keeping the pixels the software's edge
 * tests pass, with its three "sample on this edge is left out" bits (a-b, b-c, c-a) at
 * BPR_EX_EDGES: for a sliver where the software's rounded right-side test and the GPU's
 * exact top-left rule disagree. */
enum { BPR_EX_ON = 1, BPR_EX_GOURAUD = 2, BPR_EX_PERSP = 4, BPR_EX_PROJ = 8, BPR_EX_SPRITE = 16,
       BPR_EX_COVER = 32, BPR_EX_EDGES = 6, BPR_EX_WIDE = 512, BPR_EX_FLAT = 1024 };

/* One GPU vertex, 180 bytes, as shaders/ge.hlsl reads it. */
typedef struct {
    float pos[4];       /* clip space for a target tw x th pixels */
    float col[4];       /* 0..255 */
    float uv[2];        /* texels */
    float fog;
    float lin;          /* the software's sampling choice: bit 0 bilinear, bits 1-3 the mip
                           level, bits 4-7 the 1/16 toward the next; bit 8: the shader takes
                           it per pixel from sw (slope mode); bit 9: u and v over pq, per pixel */
    float sw;           /* the vertex's w, for slope mode */
    float pq;           /* texture projection's q, with lin's bit 9 (1 without) */
    bpr_exact ex;       /* a triangle's (flags 0 for the rest) */
} bpr_vert;

/* Most vertices bpr_triangles can write for `count` input vertices. */
#define BPR_TRIS_MAX(count) (12 * (count) + 12)    /* a covered triangle is a box: 6 */

/* Set by the backend: the shader takes the software's attributes and can test coverage
 * (drawing at 1x without MSAA), so BPR_EX_COVER may be used. */
extern int bpr_prims_cover;

/* Set by the backend with MSAA: triangles stay where the GE puts them (see tri() in prims.c). */
extern int bpr_prims_msaa;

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

/* Whether a through-mode primitive maps its texture one texel to one PSP pixel throughout
 * (each sprite or triangle; mirrored allowed, not turned or stretched), its texels' centres on
 * the pixels': where the GE's bilinear filter has (but for a sixteenth) nothing to blend, so a
 * picture drawn larger takes the nearest texel, as the PSP's pixels made larger. Sprites and
 * triangles only. */
int bpr_one_to_one(int prim, const psp_vertex *v, int count);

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
