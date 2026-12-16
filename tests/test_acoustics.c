/* SPDX-License-Identifier: MPL-2.0 */
/* Geometry-aware reverb (src/acoustics.c): the room estimate from triangles in view space, and
 * the reverb's decay and openness. */

#include "../src/acoustics.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;

#define CHECK(cond, ...) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
                        fputc('\n', stderr); failures++; } } while (0)

/* The camera at the origin looking down +z, 90 degrees across 480 x 272. */
static bpr_acv proj(float x, float y, float z) {
    bpr_acv v = { 240 + 240 * x / z, 136 - 240 * y / z, 1 / z, { x, y, z } };
    return v;
}

static const float UP[3] = { 0, 1, 0 };   /* the camera level: the world's up is the view's +y */

static bpr_acv *g_v;
static int g_n;

static void tri(const float a[3], const float b[3], const float c[3]) {
    if (a[2] <= 0.05f || b[2] <= 0.05f || c[2] <= 0.05f) return;   /* behind the eye */
    g_v[3 * g_n] = proj(a[0], a[1], a[2]);
    g_v[3 * g_n + 1] = proj(b[0], b[1], b[2]);
    g_v[3 * g_n + 2] = proj(c[0], c[1], c[2]);
    g_n++;
}

/* A face of a box: origin o, edges u and e, cut into 16 x 16 cells so the ones in front stay. */
static void face(const float o[3], const float u[3], const float e[3]) {
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) {
            float p[4][3];
            for (int k = 0; k < 3; k++) {
                p[0][k] = o[k] + u[k] * i / 16 + e[k] * j / 16;
                p[1][k] = p[0][k] + u[k] / 16;
                p[2][k] = p[1][k] + e[k] / 16;
                p[3][k] = p[0][k] + e[k] / 16;
            }
            tri(p[0], p[1], p[2]);
            tri(p[0], p[2], p[3]);
        }
}

/* The reverb's energy from t0 to t1 seconds after a click, for a room of the given size. */
static float energy(float size, float decay, float open, float t0, float t1) {
    bpr_reverb_state *s = calloc(1, sizeof *s);
    const int rate = 44100, n = rate * 2;
    int16_t *send = calloc((size_t)n * 2, sizeof *send), *mix = calloc((size_t)n * 2, sizeof *mix);
    send[0] = send[1] = 20000;
    const bpr_room r = { size, open, decay };
    for (int f = 0; f < n; f += 735) bpr_reverb_run(s, r, send + 2 * f, mix + 2 * f, f + 735 <= n ? 735 : n - f, rate);
    double e = 0;
    for (int f = (int)(rate * t0); f < (int)(rate * t1); f++) e += (double)mix[2 * f] * mix[2 * f];
    free(s);
    free(send);
    free(mix);
    return (float)e;
}

static float tail(float decay, float open) { return energy(10, decay, open, 1.0f, 1.5f); }    /* 1.0 to 1.5 s */

/* ---- the world kept across frames (bpr_world) ---- */

static float *g_w;          /* world triangles, 9 floats each */
static int g_wn, g_wcap;

static void wtri(float ax, float ay, float az, float bx, float by, float bz, float cx, float cy, float cz) {
    if (g_wn >= g_wcap) {
        g_wcap = g_wcap ? 2 * g_wcap : 1024;
        g_w = realloc(g_w, sizeof *g_w * 9 * (size_t)g_wcap);
    }
    const float p[9] = { ax, ay, az, bx, by, bz, cx, cy, cz };
    memcpy(&g_w[9 * g_wn++], p, sizeof p);
}

/* An axis-aligned quad in the plane axis = at, from (a0, b0) to (a1, b1) in the next two axes
 * round, cut into n x n cells, two triangles each. */
