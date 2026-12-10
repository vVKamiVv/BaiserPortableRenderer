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

static float tail(float decay, float open) {
    bpr_reverb_state *s = calloc(1, sizeof *s);
    const int rate = 44100, n = rate * 2;
    int16_t *send = calloc((size_t)n * 2, sizeof *send), *mix = calloc((size_t)n * 2, sizeof *mix);
    send[0] = send[1] = 20000;
    const bpr_room r = { 10, open, decay };
    for (int f = 0; f < n; f += 735) bpr_reverb_run(s, r, send + 2 * f, mix + 2 * f, f + 735 <= n ? 735 : n - f, rate);
    double e = 0;
    for (int f = rate; f < rate * 3 / 2; f++) e += (double)mix[2 * f] * mix[2 * f];   /* 1.0 to 1.5 s */
    free(s);
    free(send);
    free(mix);
    return (float)e;
}

int main(void) {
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

    free(g_v);
    if (failures) printf("%d failures\n", failures);
    else printf("acoustics: all passed\n");
    return failures != 0;
}
