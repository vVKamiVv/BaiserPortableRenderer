/* SPDX-License-Identifier: MPL-2.0 */
/* See prims.h. Each rule here is the software rasterizer's (psprecomp
 * src/render.c), restated for a GPU that samples pixel centres and fills by
 * the top-left rule. */

#include "prims.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

#define SUB 16      /* 12.4 positions: 16 subpixels per pixel */
#define MIN3(a, b, c) ((a) < (b) ? ((a) < (c) ? (a) : (c)) : ((b) < (c) ? (b) : (c)))
#define MAX3(a, b, c) ((a) > (b) ? ((a) > (c) ? (a) : (c)) : ((b) > (c) ? (b) : (c)))

/* 64-bit: a vertex projected far off screen overflows a 32-bit product. */
static int64_t edge(const psp_vertex *p, const psp_vertex *q, int64_t x, int64_t y) {
    return ((int64_t)q->x - p->x) * (y - p->y) - ((int64_t)q->y - p->y) * (x - p->x);
}

/* What the software samples with, from texels per pixel (slope mode: from w),
 * TEXLEVEL's bias included: TFLT's minify or magnify filter (bit 0), the mip level
 * (bits 1-3) and the 1/16 toward the next (bits 4-7), as its tex_sel. */
static float tex_linear(const psp_draw_state *st, float dudx, float dvdy, float w) {
    if (!st->tex_enable) return 0.0f;
    int level, frac;
    const int lin = psp_tex_select(st, dudx, dvdy, w > 0 ? w : 1.0f, &level, &frac);
    return (float)(lin | level << 1 | frac << 4);
}

/* A vertex at pixel position (sx, sy), depth z (0..65535). w > 0 makes the
 * GPU interpolate u and v perspective-correct, as the software does when w
 * differs; colour and fog are noperspective in the shader. */
static void put(bpr_vert *o, float sx, float sy, float z, float w, uint32_t rgba,
                float u, float v, float fog, float lin, int tw, int th) {
    o->pos[0] = (sx * 2.0f / (float)tw - 1.0f) * w;
    o->pos[1] = (1.0f - sy * 2.0f / (float)th) * w;
    o->pos[2] = z / 65535.0f * w;
    o->pos[3] = w;
    for (int i = 0; i < 4; i++) o->col[i] = (float)((rgba >> (8 * i)) & 0xFF);
    o->uv[0] = u;
    o->uv[1] = v;
    o->fog = fog;
    o->lin = lin;
    o->sw = 0.0f;
    o->pq = 1.0f;
    memset(&o->ex, 0, sizeof o->ex);
}

/* The triangle as sw_tri takes it (bpr_exact): b and c swapped when it winds the other way,
 * area as its edge function's. BPR_EX_WIDE where an edge function inside can pass 32 bits:
 * the shader takes them in 64 (positions stay within +-2^29, ge.c). */
static void exact(const psp_vertex *a, const psp_vertex *b, const psp_vertex *c, int64_t area,
                  const psp_draw_state *st, bpr_exact *e) {
    if (area < 0) { const psp_vertex *t = b; b = c; c = t; area = -area; }
    memset(e, 0, sizeof *e);
    const psp_vertex *p[3] = { a, b, c };
    const int persp = a->w > 0 && b->w > 0 && c->w > 0 && !(a->w == b->w && b->w == c->w);
    e->inv = 1.0f / (float)area;
    e->flags = BPR_EX_ON | (st->gouraud ? BPR_EX_GOURAUD : 0) | (persp ? BPR_EX_PERSP : 0) |
               (st->tex_proj ? BPR_EX_PROJ : 0) | (area > INT32_MAX ? BPR_EX_WIDE : 0);
    for (int i = 0; i < 3; i++) {
        e->pos[i * 2] = p[i]->x;
        e->pos[i * 2 + 1] = p[i]->y;
        e->rgba[i] = p[i]->rgba;
        e->z[i] = p[i]->z;
        e->fog[i] = p[i]->fog;
        e->u[i] = p[i]->u;
        e->v[i] = p[i]->v;
        e->q[i] = persp ? 1.0f / p[i]->w : 1.0f;
    }
    e->w_a = a->w; e->w_b = b->w; e->w_c = c->w;
    e->pq_a = a->q; e->pq_b = b->q; e->pq_c = c->q;
}