static void wquad(int axis, float at, float a0, float b0, float a1, float b1, int n) {
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
            const float u0 = a0 + (a1 - a0) * i / n, u1 = a0 + (a1 - a0) * (i + 1) / n;
            const float v0 = b0 + (b1 - b0) * j / n, v1 = b0 + (b1 - b0) * (j + 1) / n;
            const float uv[4][2] = { { u0, v0 }, { u1, v0 }, { u1, v1 }, { u0, v1 } };
            float q[4][3];
            for (int k = 0; k < 4; k++) {
                q[k][axis] = at;
                q[k][(axis + 1) % 3] = uv[k][0];
                q[k][(axis + 2) % 3] = uv[k][1];
            }
            wtri(q[0][0], q[0][1], q[0][2], q[1][0], q[1][1], q[1][2], q[2][0], q[2][1], q[2][2]);
            wtri(q[0][0], q[0][1], q[0][2], q[2][0], q[2][1], q[2][2], q[3][0], q[3][1], q[3][2]);
        }
}

/* A camera at e looking down -z, 90 degrees, unit scale: the GE's view and projection. */
static void look(const float e[3], float view[12], float proj[16]) {
    const float v[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, -e[0], -e[1], -e[2] };
    const float p[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -1, 0, 0, 0, 0 };   /* w = -z */
    memcpy(view, v, sizeof v);
    memcpy(proj, p, sizeof p);
}

/* The room at e for the triangles in g_w, through a fresh cache. */
static bpr_room world_room(const float e[3], int *ok) {
    bpr_world *w = bpr_world_new(1 << 17);
    float view[12], proj[16];
    look(e, view, proj);
    bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);
    bpr_room r = { -1, -1, -1 };
    *ok = bpr_world_room(w, &r);
    bpr_world_free(w);
    return r;
}

