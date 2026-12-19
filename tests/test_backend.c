/* SPDX-License-Identifier: MPL-2.0 */
/* GE primitives to GPU triangles (src/prims.c), checked without a GPU: the
 * software rasterizer's rules for winding, culling, flat shading, sprites,
 * the sample point and near-plane cutting. */

#include "../src/prims.h"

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

/* TFLT's choice without mip levels, as psprecomp's psp_tex_select: minify
 * past one texel per pixel, TEXLEVEL's bias in 1/16 steps. */
int psp_tex_select(const psp_draw_state *st, float dudx, float dvdy, float w, int *level, int *frac) {
    (void)w;
    const float d = fabsf(dudx) > fabsf(dvdy) ? fabsf(dudx) : fabsf(dvdy);
    const int detail = (d > 0 ? (int)floorf(log2f(d) * 16.0f) : -9999) + st->tex_level_bias;
    if (level) *level = 0;
    if (frac) *frac = 0;
    return detail > 0 ? st->tex_min_linear : st->tex_mag_linear;
}

static int failures;

#define CHECK(cond, ...) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
                        fputc('\n', stderr); failures++; } } while (0)

#define TW 512
#define TH 272

static psp_vertex vx(int x, int y, uint32_t rgba) {
    psp_vertex v;
    memset(&v, 0, sizeof v);
    v.x = x * 16;
    v.y = y * 16;
    v.rgba = rgba;
    v.fog = 1.0f;
    return v;
}

/* A GPU vertex's position back in pixels. */
static float px_x(const bpr_vert *o) { return (o->pos[0] / o->pos[3] + 1.0f) * TW / 2.0f; }
static float px_y(const bpr_vert *o) { return (1.0f - o->pos[1] / o->pos[3]) * TH / 2.0f; }

/* Pieces from bpr_split, turned into triangles one after another. */
typedef struct { const psp_draw_state *st; int prim; bpr_vert *out; int n; } pieces;
static void piece_tris(void *ctx, const psp_vertex *v, int count) {
    pieces *p = ctx;
    int skipped = 0;
    p->n += bpr_triangles(p->prim, v, count, p->st, TW, TH, p->out + p->n, &skipped);
}