int bpr_prims_cover;
int bpr_prims_msaa;

static int floor16(int v) { return v >= 0 ? v / SUB : -((SUB - 1 - v) / SUB); }

/* The software's IsRightSideOrFlatBottomLine (psprecomp render.c's right_or_bottom), its
 * division truncated: seen from r, p-q is a right side or a flat bottom. */
static int right_side(const psp_vertex *r, const psp_vertex *p, const psp_vertex *q) {
    if (p->y == q->y) return r->y < p->y;
    return r->x < p->x + ((int64_t)q->x - p->x) * ((int64_t)r->y - p->y) / ((int64_t)q->y - p->y);
}

/* The same without the rounding: what the GPU's top-left rule sees. */
static int right_side_exact(const psp_vertex *r, const psp_vertex *p, const psp_vertex *q) {
    if (p->y == q->y) return r->y < p->y;
    const int64_t dy = (int64_t)q->y - p->y, lhs = ((int64_t)r->x - p->x) * dy, rhs = ((int64_t)q->x - p->x) * ((int64_t)r->y - p->y);
    return dy > 0 ? lhs < rhs : lhs > rhs;
}

/* A sliver whose sample points on an edge the software and the GPU give to different sides
 * (a vertex within a subpixel of the opposite edge, where the software's division rounds):
 * BPR_EX_COVER and its edge bits, or 0. Only for a box small enough that the shader's 32-bit
 * edge functions hold over all of it. */
static uint32_t cover(const psp_vertex *a, const psp_vertex *b, const psp_vertex *c, int64_t area) {
    if (!bpr_prims_cover) return 0;
    if (area < 0) { const psp_vertex *t = b; b = c; c = t; }     /* the winding sw_tri takes */
    const int x0 = right_side(c, a, b), x1 = right_side(a, b, c), x2 = right_side(b, c, a);
    if (x0 == right_side_exact(c, a, b) && x1 == right_side_exact(a, b, c) && x2 == right_side_exact(b, c, a))
        return 0;
    const int w = MAX3(a->x, b->x, c->x) - MIN3(a->x, b->x, c->x);
    const int h = MAX3(a->y, b->y, c->y) - MIN3(a->y, b->y, c->y);
    if (w > 2048 || h > 2048) return 0;
    return BPR_EX_COVER | (uint32_t)(x0 | x1 << 1 | x2 << 2) << BPR_EX_EDGES;
}

/* Two sides along the axes, as each half of a 2D quad: its bounding box is the quad's, which
 * the shader's edges (BPR_EX_FLAT) take the PSP's outermost samples from. */
static int axis_right(const psp_vertex *a, const psp_vertex *b, const psp_vertex *c) {
    const psp_vertex *p[3] = { a, b, c };
    for (int i = 0; i < 3; i++) {
        const psp_vertex *o = p[i], *q = p[(i + 1) % 3], *r = p[(i + 2) % 3];
        if ((o->x == q->x && o->y == r->y) || (o->x == r->x && o->y == q->y)) return 1;
    }
    return 0;
}

/* The software samples a pixel 7/16 into it, a GPU at its centre: moving the
 * triangle a sixteenth right and down makes the two the same point, and the
 * top-left rule then leaves right edges and flat bottoms to the neighbour, as
 * the software's IsRightSideOrFlatBottomLine does. Not with MSAA: there the samples
 * decide, and moved, a shape whose edge lies on a pixel's would cover a sixteenth of the
 * next row and column (a fringe at 4x, and between two that meet, samples neither draws). */
