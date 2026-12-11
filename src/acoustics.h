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

/* Whether a model drawn through view (the GE's order, in the game's units; s metres to a unit) and
 * world sits with its origin at the eye, within a centimetre: a sky that follows the camera, as
 * games draw theirs (God of War: a dome a few metres round, depth written), not part of a room. A
 * room kept from it would close every ray. */
int bpr_room_at_eye(const float view[12], const float world[12], float s);

/* The world as the game has drawn it, kept across frames, and rays cast through it from the
 * camera in every direction: the room heard where the camera is, sky overhead and walls behind it
 * included, which a sample of the view alone can't see. Triangles are in world space, in metres;
 * the world's up is +y, as the PSP's games build theirs. */
typedef struct bpr_world bpr_world;

/* A cache of at most cap triangles (NULL if out of memory); bpr_world_free(NULL) does nothing. */
bpr_world *bpr_world_new(int cap);
void bpr_world_free(bpr_world *w);
void bpr_world_clear(bpr_world *w);
int bpr_world_count(const bpr_world *w);

/* A frame's opaque triangles (tri: 9 floats each, world space in metres; NaN, infinite or huge
 * ones left out), drawn through view and proj (the GE's order, column by column, in the game's
 * units; s metres to a unit). A triangle drawn again is kept once. One kept but not drawn this
 * frame while it lies in view is gone (moved, or taken away) and is let go; one out of view
 * stays. A frame that draws at least 64 triangles of which under a tenth are kept already is a
 * new place (a cut, a load): what was kept is let go. Past cap, those drawn longest ago go.
 * Returns 1 if the frame was a new place.
 * local (or NULL): the same triangles in model space (9 floats each, before the world matrix).
 * A game that puts the camera in the world matrix (its view identity) draws a still room at new
 * world places as the camera moves: the triangles drawn once in both this frame and the last,
 * matched by their model space positions, give the camera's move (the rigid move most of them
 * agree on), and the frame is taken back by it. No such move after a frame that had one: a new
 * place. A model drawn again within a quarter metre of where it was kept is the one kept; one
 * drawn in a single update and not the next (it moves on its own) is let go.
 * up (or NULL: +y): the world's up in the frame's space (where a draw's world matrix takes a
 * model's +y, as the PSP's games build their models); surfaces facing it are floor, which
 * encloses nothing. */
int bpr_world_update(bpr_world *w, const float *tri, const float *local, int n, const float view[12], const float proj[16],
                     const float up[3], float s);

/* The room at the camera of the last update: 128 rays in every direction, through the kept
 * triangles out to 100 m. A ray that meets a surface facing up (within 45 degrees) has met the
 * floor, which encloses nothing, and is left out. Of the rest, one that meets nothing is open where
 * the game showed that way (in view at an update since a new place); one never in view counts by
 * how much of the sky is open overhead (rays within 45 degrees of up meeting a surface that faces
 * down are a roof): under one it more likely meets a wall the game hasn't drawn. The others' mean
 * distance is the size. Returns 0, leaving *r, while fewer than 32 triangles are
 * kept or the camera is unknown. */
int bpr_world_room(bpr_world *w, bpr_room *r);

/* A reverb in the manner of Freeverb (Jezar at Dreampoint, public domain): eight combs and four
 * all-passes a channel, the combs' feedback set for the room's decay. */
typedef struct {
    float comb[2][8][2048], allp[2][4][640], damp[2][8];
    int ci[2][8], ai[2][4], rate;
} bpr_reverb_state;

/* send's stereo frames through the reverb for room r, added into mix (clipped to 16 bits). */
void bpr_reverb_run(bpr_reverb_state *s, bpr_room r, const int16_t *send, int16_t *mix, int frames, int rate);

#endif