int main(void) {
    static bpr_vert out[BPR_TRIS_MAX(8)], out2[BPR_LINE_MAX];
    psp_draw_state st;
    memset(&st, 0, sizeof st);
    st.gouraud = 1;
    int skipped = 0;

    /* A triangle moves a sixteenth right and down: the software samples a
     * pixel 7/16 into it, a GPU at its centre. */
    psp_vertex t[3] = { vx(10, 10, 0xFF0000FF), vx(20, 10, 0xFF00FF00), vx(10, 20, 0xFFFF0000) };
    int n = bpr_triangles(PSP_PRIM_TRIANGLES, t, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3, "one triangle, three vertices: %d", n);
    CHECK(fabsf(px_x(&out[0]) - 10.0625f) < 1e-4f && fabsf(px_y(&out[0]) - 10.0625f) < 1e-4f,
          "sample shift: %f %f", px_x(&out[0]), px_y(&out[0]));
    CHECK(out[1].col[1] == 255.0f && out[2].col[2] == 255.0f, "Gouraud keeps each vertex's colour");
    CHECK(out[0].pos[3] == 1.0f, "through mode is affine: w %f", out[0].pos[3]);

    st.gouraud = 0;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, t, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3 && out[0].col[2] == 255.0f && out[1].col[2] == 255.0f && out[0].col[0] == 0.0f,
          "flat shading takes the last vertex's colour");
    st.gouraud = 1;

    /* Texture projection: with every q > 0, u/q and v/q over w/q (the GPU's perspective-correct
     * sums); with one at or below 0, w stays and u, v and q go as they are, the shader dividing
     * per pixel (lin's bit 9), so no vertex lands behind the eye. */
    psp_vertex pj[3] = { vx(10, 10, 0), vx(20, 10, 0), vx(10, 20, 0) };
    const float pq[3] = { 2.0f, 0.5f, 4.0f };
    for (int i = 0; i < 3; i++) { pj[i].q = pq[i]; pj[i].u = 8.0f * i; pj[i].v = 4.0f; }
    st.tex_proj = 1;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, pj, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3 && fabsf(out[1].pos[3] - 2.0f) < 1e-6f && fabsf(out[1].uv[0] - 16.0f) < 1e-4f &&
          !((uint32_t)out[1].lin & 512u) && out[1].pq == 1.0f,
          "q > 0: w / q, u / q: w %f u %f lin %f pq %f", out[1].pos[3], out[1].uv[0], out[1].lin, out[1].pq);
    pj[1].q = -0.5f;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, pj, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3, "q <= 0 still drawn: %d", n);
    for (int i = 0; n == 3 && i < 3; i++)
        CHECK(out[i].pos[3] == 1.0f && ((uint32_t)out[i].lin & 512u) && out[i].pq == pj[i].q && out[i].uv[0] == pj[i].u,
              "q <= 0, vertex %d: w %f lin %f pq %f u %f", i, out[i].pos[3], out[i].lin, out[i].pq, out[i].uv[0]);
    st.tex_proj = 0;

    /* Culling, decided on the 12.4 edge function. This triangle's is > 0. */
    st.cull = 1;
    st.cull_ccw = 1;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, t, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3, "kept with edge function >= 0: %d", n);
    st.cull_ccw = 0;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, t, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 0, "dropped when only edge function <= 0 is kept: %d", n);
    psp_vertex strip[4] = { vx(0, 0, 0), vx(10, 0, 0), vx(0, 10, 0), vx(10, 10, 0) };
    n = bpr_triangles(PSP_PRIM_TRIANGLE_STRIP, strip, 4, &st, TW, TH, out, &skipped);
    CHECK(n == 6 || n == 0, "a strip quad is kept or dropped whole: %d", n);
    st.clear = 1;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, t, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3, "clear mode is never culled: %d", n);
    st.clear = 0;
    st.cull = 0;

    psp_vertex flat[3] = { vx(0, 0, 0), vx(10, 0, 0), vx(20, 0, 0) };
    CHECK(bpr_triangles(PSP_PRIM_TRIANGLES, flat, 3, &st, TW, TH, out, &skipped) == 0, "zero area draws nothing");

    /* A sliver (MHFU) whose vertex (3047, 839) is a sample point: the software's truncated
     * right-side test keeps the edge to it, the GPU's exact top-left rule leaves it out. With
     * the shader testing coverage it goes as its pixel box with the software's edge bits. */
    psp_vertex sl[3] = { vx(0, 0, 0), vx(0, 0, 0), vx(0, 0, 0) };
    sl[0].x = 3071; sl[0].y = 888; sl[1].x = 3071; sl[1].y = 890; sl[2].x = 3047; sl[2].y = 839;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, sl, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3 && !(out[0].ex.flags & BPR_EX_COVER), "without the shader's test, the triangle as it is: %d", n);
    bpr_prims_cover = 1;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, sl, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 6 && (out[0].ex.flags & BPR_EX_COVER) && (out[5].ex.flags >> BPR_EX_EDGES & 7u) == 1u,
          "the sliver as its box, edge a-b left out: %d, flags 0x%X", n, out[0].ex.flags);
    CHECK(fabsf(px_x(&out[0]) - 190.0f) < 1e-3f && fabsf(px_x(&out[1]) - 192.0f) < 1e-3f &&
          fabsf(px_y(&out[0]) - 52.0f) < 1e-3f && fabsf(px_y(&out[2]) - 56.0f) < 1e-3f,
          "box over pixels 190..191, 52..55: %f %f %f %f", px_x(&out[0]), px_x(&out[1]), px_y(&out[0]), px_y(&out[2]));
    n = bpr_triangles(PSP_PRIM_TRIANGLES, t, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3 && !(out[0].ex.flags & BPR_EX_COVER), "where the rules agree, the triangle as it is: %d", n);
    bpr_prims_cover = 0;

    /* A glow quad's half far past the screen (KH BBS): its edge functions pass 32 bits, so the
     * shader takes them in 64 (BPR_EX_WIDE); a small triangle's stay in 32. */
    psp_vertex big[3] = { vx(0, 0, 0), vx(0, 0, 0), vx(0, 0, 0) };
    big[0].x = -43403; big[0].y = 51461; big[1].x = -29740; big[1].y = -16980; big[2].x = 25036; big[2].y = 65124;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, big, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3 && (out[0].ex.flags & (BPR_EX_ON | BPR_EX_WIDE)) == (BPR_EX_ON | BPR_EX_WIDE),
          "a triangle past 32 bits keeps the software's sums, in 64: flags 0x%X", out[0].ex.flags);
    n = bpr_triangles(PSP_PRIM_TRIANGLES, t, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3 && (out[0].ex.flags & BPR_EX_ON) && !(out[0].ex.flags & BPR_EX_WIDE), "a small one in 32: 0x%X", out[0].ex.flags);
    CHECK(out[0].ex.flags & BPR_EX_FLAT, "half of a 2D quad is 2D for the shader's edges: 0x%X", out[0].ex.flags);
    n = bpr_triangles(PSP_PRIM_TRIANGLES, big, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3 && !(out[0].ex.flags & BPR_EX_FLAT), "a slanted 2D triangle is not (its box is not its shape): 0x%X", out[0].ex.flags);
    st.tex_proj = 1;
    n = bpr_triangles(PSP_PRIM_TRIANGLES, t, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 3 && !(out[0].ex.flags & BPR_EX_FLAT), "nor one with a projected texture: 0x%X", out[0].ex.flags);
    st.tex_proj = 0;

    /* Sprites: corners at whole pixels 2..6 cover pixel centres 2.5..5.5, so
     * the far edge sits half a subpixel past 6. Colour and depth are the
     * second vertex's. */
    psp_vertex sp[2] = { vx(2, 3, 0xFF000000), vx(6, 5, 0xFF123456) };
    sp[1].z = 1000.0f;
    sp[0].u = 0; sp[1].u = 8; sp[0].v = 0; sp[1].v = 4;
    st.tex_enable = 1;
    n = bpr_triangles(PSP_PRIM_SPRITES, sp, 2, &st, TW, TH, out, &skipped);
    CHECK(n == 6, "a sprite is two triangles: %d", n);
    float minx = 1e9f, maxx = -1e9f;
    for (int i = 0; i < n; i++) {
        if (px_x(&out[i]) < minx) minx = px_x(&out[i]);
        if (px_x(&out[i]) > maxx) maxx = px_x(&out[i]);
    }
    CHECK(fabsf(minx - 2.0f) < 1e-4f && fabsf(maxx - 6.03125f) < 1e-4f, "sprite spans x %f..%f", minx, maxx);
    CHECK(out[0].col[0] == 0x56 && out[0].col[2] == 0x12, "sprite colour from the second vertex");
    CHECK(fabsf(out[0].pos[2] * 65535.0f - 1000.0f) < 0.01f, "sprite depth from the second vertex");
    CHECK(fabsf(out[0].uv[0]) < 1e-4f && out[0].lin == 0.0f, "u 0 at the near corner; minify filter off");
    CHECK(out[0].ex.pos[0] == 2 * 16 && out[0].ex.pos[1] == 3 * 16 && out[0].ex.pos[2] == 6 * 16 && out[0].ex.pos[3] == 5 * 16,
          "a sprite's corners for the shader's edges: %d,%d %d,%d", out[0].ex.pos[0], out[0].ex.pos[1], out[0].ex.pos[2], out[0].ex.pos[3]);
    st.tex_min_linear = 1;
    n = bpr_triangles(PSP_PRIM_SPRITES, sp, 2, &st, TW, TH, out, &skipped);
    CHECK(out[0].lin == 1.0f, "2 texels per pixel minifies with TFLT's minify filter");
    st.tex_enable = 0;

    /* Near-plane cutting: one vertex behind the eye (w <= 0) makes a quad. */
    psp_xform xf;
    memset(&xf, 0, sizeof xf);
    xf.xscale = 240; xf.yscale = -136; xf.zscale = 32767; xf.xpos = 240; xf.ypos = 136; xf.zpos = 32767;
    st.xf = &xf;
    psp_vertex c[3];
    const float clip[3][4] = { { -1, -1, 0, 2 }, { 1, -1, 0, 2 }, { 0, 1, -3, -1 } };
    for (int i = 0; i < 3; i++) {
        memset(&c[i], 0, sizeof c[i]);
        memcpy(c[i].clip, clip[i], sizeof clip[i]);
        c[i].fog = 1.0f;
        c[i].behind = !psp_project(&xf, c[i].clip, &c[i]);
    }
    n = bpr_triangles(PSP_PRIM_TRIANGLES, c, 3, &st, TW, TH, out, &skipped);
    CHECK(n == 6, "a triangle cut by the near plane draws as two: %d", n);
    for (int i = 0; i < n; i++) CHECK(out[i].pos[3] > 0, "cut vertices are in front: w %f", out[i].pos[3]);
    CHECK(!(out[0].ex.flags & BPR_EX_FLAT), "a transformed triangle is not: 0x%X", out[0].ex.flags);
    st.xf = NULL;

    skipped = 0;
    n = bpr_triangles(PSP_PRIM_LINES, t, 2, &st, TW, TH, out, &skipped);
    CHECK(n == 0 && skipped == 1, "lines are counted, not drawn: %d %d", n, skipped);

    /* A line steps from a, its end pixel left out: x 2..5 on row 3. */
    psp_vertex ln[2] = { vx(2, 3, 0xFF0000FF), vx(6, 3, 0xFFFF0000) };
    n = bpr_line(&ln[0], &ln[1], &st, TW, TH, out2);
    CHECK(n == 24, "four pixels, six vertices each: %d", n);
    CHECK(fabsf(px_x(&out2[0]) - 2.0f) < 1e-4f && fabsf(px_y(&out2[0]) - 3.0f) < 1e-4f &&
          fabsf(px_x(&out2[18 + 4]) - 6.0f) < 1e-4f, "covers pixels 2..5");
    CHECK(out2[18].col[0] == 0x3F && out2[18].col[2] == 0xBF, "Gouraud by step: %f %f", out2[18].col[0], out2[18].col[2]);
    n = bpr_line(&ln[1], &ln[0], &st, TW, TH, out2);
    CHECK(n == 24 && fabsf(px_x(&out2[0]) - 5.0f) < 1e-4f, "the other way covers the same pixels: %f", px_x(&out2[0]));
    n = bpr_line(&ln[0], NULL, &st, TW, TH, out2);
    CHECK(n == 6 && out2[0].col[0] == 255.0f, "a point is one pixel in its own colour: %d", n);

    /* Drawn larger, the same line is one quad over x 2..6, row 3 to 4, its
     * ends in a's and b's colour; a steep line is a pixel wide across x. */
    n = bpr_line_smooth(&ln[0], &ln[1], &st, TW, TH, out2);
    CHECK(n == 6 && fabsf(px_x(&out2[0]) - 2.0f) < 1e-4f && fabsf(px_y(&out2[0]) - 3.0f) < 1e-4f &&
          fabsf(px_x(&out2[4]) - 6.0f) < 1e-4f && fabsf(px_y(&out2[4]) - 4.0f) < 1e-4f,
          "smooth line from (2,3) to (6,4): %f %f %f %f", px_x(&out2[0]), px_y(&out2[0]), px_x(&out2[4]), px_y(&out2[4]));
    CHECK(out2[0].col[0] == 255.0f && out2[4].col[2] == 255.0f, "its ends in a's and b's colour");
    n = bpr_line_smooth(&ln[1], &ln[0], &st, TW, TH, out2);
    CHECK(n == 6 && fabsf(px_x(&out2[0]) - 6.0f) < 0.07f && fabsf(px_x(&out2[1]) - 2.0f) < 0.07f,
          "the other way, within a sixteenth: %f %f", px_x(&out2[0]), px_x(&out2[1]));
    psp_vertex steep[2] = { vx(5, 2, 0xFF0000FF), vx(6, 12, 0xFF0000FF) };
    n = bpr_line_smooth(&steep[0], &steep[1], &st, TW, TH, out2);
    CHECK(n == 6 && fabsf(px_x(&out2[2]) - 6.0f) < 1e-4f && fabsf(px_y(&out2[2]) - 2.0f) < 1e-4f,
          "a steep line is a pixel wide across x: %f %f", px_x(&out2[2]), px_y(&out2[2]));

    /* A primitive too long for one batch, split: the same triangles as whole,
     * culling included (a strip's odd triangles wind the other way). */
    {
        static psp_vertex big[40], scratch[12];
        static bpr_vert whole[BPR_TRIS_MAX(40)], split[BPR_TRIS_MAX(40) * 2];
        for (int i = 0; i < 40; i++) big[i] = vx(20 + (i * 37) % 400, 20 + (i * 53) % 230, 0xFF000000u | (uint32_t)i * 0x050301);
        psp_draw_state cs = st;
        cs.cull = 1;
        const int prims[4] = { PSP_PRIM_TRIANGLES, PSP_PRIM_TRIANGLE_STRIP, PSP_PRIM_TRIANGLE_FAN, PSP_PRIM_SPRITES };
        for (int k = 0; k < 4; k++) {
            const int nw = bpr_triangles(prims[k], big, 40, &cs, TW, TH, whole, &skipped);
            pieces p = { &cs, prims[k], split, 0 };
            bpr_split(prims[k], big, 40, 12, scratch, piece_tris, &p);
            CHECK(nw > 0 && p.n == nw && !memcmp(whole, split, (size_t)nw * sizeof *whole),
                  "primitive %d split in pieces of 12: %d vertices, whole %d", prims[k], p.n, nw);
        }
    }

    /* One texel to one pixel (bpr_one_to_one): such 2D draws take the nearest texel when drawn
     * larger. A sprite at (10, 20)-(26, 36) over texels (0, 0)-(16, 16); mirrored; stretched,
     * offset by half a texel, or under 1/16 pixel: not. */
    {
        psp_vertex sp[2] = { vx(10, 20, 0xFFFFFFFF), vx(26, 36, 0xFFFFFFFF) };
        sp[1].u = 16, sp[1].v = 16;
        CHECK(bpr_one_to_one(PSP_PRIM_SPRITES, sp, 2), "a 1:1 sprite");
        sp[0].u = 16, sp[1].u = 0;
        CHECK(bpr_one_to_one(PSP_PRIM_SPRITES, sp, 2), "a 1:1 sprite, mirrored");
        sp[0].u = 0, sp[1].u = 32;
        CHECK(!bpr_one_to_one(PSP_PRIM_SPRITES, sp, 2), "a stretched sprite");
        sp[1].u = 16, sp[0].v = 0.5f, sp[1].v = 16.5f;
        CHECK(!bpr_one_to_one(PSP_PRIM_SPRITES, sp, 2), "half a texel off");
        sp[0].v = 0, sp[1].v = 16, sp[0].x += 8, sp[1].x += 8;
        CHECK(!bpr_one_to_one(PSP_PRIM_SPRITES, sp, 2), "half a pixel off");
        sp[0].u = 0.5f, sp[1].u = 16.5f;
        CHECK(bpr_one_to_one(PSP_PRIM_SPRITES, sp, 2), "half a pixel and half a texel off: texel centres on pixel centres");
        psp_vertex q[4] = { vx(0, 0, 0), vx(64, 0, 0), vx(0, 64, 0), vx(64, 64, 0) };   /* a strip of two, as a movie's */
        q[0].u = 64, q[1].u = 128, q[2].u = 64, q[3].u = 128, q[2].v = 64, q[3].v = 64;
        CHECK(bpr_one_to_one(PSP_PRIM_TRIANGLE_STRIP, q, 4), "a 1:1 strip");
        q[3].v = 63;
        CHECK(!bpr_one_to_one(PSP_PRIM_TRIANGLE_STRIP, q, 4), "a strip with one triangle off");
        q[0].u = 0, q[0].v = 64, q[1].u = 0, q[1].v = 0, q[2].u = 64, q[2].v = 64;   /* turned 90 degrees */
        CHECK(!bpr_one_to_one(PSP_PRIM_TRIANGLES, q, 3), "a turned triangle");
        CHECK(!bpr_one_to_one(PSP_PRIM_LINES, q, 2) && !bpr_one_to_one(PSP_PRIM_SPRITES, q, 1), "lines, or no whole sprite");
    }

    if (failures) { fprintf(stderr, "backend: %d failure(s)\n", failures); return 1; }
    puts("backend: all tests passed");
    return 0;
}