static int tri(const psp_vertex *a, const psp_vertex *b, const psp_vertex *c, const psp_draw_state *st,
               int cull, int tw, int th, bpr_vert *out) {
    if (a->behind || b->behind || c->behind) return 0;
    const int64_t area = edge(a, b, c->x, c->y);
    if (area == 0 || (cull > 0 && area < 0) || (cull < 0 && area > 0)) return 0;
    const float bx = (float)(b->x - a->x) / SUB, by = (float)(b->y - a->y) / SUB;
    const float cx = (float)(c->x - a->x) / SUB, cy = (float)(c->y - a->y) / SUB;
    const float areaf = bx * cy - by * cx;
    /* Slope mode on a triangle whose w varies: the shader takes a level per pixel from
     * w run screen-linearly, as sw_tri; otherwise one for it all, from a's w. */
    const int persp = a->w > 0 && b->w > 0 && c->w > 0 && !(a->w == b->w && b->w == c->w);
    const int per_pixel = st->tex_enable && st->tex_level_mode == 2 && persp;
    const float lin = tex_linear(st, ((b->u - a->u) * cy - (c->u - a->u) * by) / areaf,
                                 ((c->v - a->v) * bx - (b->v - a->v) * cx) / areaf, a->w) +
                      (per_pixel ? 256.0f : 0.0f);
    bpr_exact ex;
    exact(a, b, c, area, st, &ex);
    if (!st->xf && !st->tex_proj && axis_right(a, b, c)) ex.flags |= BPR_EX_FLAT;
    const uint32_t cv = (ex.flags & BPR_EX_ON) ? cover(a, b, c, area) : 0;
    if (cv) {           /* its pixel box; the shader keeps what the software draws */
        ex.flags |= cv;
        const int x0 = floor16(MIN3(a->x, b->x, c->x)), x1 = floor16(MAX3(a->x, b->x, c->x)) + 1;
        const int y0 = floor16(MIN3(a->y, b->y, c->y)), y1 = floor16(MAX3(a->y, b->y, c->y)) + 1;
        const int qx[6] = { x0, x1, x0, x0, x1, x1 }, qy[6] = { y0, y0, y1, y1, y0, y1 };
        for (int i = 0; i < 6; i++) {
            put(&out[i], (float)qx[i], (float)qy[i], a->z, 1.0f, c->rgba, a->u, a->v, a->fog, lin, tw, th);
            out[i].sw = a->w;
            out[i].ex = ex;
        }
        return 6;
    }
    const psp_vertex *p[3] = { a, b, c };
    /* Projected with every q > 0: u/q and v/q with w/q, so the GPU's perspective-correct u and v
     * come out as the software's sum of u over sum of q. A q at or below 0 (past the projector's
     * horizon) would put the vertex behind the eye: u, v and q go as they are, over w, and the
     * shader divides u and v by q per pixel (lin's bit 9), the same sums. */
    const int qdiv = st->tex_proj && !(a->q > 0 && b->q > 0 && c->q > 0);
    for (int i = 0; i < 3; i++) {
        const psp_vertex *q = p[i];
        const float w = st->xf && q->w > 0 ? q->w : 1.0f;
        const float pq = st->tex_proj && !qdiv ? q->q : 1.0f;
        const int sh = bpr_prims_msaa ? 0 : 1;
        put(&out[i], (float)(q->x + sh) / SUB, (float)(q->y + sh) / SUB, q->z, w / pq,
            st->gouraud ? q->rgba : c->rgba, q->u / pq, q->v / pq, q->fog, lin + (qdiv ? 512.0f : 0.0f), tw, th);
        out[i].sw = q->w;
        if (qdiv) out[i].pq = q->q;
        out[i].ex = ex;
    }
    return 3;
}

/* A pixel is drawn when its centre, 16 * x + 8, lies within the corners, the
 * far one included: the far edges move out half a subpixel so the top-left
 * rule keeps a centre lying on them. Texture coordinates run linearly from
 * one corner to the other; colour, depth and fog are the second vertex's. */
