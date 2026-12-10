/* SPDX-License-Identifier: MPL-2.0 */
/* The maths of frames drawn between the game's (src/frames.c): matrices,
 * drawing a primitive again through other matrices, and pairing primitives
 * across two frames. */

#include "../src/frames.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* psprecomp's, which a host links: the same arithmetic as its render.c. */
int psp_project(const psp_xform *xf, const float c[4], psp_vertex *out) {
    if (c[3] <= 0) return 0;
    out->x = (int)floorf((c[0] * xf->xscale / c[3] + xf->xpos) * 16.0f + 0.375f - xf->offx * 16.0f);
    out->y = (int)floorf((c[1] * xf->yscale / c[3] + xf->ypos) * 16.0f + 0.375f - xf->offy * 16.0f);
    out->z = c[2] / c[3] * xf->zscale + xf->zpos;
    out->w = c[3];
    return 1;
}

float psp_fog(const psp_xform *xf, float vz) { return (vz + xf->fog_end) * xf->fog_slope; }

static int failures;

#define CHECK(cond, ...) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
                        fputc('\n', stderr); failures++; } } while (0)

static int near(const float *a, const float *b, int n, float eps) {
    for (int i = 0; i < n; i++)
        if (fabsf(a[i] - b[i]) > eps) return 0;
    return 1;
}

/* A turn of `deg` about y, scaled by s, then moved by (x, y, z). */
static void yrot(float deg, float s, float x, float y, float z, float m[12]) {
    const float r = deg * 3.14159265f / 180.0f, c = cosf(r) * s, n = sinf(r) * s;
    const float v[12] = { c, 0, -n, 0, s, 0, n, 0, c, x, y, z };
    memcpy(m, v, sizeof v);
}

