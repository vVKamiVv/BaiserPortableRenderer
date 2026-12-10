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
 * is named by its vertex address, type and vertex count, and among
 * primitives with the same name by its order. keys_a / keys_b: one key per
 * primitive (bpr_prim_key); pair[i] gets the index in a, or -1. */
uint64_t bpr_prim_key(uint32_t vaddr, int prim, int count);
void bpr_pair(const uint64_t *keys_a, int na, const uint64_t *keys_b, int nb, int *pair);

#endif