static int sprite(const psp_vertex *a, const psp_vertex *b, const psp_draw_state *st, int tw, int th, bpr_vert *out) {
    if (a->behind || b->behind) return 0;
    psp_vertex pa, pb;
    if (st->tex_proj) {                 /* projected per corner, then linear across, as the software */
        pa = *a; pb = *b;
        pa.u /= pa.q; pa.v /= pa.q; pb.u /= pb.q; pb.v /= pb.q;
        a = &pa; b = &pb;
    }
    const int X0 = a->x < b->x ? a->x : b->x, X1 = a->x > b->x ? a->x : b->x;
    const int Y0 = a->y < b->y ? a->y : b->y, Y1 = a->y > b->y ? a->y : b->y;
    if (X0 == X1 || Y0 == Y1) return 0;
    const float du = (b->u - a->u) * SUB / (float)(b->x - a->x);
    const float dv = (b->v - a->v) * SUB / (float)(b->y - a->y);
    const float lin = tex_linear(st, du, dv, b->w);
    bpr_exact ex;
    memset(&ex, 0, sizeof ex);
    ex.flags = BPR_EX_SPRITE;
    ex.pos[0] = a->x;
    ex.pos[1] = a->y;
    ex.pos[2] = b->x;
    ex.pos[3] = b->y;
    ex.u[0] = a->u;
    ex.v[0] = a->v;
    ex.u[1] = du;
    ex.v[1] = dv;
    const float xs[2] = { (float)X0, (float)X1 + 0.5f }, ys[2] = { (float)Y0, (float)Y1 + 0.5f };
    static const int corner[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    for (int i = 0; i < 6; i++) {
        const float x = xs[corner[i][0]], y = ys[corner[i][1]];
        put(&out[i], x / SUB, y / SUB, b->z, 1.0f, b->rgba,
            a->u + (x - (float)a->x) / SUB * du, a->v + (y - (float)a->y) / SUB * dv, b->fog, lin, tw, th);
        out[i].ex = ex;
    }
    return 6;
}

static uint32_t lerp_rgba(uint32_t a, uint32_t b, float t) {
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        const float ca = (float)((a >> s) & 0xFF), cb = (float)((b >> s) & 0xFF);
        r |= (uint32_t)(int)(ca + (cb - ca) * t + 0.5f) << s;
    }
    return r;
}

/* Triangles with a vertex behind the eye, cut at the near plane (z >= -w in
 * clip space) and the part in front drawn, as the software's sw_clipped. */
static int clipped(int prim, const psp_vertex *v, int n, const psp_draw_state *st, int cull,
                   int tw, int th, bpr_vert *out) {
    if (!st->xf) return 0;
    const int step = prim == PSP_PRIM_TRIANGLES ? 3 : 1;
    int total = 0;
    for (int i = 0; i + 2 < n; i += step) {
        const int k[3] = { prim == PSP_PRIM_TRIANGLE_FAN ? 0 : i, i + 1, i + 2 };
        psp_vertex o[4];
        int m = 0, ok = 1;
        for (int e = 0; e < 3; e++) {
            const psp_vertex *a = &v[k[e]], *b = &v[k[(e + 1) % 3]];
            const float da = a->clip[2] + a->clip[3], db = b->clip[2] + b->clip[3];
            if (da >= 0) { o[m] = *a; ok &= !a->behind; m++; }
            if ((da >= 0) != (db >= 0)) {
                const float t = da / (da - db);
                o[m] = *a;
                for (int r = 0; r < 4; r++) o[m].clip[r] = a->clip[r] + (b->clip[r] - a->clip[r]) * t;
                for (int r = 0; r < 3; r++) o[m].pos[r] = a->pos[r] + (b->pos[r] - a->pos[r]) * t;
                o[m].u = a->u + (b->u - a->u) * t;
                o[m].v = a->v + (b->v - a->v) * t;
                o[m].fog = a->fog + (b->fog - a->fog) * t;
                o[m].q = a->q + (b->q - a->q) * t;
                o[m].rgba = lerp_rgba(a->rgba, b->rgba, t);
                o[m].behind = !psp_project(st->xf, o[m].clip, &o[m]);
                ok &= !o[m].behind;
                m++;
            }
        }
        if (m < 3 || !ok) continue;
        if (!st->gouraud)
            for (int j = 0; j < m; j++) o[j].rgba = v[k[2]].rgba;
        const int c = prim == PSP_PRIM_TRIANGLE_STRIP && (i & 1) ? -cull : cull;
        total += tri(&o[0], &o[1], &o[2], st, c, tw, th, out + total);
        if (m == 4) total += tri(&o[0], &o[2], &o[3], st, c, tw, th, out + total);
    }
    return total;
}