int main(void) {
    float a[12], b[12], m[12], inv[12], id[12];
    const float I[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 };

    /* Products and inverses. */
    yrot(30, 2, 5, -3, 7, a);
    CHECK(bpr_mat_inv(a, inv), "invertible");
    bpr_mat_mul(a, inv, id);
    CHECK(near(id, I, 12, 1e-5f), "a times its inverse is the identity");
    yrot(-50, 1, 1, 2, 3, b);
    bpr_mat_mul(a, b, m);
    const float p[3] = { 1.5f, -2, 4 };
    float pb[3], pab[3], pm[3];
    for (int r = 0; r < 3; r++) pb[r] = b[r] * p[0] + b[3 + r] * p[1] + b[6 + r] * p[2] + b[9 + r];
    for (int r = 0; r < 3; r++) pab[r] = a[r] * pb[0] + a[3 + r] * pb[1] + a[6 + r] * pb[2] + a[9 + r];
    for (int r = 0; r < 3; r++) pm[r] = m[r] * p[0] + m[3 + r] * p[1] + m[6 + r] * p[2] + m[9 + r];
    CHECK(near(pm, pab, 3, 1e-4f), "a(b(p)) in one matrix");
    const float flat[12] = { 1, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0 };
    CHECK(!bpr_mat_inv(flat, inv), "a flat matrix has no inverse");

    /* Blends: the ends exactly, a turn half way round, scale and move linearly. */
    yrot(10, 1, 0, 0, 0, a);
    yrot(90, 3, 100, 0, -20, b);
    bpr_mat_blend(a, b, 0, m);
    CHECK(near(m, a, 12, 1e-5f), "t = 0 is a");
    bpr_mat_blend(a, b, 1, m);
    CHECK(near(m, b, 12, 1e-4f), "t = 1 is b");
    float want[12];
    yrot(50, 2, 50, 0, -10, want);
    bpr_mat_blend(a, b, 0.5f, m);
    CHECK(near(m, want, 12, 1e-4f), "half way: 50 degrees, scale 2, moved half");
    yrot(170, 1, 0, 0, 0, a);
    yrot(-170, 1, 0, 0, 0, b);
    yrot(180, 1, 0, 0, 0, want);
    bpr_mat_blend(a, b, 0.5f, m);
    CHECK(near(m, want, 12, 1e-4f), "the short way round, through 180");
    const float shear[12] = { 1, 0, 0, 1, 1, 0, 0, 0, 1, 4, 0, 0 };
    bpr_mat_blend(I, shear, 0.5f, m);
    const float half[12] = { 1, 0, 0, 0.5f, 1, 0, 0, 0, 1, 2, 0, 0 };
    CHECK(near(m, half, 12, 1e-6f), "a shear blends element by element");
    float mv, tn;
    yrot(0, 1, 0, 0, 0, a);
    yrot(0, 1, 30, 0, 0, b);
    bpr_mat_distance(a, b, &mv, &tn);
    CHECK(mv == 30 && tn == 0, "distance: moved 30, no turn (%f %f)", mv, tn);

    /* Through the same transform, a vertex comes out as the interpreter made it. */
    psp_xform xf;
    memset(&xf, 0, sizeof xf);
    yrot(20, 1, 3, -150, 40, xf.world);
    yrot(-35, 1, 0, 0, -600, xf.view);
    const float proj[16] = { 1.2f, 0, 0, 0, 0, 2.1f, 0, 0, 0, 0, -1.01f, -1, 0, 0, -20, 0 };
    memcpy(xf.proj, proj, sizeof proj);
    xf.xscale = 240; xf.yscale = -136; xf.zscale = 32767;
    xf.xpos = 2048; xf.ypos = 2048; xf.zpos = 32767;
    xf.offx = 1808; xf.offy = 1912;
    xf.fog_end = 900; xf.fog_slope = 0.002f;
    psp_vertex v[2];
    memset(v, 0, sizeof v);
    v[0].pos[0] = 10; v[0].pos[1] = 20; v[0].pos[2] = 30; v[0].rgba = 0x80112233u; v[0].u = 5;
    v[1].pos[0] = -700; v[1].pos[1] = 0; v[1].pos[2] = 0;
    psp_vertex o[2], o2[2];
    bpr_retransform(&xf, v, 2, 1, o);
    CHECK(!o[0].behind && o[0].rgba == 0x80112233u && o[0].u == 5, "colour and texture coordinate kept");
    float vw[3], vv[3];
    for (int r = 0; r < 3; r++) vw[r] = xf.world[r] * 10 + xf.world[3 + r] * 20 + xf.world[6 + r] * 30 + xf.world[9 + r];
    for (int r = 0; r < 3; r++) vv[r] = xf.view[r] * vw[0] + xf.view[3 + r] * vw[1] + xf.view[6 + r] * vw[2] + xf.view[9 + r];
    CHECK(o[0].fog == (vv[2] + 900) * 0.002f, "fog from view z");
    bpr_retransform(&xf, o, 2, 1, o2);
    CHECK(o2[0].x == o[0].x && o2[0].y == o[0].y && o2[0].z == o[0].z && !memcmp(o2[0].clip, o[0].clip, sizeof o[0].clip),
          "the same transform twice: the same bits");
    /* The camera moved: positions follow; fog off keeps the old factor. */
    xf.view[11] += 700;
    bpr_retransform(&xf, v, 2, 0, o2);
    CHECK(o2[0].x != o[0].x || o2[0].y != o[0].y, "a new view moves the vertex");
    CHECK(o2[0].fog == v[0].fog, "fog off: kept");

    /* Pairing: by address, type and count, then order. */
    const uint64_t ka[5] = { bpr_prim_key(0x100, 3, 6), bpr_prim_key(0x200, 3, 6), bpr_prim_key(0x100, 3, 6),
                             bpr_prim_key(0x300, 6, 2), bpr_prim_key(0x400, 3, 3) };
    const uint64_t kb[5] = { bpr_prim_key(0x200, 3, 6), bpr_prim_key(0x100, 3, 6), bpr_prim_key(0x100, 3, 6),
                             bpr_prim_key(0x100, 3, 6), bpr_prim_key(0x300, 6, 4) };
    int pair[5];
    bpr_pair(ka, 5, kb, 5, pair);
    CHECK(pair[0] == 1 && pair[1] == 0 && pair[2] == 2 && pair[3] == -1 && pair[4] == -1,
          "pairs %d %d %d %d %d", pair[0], pair[1], pair[2], pair[3], pair[4]);

    if (failures) printf("%d failures\n", failures);
    else printf("frames: all passed\n");
    return failures != 0;
}