static void world_tests(void) {
    const float eye[3] = { 0, 1.7f, 0 };
    int ok;
    bpr_room r;

    /* a closed room, 10 x 4 x 10 m: no ray gets out */
    g_wn = 0;
    wquad(1, 0, -5, -5, 5, 5, 8);           /* floor (y = 0; the quad spans z, x) */
    wquad(1, 4, -5, -5, 5, 5, 8);           /* ceiling */
    wquad(0, -5, 0, -5, 4, 5, 8);           /* walls (x = +-5 spanning y, z; z = +-5 spanning x, y) */
    wquad(0, 5, 0, -5, 4, 5, 8);
    wquad(2, -5, -5, 0, 5, 4, 8);
    wquad(2, 5, -5, 0, 5, 4, 8);
    r = world_room(eye, &ok);
    CHECK(ok && r.open == 0 && r.size > 2 && r.size < 6 && r.decay > 0.3f, "closed room: ok %d open %.2f size %.2f decay %.2f",
          ok, r.open, r.size, r.decay);
    const float closed_decay = r.decay;

    /* the same walls with no ceiling: open overhead */
    g_wn = 0;
    wquad(1, 0, -5, -5, 5, 5, 8);
    wquad(0, -5, 0, -5, 4, 5, 8);
    wquad(0, 5, 0, -5, 4, 5, 8);
    wquad(2, -5, -5, 0, 5, 4, 8);
    wquad(2, 5, -5, 0, 5, 4, 8);
    r = world_room(eye, &ok);
    CHECK(ok && r.open > 0.3f && r.open < 0.9f && r.decay < closed_decay, "roofless: open %.2f decay %.2f", r.open, r.decay);

    /* walls ahead and to the sides only (the camera looks along -z): behind it, never in view,
     * nothing is drawn. Under a ceiling that reads as a wall not drawn, not as open; without one,
     * as open sky. */
    for (int roofed = 0; roofed < 2; roofed++) {
        g_wn = 0;
        wquad(1, 0, -5, -5, 5, 5, 8);
        if (roofed) wquad(1, 4, -5, -5, 5, 5, 8);
        wquad(0, -5, 0, -5, 4, 5, 8);
        wquad(0, 5, 0, -5, 4, 5, 8);
        wquad(2, -5, -5, 0, 5, 4, 8);
        static float open_roofless;
        r = world_room(eye, &ok);
        if (!roofed) open_roofless = r.open;
        else CHECK(ok && r.open < 0.05f && open_roofless > 0.3f, "back unseen: roofed open %.2f, roofless %.2f", r.open,
                   open_roofless);
    }

    /* open ground: the floor encloses nothing */
    g_wn = 0;
    wquad(1, 0, -60, -60, 60, 60, 24);
    r = world_room(eye, &ok);
    CHECK(ok && r.open == 1 && r.decay == 0, "open ground: open %.2f decay %.2f", r.open, r.decay);
    {   /* the same ground seen by a camera pitched down 50 degrees that the game puts in the world
         * matrix: its space's +y is not up. Given the world's up it is open; taken as +y, not. */
        const float c = cosf(0.87f), sn = sinf(0.87f), up[3] = { 0, c, -sn };
        float *t = malloc(sizeof *t * 9 * (size_t)g_wn);
        for (int i = 0; i < 3 * g_wn; i++) {    /* about x by 50 degrees, round the eye */
            const float y = g_w[3 * i + 1] - eye[1], z = g_w[3 * i + 2];
            t[3 * i] = g_w[3 * i];
            t[3 * i + 1] = c * y + sn * z;
            t[3 * i + 2] = -sn * y + c * z;
        }
        const float id[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 }, pj[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -1, 0, 0, 0, 0 };
        bpr_world *w = bpr_world_new(1 << 14);
        bpr_world_update(w, t, NULL, g_wn, id, pj, up, 1);
        ok = bpr_world_room(w, &r);
        CHECK(ok && r.open == 1, "pitched camera, up given: open %.2f", r.open);
        bpr_world_clear(w);
        bpr_world_update(w, t, NULL, g_wn, id, pj, NULL, 1);
        ok = bpr_world_room(w, &r);
        CHECK(ok && r.open < 1, "pitched camera, up taken as +y: open %.2f", r.open);
        bpr_world_free(w);
        free(t);
    }

    /* a street: ground and two long walls 8 m apart */
    g_wn = 0;
    wquad(1, 0, -60, -60, 60, 60, 24);
    wquad(0, -4, 0, -60, 10, 60, 16);
    wquad(0, 4, 0, -60, 10, 60, 16);
    r = world_room(eye, &ok);
    CHECK(ok && r.open > 0.2f && r.open < 0.8f, "street: open %.2f", r.open);

    /* walls 150 m away read open: past 100 m nothing encloses */
    g_wn = 0;
    wquad(1, 0, -100, -100, 100, 100, 8);
    wquad(0, -150, 0, -150, 300, 150, 4);
    wquad(0, 150, 0, -150, 300, 150, 4);
    r = world_room(eye, &ok);
    CHECK(ok && r.open == 1, "far walls: open %.2f", r.open);

    /* too little kept: no answer */
    g_wn = 0;
    wquad(1, 4, -5, -5, 5, 5, 2);
    r = world_room(eye, &ok);
    CHECK(!ok, "8 triangles gave an answer");

    /* the cache: kept once, out of view kept, in view and not drawn let go, a new place, cap */
    {
        float view[12], proj[16];
        look(eye, view, proj);
        bpr_world *w = bpr_world_new(4096);
        g_wn = 0;
        wquad(2, -6, -3, 0, 3, 3, 4);       /* 32 in front (z = -6) */
        const int front = g_wn;
        wquad(2, 6, -3, 0, 3, 3, 4);        /* 32 behind */
        bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);
        bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);
        CHECK(bpr_world_count(w) == 2 * front, "drawn twice: %d kept, not %d", bpr_world_count(w), 2 * front);
        bpr_world_update(w, NULL, NULL, 0, view, proj, NULL, 1);
        CHECK(bpr_world_count(w) == g_wn - front, "nothing drawn: %d kept, not the %d out of view", bpr_world_count(w),
              g_wn - front);
        float nan9[9];
        for (int i = 0; i < 9; i++) nan9[i] = NAN;
        bpr_world_update(w, nan9, NULL, 1, view, proj, NULL, 1);
        CHECK(bpr_world_count(w) == g_wn - front, "a NaN triangle kept: %d", bpr_world_count(w));
        g_wn = 0;
        wquad(2, 6, -3, 4, 3, 7, 8);        /* 128 new ones, behind: a new place */
        CHECK(bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1) == 1 && bpr_world_count(w) == g_wn,
              "new place: %d kept, not %d", bpr_world_count(w), g_wn);
        bpr_world_free(w);

        w = bpr_world_new(64);
        g_wn = 0;
        wquad(2, 6, -3, 0, 3, 3, 4);        /* 32 (drawn twice: they stay), then 40 others, behind: 8 of the first go */
        bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);
        bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);
        g_wn = 0;
        wquad(2, 6, -3, 4, 3, 7, 4);
        for (int i = 0; i < 8; i++) wtri(0, 0, 9.0f + i, 1, 0, 9.0f + i, 0, 1, 9.0f + i);
        bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);
        CHECK(bpr_world_count(w) == 64, "cap 64: %d kept", bpr_world_count(w));
        bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);         /* the 40 again: all still kept */
        CHECK(bpr_world_count(w) == 64, "cap 64, drawn again: %d kept", bpr_world_count(w));
        g_wn = 0;                           /* something drawn once and not again goes, out of view or not */
        wtri(0, 0, 20, 1, 0, 20, 0, 1, 20);
        bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);
        const int with = bpr_world_count(w);
        bpr_world_update(w, NULL, NULL, 0, view, proj, NULL, 1);
        bpr_world_update(w, NULL, NULL, 0, view, proj, NULL, 1);
        CHECK(bpr_world_count(w) == with - 1, "drawn once: %d kept, not %d", bpr_world_count(w), with - 1);
        bpr_world_free(w);
        CHECK(!bpr_world_new(8) && !bpr_world_new(-1), "a tiny cache made");
        bpr_world_free(NULL);
    }

    /* the camera in the world matrix (view identity): a closed room drawn from the eye, then
     * from 1.5 m on and turned 40 degrees, only what lies ahead. The camera's move is found and
     * the room stays whole and closed; a frame of other models is a new place. */
    {
        g_wn = 0;
        wquad(1, 0, -5, -5, 5, 5, 8);
        wquad(1, 4, -5, -5, 5, 5, 8);
        wquad(2, -5, -5, 0, 5, 4, 8);
        wquad(2, 5, -5, 0, 5, 4, 8);
        wquad(0, -5, 0, -5, 4, 5, 8);
        wquad(0, 5, 0, -5, 4, 5, 8);
        const int all = g_wn;
        float *fr = malloc(sizeof *fr * 9 * (size_t)all), *lo = malloc(sizeof *lo * 9 * (size_t)all);
        const float id[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 }, proj[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -1, 0, 0, 0, 0 };
        bpr_world *w = bpr_world_new(1 << 14);
        for (int pass = 0; pass < 3; pass++) {
            const float a = pass ? 0.7f : 0, e[3] = { pass ? 1.5f : 0, 1.7f, pass ? 1.0f : 0 }, c = cosf(a), sn = sinf(a);
            int n = 0;
            for (int t = 0; t < all; t++) {
                float q[9], cz = 0;
                for (int v = 0; v < 3; v++) {   /* into the camera's space: turned by -a about y */
                    const float *p = &g_w[9 * t + 3 * v], d[3] = { p[0] - e[0], p[1] - e[1], p[2] - e[2] };
                    q[3 * v] = c * d[0] - sn * d[2];
                    q[3 * v + 1] = d[1];
                    q[3 * v + 2] = sn * d[0] + c * d[2];
                    cz += q[3 * v + 2];
                }
                if (pass && cz > 0) continue;   /* behind the camera: not drawn */
                memcpy(&fr[9 * n], q, sizeof q);
                memcpy(&lo[9 * n], &g_w[9 * t], sizeof q);
                if (pass == 2) lo[9 * n] += 100;    /* other models */
                n++;
            }
            const int cut = bpr_world_update(w, fr, lo, n, id, proj, NULL, 1);
            ok = bpr_world_room(w, &r);
            if (pass == 1)
                CHECK(!cut && n < all && bpr_world_count(w) > all * 95 / 100 && bpr_world_count(w) <= all && ok && r.open < 0.05f,
                      "camera in the world: cut %d, %d of %d drawn, %d kept, open %.2f", cut, n, all, bpr_world_count(w), r.open);
            if (pass == 2) CHECK(cut, "camera in the world: other models not a new place");
        }
        bpr_world_free(w);
        free(fr);
        free(lo);
    }

    /* speed: 60,000 triangles round the camera */
    {
        g_wn = 0;
        srand(7);
        wquad(1, 0, -50, -50, 50, 50, 64);  /* 8192 */
        while (g_wn < 60000) {
            const float x = (float)(rand() % 2000) / 10 - 100, z = (float)(rand() % 2000) / 10 - 100, y = (float)(rand() % 100) / 10;
            wtri(x, y, z, x + 1, y, z, x, y + 1, z + 0.5f);
        }
        float view[12], proj[16];
        look(eye, view, proj);
        bpr_world *w = bpr_world_new(1 << 17);
        bpr_world_update(w, g_w, NULL, g_wn, view, proj, NULL, 1);
        const clock_t c0 = clock();
        for (int i = 0; i < 10; i++) bpr_world_update(w, g_w, g_w, g_wn, view, proj, NULL, 1);   /* matched as well */
        const clock_t c1 = clock();
        for (int i = 0; i < 10; i++) bpr_world_room(w, &r);
        const double up = (double)(c1 - c0) * 1000.0 / CLOCKS_PER_SEC / 10, ray = (double)(clock() - c1) * 1000.0 / CLOCKS_PER_SEC / 10;
        printf("world: %d triangles kept and drawn again %.2f ms, 128 rays %.2f ms\n", g_wn, up, ray);   /* timing: shown, not checked */
        bpr_world_free(w);
    }
    free(g_w);
}