int bpr_triangles(int prim, const psp_vertex *v, int count, const psp_draw_state *st,
                  int tw, int th, bpr_vert *out, int *skipped) {
    /* Through mode is culled too; clear mode never. Odd strip triangles wind
     * the other way. */
    const int cull = st->cull && !st->clear ? (st->cull_ccw ? 1 : -1) : 0;
    int n = 0;
    if (prim >= PSP_PRIM_TRIANGLES && prim <= PSP_PRIM_TRIANGLE_FAN)
        for (int i = 0; i < count; i++)
            if (v[i].behind) return clipped(prim, v, count, st, cull, tw, th, out);
    switch (prim) {
    case PSP_PRIM_SPRITES:
        for (int i = 0; i + 1 < count; i += 2) n += sprite(&v[i], &v[i + 1], st, tw, th, out + n);
        break;
    case PSP_PRIM_TRIANGLES:
        for (int i = 0; i + 2 < count; i += 3) n += tri(&v[i], &v[i + 1], &v[i + 2], st, cull, tw, th, out + n);
        break;
    case PSP_PRIM_TRIANGLE_STRIP:
        for (int i = 0; i + 2 < count; i++)
            n += tri(&v[i], &v[i + 1], &v[i + 2], st, (i & 1) ? -cull : cull, tw, th, out + n);
        break;
    case PSP_PRIM_TRIANGLE_FAN:
        for (int i = 1; i + 1 < count; i++) n += tri(&v[0], &v[i], &v[i + 1], st, cull, tw, th, out + n);
        break;
    default:            /* points and lines: not drawn yet */
        (*skipped)++;
        break;
    }
    return n;
}

