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
    bpr_pair(ka, 5, kb, 5, NULL, NULL, pair);
    CHECK(pair[0] == 1 && pair[1] == 0 && pair[2] == 2 && pair[3] == -1 && pair[4] == -1,
          "pairs %d %d %d %d %d", pair[0], pair[1], pair[2], pair[3], pair[4]);

    /* 2D between two frames: only the same picture moved. */
    psp_vertex sa[2] = { 0 }, sb[2], sm[2];
    sa[0].x = 100 * 16; sa[0].y = 50 * 16; sa[1].x = 116 * 16; sa[1].y = 66 * 16;
    sa[0].u = 32; sa[0].v = 0; sa[1].u = 48; sa[1].v = 16;
    sa[0].rgba = sa[1].rgba = 0xFFFFFFFF;
    memcpy(sb, sa, sizeof sb);
    sb[0].x += 8 * 16; sb[1].x += 8 * 16;
    CHECK(bpr_lerp_2d(sa, sb, 2, 0.5f, sm) && sm[0].x == 104 * 16 && sm[1].x == 120 * 16 && sm[0].y == sa[0].y &&
          sm[0].u == 32 && sm[1].u == 48, "the same sprite 8 px on: half way, its texture kept (%d %d)", sm[0].x, sm[1].x);
    sb[0].u = 40; sb[1].u = 56;         /* the next glyph written where the last one was */
    CHECK(!bpr_lerp_2d(sa, sb, 2, 0.5f, sm), "another picture at the same address: drawn as in b");
    memcpy(sb, sa, sizeof sb);          /* a background piece that scrolls: corner and texture move together */
    sb[1].x -= 4 * 16; sb[1].u -= 4;
    CHECK(!bpr_lerp_2d(sa, sb, 2, 0.5f, sm), "scrolled by its texture coordinates: drawn as in b");
    memcpy(sb, sa, sizeof sb);
    sb[0].x += 65 * 16; sb[1].x += 65 * 16;
    CHECK(!bpr_lerp_2d(sa, sb, 2, 0.5f, sm), "a jump of 65 px: drawn as in b");
    memcpy(sb, sa, sizeof sb);
    sb[0].x += 2 * 16; sb[1].x += 2 * 16; sb[0].rgba = sb[1].rgba = 0xFF00FFFF;
    CHECK(!bpr_lerp_2d(sa, sb, 2, 0.5f, sm), "another colour: drawn as in b");

    /* 2D pairs by picture, not address: a clock's colon gone before "ll" in a reused buffer. */
    psp_vertex gl[4][2] = { 0 };
    const float gu[4] = { 80, 48, 48, 72 };     /* ':', 'l', 'l', 's' in a font texture */
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 2; k++) {
            gl[i][k].x = (40 + 8 * i + 8 * k) * 16;
            gl[i][k].y = (20 + 12 * k) * 16;
            gl[i][k].u = gu[i] + 8 * k;
            gl[i][k].v = 12.0f * k;
            gl[i][k].rgba = 0xFFFFFFFF;
        }
    uint64_t k2a[4], k2b[3];
    for (int i = 0; i < 4; i++) k2a[i] = bpr_prim_key_2d(PSP_PRIM_SPRITES, gl[i], 2, 0x04100000);
    for (int i = 0; i < 3; i++) k2b[i] = bpr_prim_key_2d(PSP_PRIM_SPRITES, gl[i + 1], 2, 0x04100000);
    int pair2[3];
    bpr_pair(k2a, 4, k2b, 3, NULL, NULL, pair2);
    CHECK(pair2[0] == 1 && pair2[1] == 2 && pair2[2] == 3, "each glyph with itself: %d %d %d", pair2[0], pair2[1], pair2[2]);
    memcpy(sb, gl[1], sizeof sb);
    sb[0].x += 5 * 16; sb[1].x += 5 * 16;
    CHECK(bpr_prim_key_2d(PSP_PRIM_SPRITES, sb, 2, 0x04100000) == k2a[1], "the same picture moved: the same key");
    CHECK(bpr_prim_key_2d(PSP_PRIM_SPRITES, gl[1], 2, 0x04200000) != k2a[1], "another texture: another key");
    memcpy(sb, gl[1], sizeof sb);
    sb[0].v = -0.0f;                    /* gl[1][0].v is 0 */
    CHECK(bpr_prim_key_2d(PSP_PRIM_SPRITES, sb, 2, 0x04100000) == k2a[1], "-0 and 0: the same key");
    CHECK(bpr_prim_key_2d(PSP_PRIM_SPRITES, gl[1], 2, 0) != bpr_prim_key(0, PSP_PRIM_SPRITES, 2) &&
          !(bpr_prim_key(0xFFFFFFFFu, 7, 0xFFFFFF) >> 27 & 1) && (k2a[0] >> 27 & 1), "2D and 3D keys never match");

    /* Identical tiles scrolling left a pixel a frame: the first one leaves, a new one comes in. */
    psp_vertex tl[2] = { 0 };
    tl[1].x = 16 * 16; tl[1].y = 16 * 16; tl[1].u = 16; tl[1].v = 16; tl[0].rgba = tl[1].rgba = 0xFFFFFFFF;
    const uint64_t kt = bpr_prim_key_2d(PSP_PRIM_SPRITES, tl, 2, 0x04100000);
    const uint64_t kta[3] = { kt, kt, kt }, ktb[3] = { kt, kt, kt };
    const int xa[6] = { -15 * 16, 0, 1 * 16, 0, 17 * 16, 0 }, xb[6] = { 0, 0, 16 * 16, 0, 32 * 16, 0 };
    int pt[3];
    bpr_pair(kta, 3, ktb, 3, xa, xb, pt);
    CHECK(pt[0] == 1 && pt[1] == 2 && pt[2] == -1, "tiles: each with itself, the new one alone: %d %d %d", pt[0], pt[1], pt[2]);
    bpr_pair(kta, 3, ktb, 2, xa, xb, pt);
    CHECK(pt[0] == 1 && pt[1] == 2, "one tile fewer: %d %d", pt[0], pt[1]);
    const int xs[6] = { 0, 0, 16 * 16, 0, 32 * 16, 0 };     /* nothing moved: order */
    bpr_pair(kta, 3, ktb, 3, xs, xb, pt);
    CHECK(pt[0] == 0 && pt[1] == 1 && pt[2] == 2, "still: by order: %d %d %d", pt[0], pt[1], pt[2]);
    /* Scrolling right, a tile comes in at the front: a shift the other way. */
    const uint64_t kt4[4] = { kt, kt, kt, kt };
    const int xr_a[6] = { 0, 0, 16 * 16, 0, 32 * 16, 0 }, xr_b[8] = { -15 * 16, 0, 1 * 16, 0, 17 * 16, 0, 33 * 16, 0 };
    int p4[4];
    bpr_pair(kta, 3, kt4, 4, xr_a, xr_b, p4);
    CHECK(p4[0] == -1 && p4[1] == 0 && p4[2] == 1 && p4[3] == 2, "one in at the front: %d %d %d %d", p4[0], p4[1], p4[2], p4[3]);
    /* Two leave at the front: a shift by two. */
    const int x2_a[8] = { -31 * 16, 0, -15 * 16, 0, 1 * 16, 0, 17 * 16, 0 }, x2_b[4] = { 0, 0, 16 * 16, 0 };
    bpr_pair(kt4, 4, kta, 2, x2_a, x2_b, pt);
    CHECK(pt[0] == 2 && pt[1] == 3, "two out at the front: %d %d", pt[0], pt[1]);
    /* A tie (each moved 8 by order, the shifted one too) keeps the order. */
    const int xt_a[4] = { 0, 0, 16 * 16, 0 }, xt_b[4] = { 8 * 16, 0, 24 * 16, 0 };
    bpr_pair(kta, 2, ktb, 2, xt_a, xt_b, pt);
    CHECK(pt[0] == 0 && pt[1] == 1, "a tie: by order: %d %d", pt[0], pt[1]);
    /* Five still letters and one copy replaced far off: no shift. */
    const uint64_t kt6[6] = { kt, kt, kt, kt, kt, kt };
    const int xo_a[12] = { 160, 160, 288, 160, 416, 160, 544, 160, 672, 160, 6400, 4000 };
    const int xo_b[12] = { 160, 160, 288, 160, 416, 160, 544, 160, 672, 160, 800, 160 };
    int p6[6];
    bpr_pair(kt6, 6, kt6, 6, xo_a, xo_b, p6);
    /* ...and the far one, moved alone among still copies, is left unpaired (drawn as in b). */
    CHECK(p6[0] == 0 && p6[1] == 1 && p6[4] == 4 && p6[5] == -1, "one far off: no shift: %d %d %d %d", p6[0], p6[1], p6[4], p6[5]);
    /* Text rewritten in place: x t y t -> x t y t with the t's elsewhere; x and y (drawn once each) stay. */
    psp_vertex gx[2] = { 0 }, gy[2] = { 0 };
    gx[1].u = 8; gy[0].u = 8; gy[1].u = 16; gx[1].v = gy[1].v = 16; gx[0].rgba = gx[1].rgba = gy[0].rgba = gy[1].rgba = 0xFFFFFFFF;
    const uint64_t kx = bpr_prim_key_2d(PSP_PRIM_SPRITES, gx, 2, 0x04100000), ky = bpr_prim_key_2d(PSP_PRIM_SPRITES, gy, 2, 0x04100000);
    const uint64_t kw[4] = { kx, kt, ky, kt };
    const int xw_a[8] = { 0, 0, 16 * 16, 0, 32 * 16, 0, 48 * 16, 0 }, xw_b[8] = { 0, 0, 8 * 16, 0, 32 * 16, 0, 56 * 16, 0 };
    bpr_pair(kw, 4, kw, 4, xw_a, xw_b, p4);
    CHECK(p4[0] == 0 && p4[1] == -1 && p4[2] == 2 && p4[3] == -1, "rewritten text: letters not slid: %d %d %d %d", p4[0], p4[1], p4[2], p4[3]);
    /* A wobble of a pixel or two among still copies (a tiled background): kept. */
    const int xb_b[8] = { 0, 0, 16 * 16 + 16, 16, 32 * 16, 0, 48 * 16 - 32, 0 };
    bpr_pair(kw, 4, kw, 4, xw_a, xb_b, p4);
    CHECK(p4[1] == 1 && p4[3] == 3, "a wobble: kept: %d %d", p4[1], p4[3]);
    /* The same letters moving with their word: kept. */
    const int xm_b[8] = { 8 * 16, 0, 24 * 16, 0, 40 * 16, 0, 56 * 16, 0 };
    bpr_pair(kw, 4, kw, 4, xw_a, xm_b, p4);
    CHECK(p4[0] == 0 && p4[1] == 1 && p4[2] == 2 && p4[3] == 3, "a word moving: kept: %d %d %d %d", p4[0], p4[1], p4[2], p4[3]);
    /* A 2D move from rest (a cursor's jump) is unpaired; one already under way is kept. */
    {
        const uint64_t ks[3] = { kx, ky, bpr_prim_key(0x100, 3, 3) };
        const int sa[6] = { 0, 0, 32 * 16, 0, 0, 0 }, sb[6] = { 0, 21 * 16, 32 * 16, 0, 40 * 16, 0 };
        int ps[3] = { 0, 1, 2 };
        unsigned char ma[3] = { 0, 0, 0 }, mb[3];
        bpr_pair_starts(ks, 3, sa, sb, ma, mb, ps);
        CHECK(ps[0] == -1 && mb[0] == 1, "a jump from rest: unpaired, moved: %d %d", ps[0], mb[0]);
        CHECK(ps[1] == 1 && mb[1] == 0, "still: kept: %d %d", ps[1], mb[1]);
        CHECK(ps[2] == 2 && mb[2] == 0, "3D: untouched: %d %d", ps[2], mb[2]);
        int pm[3] = { 0, 1, 2 };
        ma[0] = 1;
        bpr_pair_starts(ks, 3, sa, sb, ma, mb, pm);
        CHECK(pm[0] == 0 && mb[0] == 1, "moving on: kept: %d %d", pm[0], mb[0]);
        int pn[3] = { 0, 1, 2 };
        bpr_pair_starts(ks, 3, sa, sb, NULL, mb, pn);
        CHECK(pn[0] == -1 && pn[1] == 1, "no frame before: a move is a start: %d %d", pn[0], pn[1]);
        int pw[3] = { 0, 1, 2 };
        const int sw[6] = { 0, 16, 32 * 16, 8 * 16, 0, 0 };
        ma[0] = 0;
        bpr_pair_starts(ks, 3, sa, sw, ma, mb, pw);
        CHECK(pw[0] == 0 && pw[1] == 1 && mb[0] == 1 && mb[1] == 1, "a wobble from rest: kept: %d %d", pw[0], pw[1]);
        ma[0] = 1;
        int pu[3] = { -1, 1, 2 };
        bpr_pair_starts(ks, 3, sa, sb, ma, mb, pu);
        CHECK(pu[0] == -1 && mb[0] == 0, "unpaired: not moved: %d %d", pu[0], mb[0]);
        /* moved_a is read at the pair's index in a, not b's: b's 0 pairs with a's 1. */
        const int sc_a[4] = { 0, 0, 0, 0 }, sc_b[4] = { 0, 21 * 16, 0, 0 };
        unsigned char mc_a[2] = { 0, 1 }, mc_b[2];
        int pc[2] = { 1, 0 };
        bpr_pair_starts(ks, 2, sc_a, sc_b, mc_a, mc_b, pc);
        CHECK(pc[0] == 1 && mc_b[0] == 1, "moved_a at the pair's index: kept: %d %d", pc[0], mc_b[0]);
        mc_a[1] = 0;
        pc[0] = 1;
        pc[1] = 0;
        bpr_pair_starts(ks, 2, sc_a, sc_b, mc_a, mc_b, pc);
        CHECK(pc[0] == -1, "moved_a at the pair's index: a start: %d", pc[0]);
    }
    const int x3[6] = { 0, 0, 16 * 16, 0, 32 * 16, 0 };     /* 3D keys are never shifted */
    const uint64_t k3[3] = { bpr_prim_key(0x100, 3, 3), bpr_prim_key(0x100, 3, 3), bpr_prim_key(0x100, 3, 3) };
    bpr_pair(k3, 3, k3, 3, x3, xa, pt);
    CHECK(pt[0] == 0 && pt[1] == 1 && pt[2] == 2, "3D by order: %d %d %d", pt[0], pt[1], pt[2]);

    /* The box a plain draw is cut to: where its vertices reach, the stride and the rows. */
    psp_draw_state bst;
    memset(&bst, 0, sizeof bst);
    bst.sc_x1 = 479; bst.sc_y1 = 271;
    psp_vertex bv[2] = { 0 };
    bv[0].x = 160; bv[0].y = 160; bv[1].x = 320; bv[1].y = 320;     /* 10..20 px: the last column and row 19 */
    int bx[4];
    CHECK(bpr_plain_box(bv, 2, PSP_PRIM_SPRITES, &bst, 512, 272, bx) && bx[0] == 0 && bx[1] == 0 && bx[2] == 19 &&
          bx[3] == 19, "box %d %d %d %d", bx[0], bx[1], bx[2], bx[3]);
    bv[1].x += 9;                       /* past a pixel's start: one column more */
    CHECK(bpr_plain_box(bv, 2, PSP_PRIM_SPRITES, &bst, 512, 272, bx) && bx[2] == 20, "moved: column %d", bx[2]);
    bv[1].x = 9000; bv[1].y = 9000;
    CHECK(bpr_plain_box(bv, 2, PSP_PRIM_SPRITES, &bst, 256, 200, bx) && bx[2] == 255 && bx[3] == 199,
          "cut at the stride and the rows: %d %d", bx[2], bx[3]);
    bv[1].behind = 1;
    bst.sc_x0 = 8; bst.sc_y0 = 4;
    CHECK(bpr_plain_box(bv, 2, PSP_PRIM_SPRITES, &bst, 512, 272, bx) && bx[0] == 8 && bx[1] == 4 && bx[2] == 479 &&
          bx[3] == 271, "behind the eye: the scissor %d %d %d %d", bx[0], bx[1], bx[2], bx[3]);
    bst.sc_x1 = 7;
    CHECK(!bpr_plain_box(bv, 2, PSP_PRIM_SPRITES, &bst, 512, 272, bx), "an empty scissor: none");
    /* A line reaches the pixel its end is on: a sprite's edge there leaves it. */
    memset(&bst, 0, sizeof bst);
    bst.sc_x1 = 479; bst.sc_y1 = 271;
    psp_vertex lv[2] = { 0 };
    lv[1].x = 320; lv[1].y = 320;
    CHECK(bpr_plain_box(lv, 2, PSP_PRIM_LINES, &bst, 512, 272, bx) && bx[2] == 20 && bx[3] == 20, "line: %d %d", bx[2], bx[3]);
    CHECK(bpr_plain_box(lv, 2, PSP_PRIM_SPRITES, &bst, 512, 272, bx) && bx[2] == 19 && bx[3] == 19, "sprite: %d %d", bx[2], bx[3]);

    if (failures) printf("%d failures\n", failures);
    else printf("frames: all passed\n");
    return failures != 0;
}
