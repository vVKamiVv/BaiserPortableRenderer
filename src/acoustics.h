/* SPDX-License-Identifier: MPL-2.0 */
/* Geometry-aware reverb: the maths, without the GPU. backend.c keeps each frame's opaque 3D
 * triangles (screen position, 1 / w, and the position in view space, the camera at the origin);
 * bpr_room_estimate samples them through the screen as a ray from the camera would meet them,
 * and the reverb takes its size, openness and decay from that. */
#ifndef BPR_ACOUSTICS_H
#define BPR_ACOUSTICS_H

#include "bpr/bpr.h"

#include <stdint.h>

typedef struct {
    float sx, sy;       /* on screen, in pixels at the PSP's size */
    float iw;           /* 1 / clip w */
    float p[3];         /* view space, in metres */
} bpr_acv;

/* n triangles (3n vertices) on a width x height screen, sampled at 16 x 9 points: at each, the
 * nearest triangle's distance from the camera, interpolated as the GPU does (perspective
 * correct). A point with no triangle, or one past 100 m, is open. up (view space, any length;
 * NULL for none) is the world's up: a point whose nearest triangle faces it is floor, which
 * encloses nothing, so the room is the rest of the view (open ground under the sky is open),
 * unless floor fills all but an eighth of it (looking down: then floor counts as before). */
bpr_room bpr_room_estimate(const bpr_acv *v, int n, int width, int height, const float up[3]);

/* A reverb in the manner of Freeverb (Jezar at Dreampoint, public domain): eight combs and four
 * all-passes a channel, the combs' feedback set for the room's decay. */
typedef struct {
    float comb[2][8][2048], allp[2][4][640], damp[2][8];
    int ci[2][8], ai[2][4], rate;
} bpr_reverb_state;

/* send's stereo frames through the reverb for room r, added into mix (clipped to 16 bits). */
void bpr_reverb_run(bpr_reverb_state *s, bpr_room r, const int16_t *send, int16_t *mix, int frames, int rate);

#endif