/* A pixel's quad, every corner with the same attributes. */
static int pixel(int x, int y, float z, uint32_t rgba, float u, float v, float fog, float lin,
                 int tw, int th, bpr_vert *out) {
    static const int corner[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    for (int i = 0; i < 6; i++)
        put(&out[i], (float)(x + corner[i][0]), (float)(y + corner[i][1]), z, 1.0f, rgba, u, v, fog, lin, tw, th);
    return 6;
}

/* The software's line_span: narrows [lo, hi) to the steps at which
 * p0 + d * i / steps can fall in [0, size), with a step of slack. */
static int line_span(double p0, int64_t d, int64_t steps, int size, double *lo, double *hi) {
    if (!d) return p0 >= 0 && p0 < size && *lo < *hi;
    double t0 = -p0 * (double)steps / (double)d, t1 = (size - p0) * (double)steps / (double)d;
    if (t0 > t1) { const double t = t0; t0 = t1; t1 = t; }
    if (t0 - 1 > *lo) *lo = t0 - 1;
    if (t1 + 1 < *hi) *hi = t1 + 1;
    return *lo < *hi;
}

static float lerp_uv(float ua, float ub, const psp_vertex *a, const psp_vertex *b, float t) {
    if (a->w > 0 && b->w > 0 && a->w != b->w) {
        const float pa = (1.0f - t) / a->w, pb = t / b->w;
        return (ua * pa + ub * pb) / (pa + pb);
    }
    return ua + (ub - ua) * t;
}


/* The software's sw_line (PPSSPP's DrawLine): max(|dx|, |dy|) / 16 steps
 * from a, the end pixel left out; a line running left or up starts one
 * subpixel back. Flat shading takes b's colour. */
int bpr_line(const psp_vertex *a, const psp_vertex *b, const psp_draw_state *st, int tw, int th, bpr_vert *out) {
    if (a->behind || (b && b->behind)) return 0;
    const float qa = st->tex_proj ? a->q : 1.0f;
    if (!b)
        return pixel(floor16(a->x), floor16(a->y), a->z, a->rgba, a->u / qa, a->v / qa, a->fog, tex_linear(st, 0, 0, a->w),
                     tw, th, out);
    int64_t dx = (int64_t)b->x - a->x, dy = (int64_t)b->y - a->y;
    const int64_t adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    const int64_t steps = (adx > ady ? adx : ady) / SUB;
    if (!steps) return 0;
    if (dx < 0 && dx >= -SUB) dx++;
    if (dy < 0 && dy >= -SUB) dy++;
    const double x0 = a->x > b->x ? a->x - 1.0 : a->x, y0 = a->y > b->y ? a->y - 1.0 : a->y;
    double lo = 0, hi = (double)steps;
    if (!line_span(x0, dx, steps, 1024 * SUB, &lo, &hi) || !line_span(y0, dy, steps, 1024 * SUB, &lo, &hi)) return 0;
    const float lin = tex_linear(st, (b->u - a->u) / (float)steps, (b->v - a->v) / (float)steps, b->w);
    int n = 0;
    for (int64_t i = (int64_t)lo; (double)i < hi && n + 6 <= BPR_LINE_MAX; i++) {
        const float t = (float)i / (float)steps;
        const float dq = st->tex_proj ? lerp_uv(a->q, b->q, a, b, t) : 1.0f;
        uint32_t col = b->rgba;
        if (st->gouraud) {
            col = 0;
            for (int s = 0; s < 32; s += 8)
                col |= (uint32_t)(((a->rgba >> s & 0xFF) * (uint64_t)(steps - i) +
                                   (b->rgba >> s & 0xFF) * (uint64_t)i) / (uint64_t)steps) << s;
        }
        n += pixel((int)floor((x0 + (double)dx * (double)i / (double)steps) / SUB),
                   (int)floor((y0 + (double)dy * (double)i / (double)steps) / SUB), a->z + (b->z - a->z) * t,
                   col, lerp_uv(a->u, b->u, a, b, t) / dq, lerp_uv(a->v, b->v, a, b, t) / dq,
                   a->fog + (b->fog - a->fog) * t, lin, tw, th, out + n);
    }
    return n;
}

void bpr_split(int prim, const psp_vertex *v, int count, int piece, psp_vertex *scratch,
               void (*fn)(void *ctx, const psp_vertex *v, int count), void *ctx) {
    if (count <= piece) { fn(ctx, v, count); return; }
    if (prim == PSP_PRIM_TRIANGLE_FAN) {        /* the first vertex again, in front of each piece */
        scratch[0] = v[0];
        for (int i = 1; i + 1 < count; i += piece - 2) {
            const int n = count - i < piece - 1 ? count - i : piece - 1;
            memcpy(scratch + 1, v + i, (size_t)n * sizeof *v);
            fn(ctx, scratch, n + 1);
        }
        return;
    }
    /* A strip shares two vertices and starts each piece on an even one, so each
     * triangle keeps its winding; lists split on whole primitives. */
    const int overlap = prim == PSP_PRIM_TRIANGLE_STRIP ? 2 : 0;
    for (int i = 0; i + overlap < count; i += piece - overlap)
        fn(ctx, v + i, count - i < piece ? count - i : piece);
}

int bpr_line_smooth(const psp_vertex *a, const psp_vertex *b, const psp_draw_state *st, int tw, int th,
                    bpr_vert *out) {
    if (a->behind || b->behind) return 0;
    int64_t dx = (int64_t)b->x - a->x, dy = (int64_t)b->y - a->y;
    const int64_t adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
    const int64_t steps = (adx > ady ? adx : ady) / SUB;
    if (!steps) return 0;
    if (dx < 0 && dx >= -SUB) dx++;     /* where bpr_line starts and runs, as its pixels' path */
    if (dy < 0 && dy >= -SUB) dy++;
    const float x0 = (float)(a->x > b->x ? a->x - 1 : a->x) / SUB, y0 = (float)(a->y > b->y ? a->y - 1 : a->y) / SUB;
    const float x1 = x0 + (float)dx / SUB, y1 = y0 + (float)dy / SUB;
    const int major_x = adx > ady;      /* a pixel wide across the other axis, as its pixels are */
    const float ox = major_x ? 0.0f : 1.0f, oy = major_x ? 1.0f : 0.0f;
    const float lin = tex_linear(st, (b->u - a->u) / (float)steps, (b->v - a->v) / (float)steps, b->w);
    const uint32_t ca = st->gouraud ? a->rgba : b->rgba;
    const int qdiv = st->tex_proj && !(a->q > 0 && b->q > 0);    /* as tri(): the shader divides */
    const float qa = st->tex_proj && !qdiv ? a->q : 1.0f, qb = st->tex_proj && !qdiv ? b->q : 1.0f;
    const float wa = (a->w > 0 ? a->w : 1.0f) / qa, wb = (b->w > 0 ? b->w : 1.0f) / qb;    /* attributes perspective-correct */
    const float ll = lin + (qdiv ? 512.0f : 0.0f);
    bpr_vert s0, s1, e0, e1;
    put(&s0, x0, y0, a->z, wa, ca, a->u / qa, a->v / qa, a->fog, ll, tw, th);
    put(&s1, x0 + ox, y0 + oy, a->z, wa, ca, a->u / qa, a->v / qa, a->fog, ll, tw, th);
    put(&e0, x1, y1, b->z, wb, b->rgba, b->u / qb, b->v / qb, b->fog, ll, tw, th);
    put(&e1, x1 + ox, y1 + oy, b->z, wb, b->rgba, b->u / qb, b->v / qb, b->fog, ll, tw, th);
    if (qdiv) s0.pq = s1.pq = a->q, e0.pq = e1.pq = b->q;
    out[0] = s0; out[1] = e0; out[2] = s1;
    out[3] = e0; out[4] = e1; out[5] = s1;
    return 6;
}

/* a - s * p, for the map t = s * p + c, a whole number of texels (within a 64th)? */
static int whole(float c) { return fabsf(c - rintf(c)) < 1.0f / 64; }

/* One texel a pixel along each axis, mirrored or not, the offset whole: u = +-x + cu,
 * v = +-y + cv, from the triangle a, b, c (positions in 1/16 pixel). Degenerate: no. */
static int tri_one_to_one(const psp_vertex *a, const psp_vertex *b, const psp_vertex *c) {
    const float x1 = (float)(b->x - a->x) / 16, y1 = (float)(b->y - a->y) / 16;
    const float x2 = (float)(c->x - a->x) / 16, y2 = (float)(c->y - a->y) / 16;
    const float det = x1 * y2 - x2 * y1;
    if (det == 0) return 0;
    const float u1 = b->u - a->u, u2 = c->u - a->u, v1 = b->v - a->v, v2 = c->v - a->v;
    const float ux = (u1 * y2 - u2 * y1) / det, uy = (u2 * x1 - u1 * x2) / det;
    const float vx = (v1 * y2 - v2 * y1) / det, vy = (v2 * x1 - v1 * x2) / det;
    const float e = 1.0f / 256;
    if (fabsf(fabsf(ux) - 1) > e || fabsf(uy) > e || fabsf(vx) > e || fabsf(fabsf(vy) - 1) > e) return 0;
    const float su = ux > 0 ? 1.0f : -1.0f, sv = vy > 0 ? 1.0f : -1.0f;
    return whole(a->u - su * (float)a->x / 16) && whole(a->v - sv * (float)a->y / 16);
}

int bpr_one_to_one(int prim, const psp_vertex *v, int count) {
    if (prim == PSP_PRIM_SPRITES) {
        if (count < 2) return 0;
        for (int i = 0; i + 1 < count; i += 2) {
            const psp_vertex *a = &v[i], *b = &v[i + 1];
            const float dx = (float)(b->x - a->x) / 16, dy = (float)(b->y - a->y) / 16;
            const float du = b->u - a->u, dv = b->v - a->v;
            if (dx == 0 || dy == 0 || fabsf(fabsf(du) - fabsf(dx)) > 1.0f / 256 || fabsf(fabsf(dv) - fabsf(dy)) > 1.0f / 256)
                return 0;
            if (!whole(a->u - (du * dx > 0 ? 1.0f : -1.0f) * (float)a->x / 16) ||
                !whole(a->v - (dv * dy > 0 ? 1.0f : -1.0f) * (float)a->y / 16))
                return 0;
        }
        return 1;
    }
    if (prim != PSP_PRIM_TRIANGLES && prim != PSP_PRIM_TRIANGLE_STRIP && prim != PSP_PRIM_TRIANGLE_FAN) return 0;
    const int n = prim == PSP_PRIM_TRIANGLES ? count / 3 : count - 2;
    int any = 0;
    for (int t = 0; t < n; t++) {
        const psp_vertex *a = &v[prim == PSP_PRIM_TRIANGLES ? 3 * t : prim == PSP_PRIM_TRIANGLE_FAN ? 0 : t];
        const psp_vertex *b = &v[prim == PSP_PRIM_TRIANGLES ? 3 * t + 1 : t + 1], *c = &v[prim == PSP_PRIM_TRIANGLES ? 3 * t + 2 : t + 2];
        const int64_t area = ((int64_t)b->x - a->x) * ((int64_t)c->y - a->y) - ((int64_t)b->y - a->y) * ((int64_t)c->x - a->x);
        if (area == 0) continue;            /* draws nothing */
        if (!tri_one_to_one(a, b, c)) return 0;
        any = 1;
    }
    return any;
}
