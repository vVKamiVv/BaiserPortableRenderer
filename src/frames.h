/* SPDX-License-Identifier: MPL-2.0 */
/* Frames drawn again between the game's: the maths, without the GPU. A
 * recorded transformed primitive keeps its model-space vertices and its
 * transform, so it can be drawn again through other matrices: the camera
 * moved on by the game's own rule (a host's camera hook), or matrices half
 * way between two frames (interpolation). backend.c records and draws. */
#ifndef BPR_FRAMES_H
#define BPR_FRAMES_H

#include "psprecomp/render.h"

#include <stdint.h>

/* 4x3 matrices in the GE's order: three axis columns, then the translation.
 * out = a then b applied: a(b(p)). out may not alias a or b. */
void bpr_mat_mul(const float a[12], const float b[12], float out[12]);
/* The inverse; returns 0 (out unset) when m has no inverse. */
int bpr_mat_inv(const float m[12], float out[12]);
/* Between a (t = 0) and b (t = 1): rotation by quaternion, scale and
 * translation linearly. Matrices that aren't a rotation and a scale per axis
 * (a mirror, a shear) are blended element by element. */
void bpr_mat_blend(const float a[12], const float b[12], float t, float out[12]);
/* How far apart two matrices are: the largest difference in translation, in
 * the matrices' units, and in an axis column. For telling a cut from motion. */
void bpr_mat_distance(const float a[12], const float b[12], float *move, float *turn);

/* A transformed primitive's vertices `in` drawn through `xf` instead of the
 * transform they came with: model positions transformed and projected as
 * psprecomp's interpreter does, fog computed again when `fog` is on. Colours,
 * texture coordinates and the rest stay. */
void bpr_retransform(const psp_xform *xf, const psp_vertex *in, int n, int fog, psp_vertex *out);

/* Pairs each primitive of frame b with the same one in frame a. A primitive
 * is named by a key, and among primitives with the same key by its order.
 * keys_a / keys_b: one key per primitive; pair[i] gets the index in a, or -1.
 * xy_a / xy_b (or NULL): each primitive's first vertex, x then y. Among 2D
 * primitives with the same key (the same picture several times: tiles,
 * repeated letters), b's k-th is paired with a's (k + s)-th, for the shift s
 * whose pairs moved least by their median: s from min(0, na' - nb') - 1 to
 * max(0, na' - nb') + 1, na' and nb' the copies in each frame; a tie keeps the
 * smaller shift. One tile scrolled out at the front pairs the rest each with
 * itself, not with its neighbour; one copy far off doesn't shift the rest.
 * Such a copy that moved more than 2 pixels keeps its pair only when the 2D
 * primitive drawn just before or after it in b moved by the same offset:
 * letters of text rewritten in place (a menu's help line) land at other
 * copies' places, and a row or panel that moves, moves together. A picture
 * drawn once in each frame keeps its pair however it moved.
 * A transformed primitive's key (bpr_prim_key) is its vertex address, type and
 * vertex count: its model's vertices stay where they are. A 2D (through-mode)
 * one's (bpr_prim_key_2d) is its picture: type, count, texture address (0 when
 * untextured), and each vertex's texture coordinates and colour, but not its
 * position. 2D vertices are mostly written each frame into reused memory, so
 * one sprite more or fewer drawn before it (a blinking colon in a clock) puts
 * another sprite at its address. The same picture moved keeps its key. The
 * two kinds of key never match each other. */
uint64_t bpr_prim_key(uint32_t vaddr, int prim, int count);
uint64_t bpr_prim_key_2d(int prim, const psp_vertex *v, int count, uint32_t tex);
void bpr_pair(const uint64_t *keys_a, int na, const uint64_t *keys_b, int nb, const int *xy_a, const int *xy_b,
              int *pair);

/* After bpr_pair: which of b's 2D primitives moved from their pair in a
 * (moved_b, 1 or 0), and the pairs of those that were still before and moved
 * more than 8 pixels, unpaired: such a jump from rest is drawn as in b. A
 * game's menu cursor or highlight jumps from one row to the next; a panel
 * sliding or a row scrolling was already moving and is drawn between its
 * places, and so is a wobble of a pixel or two (a background drawn as tiles
 * that each move a little: snapping some of them would open seams). moved_a: the
 * same for a against the frame before it, or NULL (nothing was moving). */
void bpr_pair_starts(const uint64_t *keys_b, int nb, const int *xy_a, const int *xy_b, const unsigned char *moved_a,
                     unsigned char *moved_b, int *pair);

/* The lowest row and the leftmost and rightmost columns a primitive's vertices
 * reach, in pixels, within the box x0..x1, y0..y1: an edge on a row's top or a
 * column's left leaves it (not for lines); a vertex behind the eye reaches the
 * box's edges. */
void bpr_reach(const psp_vertex *v, int count, int lines, int x0, int y0, int x1, int y1,
               int *left, int *right, int *bottom);
/* The box a draw that doesn't reach past the stride is cut to, in pixels,
 * inclusive (x0, y0, x1, y1): the scissor from 0, cut at the right and bottom
 * its vertices reach, at stride - 1 and at the target's last row. Returns 0,
 * box unset, when the scissor is empty there. */
int bpr_plain_box(const psp_vertex *v, int count, int prim, const psp_draw_state *st, int stride, int rows,
                  int box[4]);

/* A 2D (through-mode) primitive between its place in frame a (va) and in
 * frame b (vb), t of the way, into out: returns 1. Returns 0, out unset, when
 * it is not the same picture moved, so it is drawn as in b: a corner moved
 * more than 64 pixels (the k-th copy of a picture is now another copy, far
 * off), or a texture coordinate or colour differs (pairs made by
 * bpr_prim_key_2d share them unless two keys collide). A picture that
 * scrolls by its texture coordinates is drawn as in b: moving its corners
 * would stretch it. */
int bpr_lerp_2d(const psp_vertex *va, const psp_vertex *vb, int n, float t, psp_vertex *out);

#endif