int main(void) {
    world_tests();
    g_v = malloc(sizeof *g_v * 3 * 20000);

    /* Nothing: all open, no reverb. */
    bpr_room r = bpr_room_estimate(g_v, 0, 480, 272, UP);
    CHECK(r.open == 1 && r.size == 0 && r.decay == 0, "empty: open %g size %g decay %g", r.open, r.size, r.decay);

    /* A slanted wall, z = 10 + x / 2: each sample's distance as a ray meets the plane. */
    g_n = 0;
    {
        const float a[3] = { -19, -15, 0.5f }, b[3] = { 25, -15, 22.5f }, c[3] = { 25, 15, 22.5f }, d[3] = { -19, 15, 0.5f };
        tri(a, b, c);
        tri(a, c, d);
    }
    r = bpr_room_estimate(g_v, g_n, 480, 272, UP);
    double want = 0;
    for (int j = 0; j < 9; j++)
        for (int i = 0; i < 16; i++) {
            const double dx = ((i + 0.5) * 30 - 240) / 240.0, dy = (136 - (j + 0.5) * 272 / 9.0) / 240.0;
            want += 10 / (1 - 0.5 * dx) * sqrt(1 + dx * dx + dy * dy);
        }
    want /= 144;
    CHECK(r.open == 0 && fabs(r.size - want) < 1e-3 * want, "slanted wall: open %g size %g, want %g", r.open, r.size, want);

    /* A closed box, 20 x 10 x 20 m, the camera at its centre: nothing open, a long decay. */
    g_n = 0;
    {
        const float o1[3] = { -10, -5, -10 }, x[3] = { 20, 0, 0 }, y[3] = { 0, 10, 0 }, z[3] = { 0, 0, 20 };
        const float o2[3] = { -10, -5, 10 }, o3[3] = { -10, 5, -10 }, o4[3] = { 10, -5, -10 };
        face(o1, x, y);         /* behind */
        face(o2, x, y);         /* in front */
        face(o1, x, z);         /* floor */
        face(o3, x, z);         /* ceiling */
        face(o1, y, z);         /* left */
        face(o4, y, z);         /* right */
    }
    const bpr_room box = bpr_room_estimate(g_v, g_n, 480, 272, UP);
    CHECK(box.open == 0 && box.size >= 9 && box.size <= 14.2f && box.decay > 1,
          "box: open %g size %g decay %g", box.open, box.size, box.decay);

    /* Open ground: a floor 1.6 m down to 60 m away; above the horizon is open. Floor encloses
     * nothing, so it is all open; without up, the floor counts as a wall, half the view. */
    g_n = 0;
    {
        const float o[3] = { -60, -1.6f, 0.1f }, x[3] = { 120, 0, 0 }, z[3] = { 0, 0, 60 };
        face(o, x, z);
    }
    const bpr_room ground = bpr_room_estimate(g_v, g_n, 480, 272, UP);
    CHECK(ground.open == 1 && ground.decay == 0, "ground: open %g size %g decay %g", ground.open, ground.size, ground.decay);
    const bpr_room ground_noup = bpr_room_estimate(g_v, g_n, 480, 272, NULL);
    CHECK(ground_noup.open > 0.5f && ground_noup.open < 0.6f && ground_noup.decay < box.decay,
          "ground, no up: open %g size %g decay %g (box %g)", ground_noup.open, ground_noup.size, ground_noup.decay, box.decay);
    /* A zero or NaN up finds no floor: the same as none. */
    {
        const float zero[3] = { 0, 0, 0 }, nan_up[3] = { NAN, 1, 0 };
        const bpr_room z = bpr_room_estimate(g_v, g_n, 480, 272, zero), w = bpr_room_estimate(g_v, g_n, 480, 272, nan_up);
        CHECK(z.open == ground_noup.open && z.size == ground_noup.size && w.open == ground_noup.open && w.size == ground_noup.size,
              "zero or NaN up: %g %g, %g %g", z.open, z.size, w.open, w.size);
    }
    /* The camera pitched 30 degrees down (up then leans toward the view's -z): still floor. */
    {
        const float pitched[3] = { 0, 0.866f, -0.5f };
        const bpr_room q = bpr_room_estimate(g_v, g_n, 480, 272, pitched);
        CHECK(q.open == 1, "ground, pitched up vector: open %g", q.open);
    }
    /* Upside down (up is the view's -y): the ground faces away from up, so it is a ceiling. */
    {
        const float down[3] = { 0, -1, 0 };
        const bpr_room q = bpr_room_estimate(g_v, g_n, 480, 272, down);
        CHECK(q.open > 0.5f && q.open < 0.6f, "ground as a ceiling: open %g", q.open);
    }

    /* A street: the ground and a wall either side, 6 m apart and 8 m high, 40 m long; the sky
     * above open. Between ground (open) and a box (closed). */
    g_n = 0;
    {
        const float o[3] = { -3, -1.6f, 0.1f }, x[3] = { 6, 0, 0 }, z[3] = { 0, 0, 40 }, y[3] = { 0, 8, 0 };
        const float ol[3] = { -3, -1.6f, 0.1f }, orr[3] = { 3, -1.6f, 0.1f };
        face(o, x, z);
        face(ol, y, z);
        face(orr, y, z);
    }
    const bpr_room street = bpr_room_estimate(g_v, g_n, 480, 272, UP);
    CHECK(street.open > 0.05f && street.open < 0.95f && street.decay > 0 && street.decay < box.decay,
          "street: open %g size %g decay %g (box %g)", street.open, street.size, street.decay, box.decay);

    /* Looking down at the ground from 1.6 m: floor fills the view, so it counts (not all open). */
    g_n = 0;
    {
        const float o[3] = { -40, -40, 1.6f }, x[3] = { 80, 0, 0 }, y[3] = { 0, 80, 0 };
        face(o, x, y);          /* the plane z = 1.6 in front of a camera looking straight down */
    }
    {
        const float up_back[3] = { 0, 0, -1 };   /* looking down: the world's up points back at the camera */
        const bpr_room q = bpr_room_estimate(g_v, g_n, 480, 272, up_back);
        CHECK(q.open == 0 && q.size > 1.5f, "looking down: open %g size %g", q.open, q.size);
    }
    /* The eighth: floor over all but the top two rows (32 of 144 points not floor) is skipped, so
     * all open; over all but the top row (16, under an eighth) it counts. Up points back at the
     * camera, which looks straight down at the plane z = 1.6 m. */
    {
        const float up_back[3] = { 0, 0, -1 };
        for (int keep = 2; keep >= 1; keep--) {
            g_n = 0;
            const float sy_top = 272.0f * keep / 9;             /* the plane's top edge on screen */
            const float yt = (136 - sy_top) / 240.0f * 1.6f;     /* y at the plane for that row */
            const float o[3] = { -40, -40, 1.6f }, x[3] = { 80, 0, 0 }, y[3] = { 0, 40 + yt, 0 };
            face(o, x, y);
            const bpr_room q = bpr_room_estimate(g_v, g_n, 480, 272, up_back);
            if (keep == 2) CHECK(q.open == 1, "floor but two rows: open %g", q.open);
            else CHECK(fabsf(q.open - 16.0f / 144) < 1e-4f, "floor but one row: open %g", q.open);
        }
    }

    /* A slope steeper than 45 degrees, facing up, is a wall, not floor: z = 10 + y / 2, 63 degrees
     * from level, its near side toward the camera, up to y = 2 (the top third of the view open, so
     * the eighth doesn't count the floor anyway); the same as with no up. */
    g_n = 0;
    {
        const float a[3] = { -30, -6, 7 }, b[3] = { 30, -6, 7 }, c[3] = { 30, 2, 11 }, d[3] = { -30, 2, 11 };
        tri(a, b, c);
        tri(a, c, d);
    }
    {
        const bpr_room q = bpr_room_estimate(g_v, g_n, 480, 272, UP);
        const bpr_room q0 = bpr_room_estimate(g_v, g_n, 480, 272, NULL);
        CHECK(q.open == q0.open && q.size == q0.size && q.open > 0.1f && q.open < 0.6f,
              "steep slope: open %g size %g, as a wall %g %g", q.open, q.size, q0.open, q0.size);
    }

    /* The slanted wall wound the other way round: the same. */
    {
        const float a[3] = { -19, -15, 0.5f }, b[3] = { 25, -15, 22.5f }, c[3] = { 25, 15, 22.5f }, d[3] = { -19, 15, 0.5f };
        g_n = 0;
        tri(a, c, b);
        tri(a, d, c);
    }
    r = bpr_room_estimate(g_v, g_n, 480, 272, UP);
    CHECK(r.open == 0 && fabs(r.size - want) < 1e-3 * want, "slanted wall, wound back: size %g, want %g", r.size, want);

    /* Triangles off screen, huge, degenerate or NaN: left out, the room as it was; no screen: open. */
    {
        bpr_acv bad[12];
        for (int i = 0; i < 12; i++) bad[i] = proj(1, 1, 5);
        bad[0].sx = bad[2].sx = -1e10f;                  /* off screen to the left, not degenerate */
        bad[1].sx = -1e10f - 1000.0f;
        bad[2].sy = 1000.0f;
        bad[3].sx = 1e30f, bad[4].sy = 1e30f;          /* the area overflows */
        bad[6].sx = NAN;                                 /* NaN */
        /* 9..11: all at one point, degenerate */
        const bpr_room q = bpr_room_estimate(bad, 4, 480, 272, UP);
        CHECK(q.open == 1 && q.decay == 0, "bad triangles: open %g decay %g", q.open, q.decay);
        const bpr_room z = bpr_room_estimate(g_v, g_n, 0, 272, UP);
        CHECK(z.open == 1, "no screen: open %g", z.open);
    }

    /* The worst case: 20000 triangles over every sample point, more than the budget of tests a
     * frame; the estimate stops there with what it has, and still sees the wall. */
    {
        const float a[3] = { -100, -100, 10 }, b[3] = { 300, -100, 10 }, c[3] = { -100, 300, 10 };
        g_n = 0;
        for (int i = 0; i < 20000; i++) tri(a, b, c);
        const clock_t t0 = clock();
        const bpr_room w = bpr_room_estimate(g_v, g_n, 480, 272, UP);
        const double ms = (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC;
        CHECK(g_n == 20000 && w.open == 0 && w.size >= 10 && w.size < 14.2f, "worst case: open %g size %g", w.open, w.size);
        printf("worst case: %.1f ms\n", ms);
    }

    /* The reverb: a long decay still sounds after a second, a short one doesn't; open, nothing. */
    const float hall = tail(3, 0), small = tail(0.5f, 0), none = tail(3, 1);
    CHECK(hall > 100 * small && hall > 1e4f, "tail: 3 s %g, 0.5 s %g", hall, small);
    CHECK(none == 0, "open: %g", none);
    CHECK(tail(0, 0) == 0, "no decay: %g", tail(0, 0));
    {   /* how loud, by the room constant: a small closed room well above a big half-open space */
        const float house = energy(6.6f, 0.9f, 0, 0, 0.5f), village = energy(35, 1.3f, 0.55f, 0, 0.5f);
        CHECK(house > 30 * village && village > 0, "level: closed 6.6 m %g, half-open 35 m %g", house, village);
    }
    {
        bpr_reverb_state *s = calloc(1, sizeof *s);
        int16_t a[4] = { 1000, 1000, 0, 0 }, m[4] = { 0, 0, 0, 0 };
        bpr_reverb_run(s, box, a, m, 2, 0);             /* no rate: nothing */
        bpr_reverb_run(s, box, a, m, -1, 44100);        /* no frames: nothing */
        CHECK(!m[0] && !m[1] && !m[2] && !m[3], "rate 0 or no frames touched the mix");
        int16_t *big = calloc(44100 * 2, sizeof *big), *out = calloc(44100 * 2, sizeof *out);
        for (int f = 0; f < 44100; f++) big[2 * f] = big[2 * f + 1] = (int16_t)(f & 1 ? 32767 : -32768);
        const bpr_room nan_open = { 10, NAN, 3 }, inf_decay = { 10, 0, INFINITY }, huge = { 10, 0, 1e30f };
        int quiet = 1;
        bpr_reverb_run(s, nan_open, big, out, 44100, 44100);      /* NaN open: open, nothing */
        for (int i = 0; i < 44100 * 2; i++) quiet &= out[i] == 0;
        CHECK(quiet, "NaN open added sound");
        bpr_reverb_run(s, inf_decay, big, out, 44100, 44100);     /* infinite decay: none */
        quiet = 1;
        for (int i = 0; i < 44100 * 2; i++) quiet &= out[i] == 0;
        CHECK(quiet, "infinite decay added sound");
        bpr_reverb_run(s, huge, big, out, 44100, 44100);          /* full scale, feedback held below 1 */
        int sound = 0;
        for (int i = 0; i < 44100 * 2; i++) sound |= out[i] != 0;
        CHECK(sound, "huge decay: no sound");
        free(big);
        free(out);
        free(s);
    }
    for (int k = 0; k < 2; k++) {
        /* 48 and 96 kHz: the eight combs keep delays of their own. Were they all held at the buffer's
         * end (2048 samples), the tail would repeat itself every 2048 samples. */
        const int rate = k ? 96000 : 48000, n = rate;
        bpr_reverb_state *s = calloc(1, sizeof *s);
        int16_t *send = calloc((size_t)n * 2, sizeof *send), *mix = calloc((size_t)n * 2, sizeof *mix);
        send[0] = send[1] = 20000;
        const bpr_room r = { 10, 0, 2 };
        bpr_reverb_run(s, r, send, mix, n, rate);
        double xy = 0, xx = 0, yy = 0;
        for (int f = 4096; f < 4096 + 16384; f++) {
            const double x = mix[2 * f], y = mix[2 * (f + 2048)];
            xy += x * y, xx += x * x, yy += y * y;
        }
        const double c = xx > 0 && yy > 0 ? xy / sqrt(xx * yy) : 1;
        printf("reverb at %d Hz: the tail against itself 2048 samples on: %.2f\n", rate, c);
        CHECK(xx > 0 && c < 0.5, "%d Hz: the tail repeats every 2048 samples (%.2f)", rate, c);
        free(s);
        free(send);
        free(mix);
    }

    {   /* a model at the eye is a sky that follows the camera; one a step away, or the camera put
         * in the world matrix (view identity) with the model elsewhere, is not */
        const float e[3] = { 3, 2, -7 };
        float view[12], proj[16];
        look(e, view, proj);
        const float sky[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 3, 2, -7 }, wall[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 3, 2, -9 };
        const float ident[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 }, at0[12] = { 2, 0, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0 };
        CHECK(bpr_room_at_eye(view, sky, 1), "a model at the eye");
        CHECK(!bpr_room_at_eye(view, wall, 1), "a model 2 m ahead");
        CHECK(bpr_room_at_eye(ident, at0, 0.01f), "camera in the world matrix, a sky there (scaled)");
        CHECK(!bpr_room_at_eye(ident, wall, 0.01f), "camera in the world matrix, a model 9 cm off");
    }

    free(g_v);
    if (failures) printf("%d failures\n", failures);
    else printf("acoustics: all passed\n");
    return failures != 0;
}
