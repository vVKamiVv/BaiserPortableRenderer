/* SPDX-License-Identifier: MPL-2.0 */
/* See frames.h. */

#include "frames.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- 4x3 matrices -------------------------------------------------------- */

void bpr_mat_mul(const float a[12], const float b[12], float out[12]) {
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 3; r++)
            out[c * 3 + r] = a[r] * b[c * 3] + a[3 + r] * b[c * 3 + 1] + a[6 + r] * b[c * 3 + 2] + (c == 3 ? a[9 + r] : 0.0f);
}

int bpr_mat_inv(const float m[12], float out[12]) {
    /* The 3x3 part's inverse is its adjugate over the determinant; R[r][c] = m[c * 3 + r]. */
#define R(r, c) m[(c) * 3 + (r)]
    const float c00 = R(1, 1) * R(2, 2) - R(1, 2) * R(2, 1), c01 = R(1, 2) * R(2, 0) - R(1, 0) * R(2, 2),
                c02 = R(1, 0) * R(2, 1) - R(1, 1) * R(2, 0);
    const float det = R(0, 0) * c00 + R(0, 1) * c01 + R(0, 2) * c02;
    if (fabsf(det) < 1e-20f) return 0;
    const float k = 1.0f / det;
    float inv[9];       /* inv[r * 3 + c] */
    inv[0] = c00 * k;
    inv[1] = (R(0, 2) * R(2, 1) - R(0, 1) * R(2, 2)) * k;
    inv[2] = (R(0, 1) * R(1, 2) - R(0, 2) * R(1, 1)) * k;
    inv[3] = c01 * k;
    inv[4] = (R(0, 0) * R(2, 2) - R(0, 2) * R(2, 0)) * k;
    inv[5] = (R(0, 2) * R(1, 0) - R(0, 0) * R(1, 2)) * k;
    inv[6] = c02 * k;
    inv[7] = (R(0, 1) * R(2, 0) - R(0, 0) * R(2, 1)) * k;
    inv[8] = (R(0, 0) * R(1, 1) - R(0, 1) * R(1, 0)) * k;
#undef R
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) out[c * 3 + r] = inv[r * 3 + c];
        out[9 + r] = -(inv[r * 3] * m[9] + inv[r * 3 + 1] * m[10] + inv[r * 3 + 2] * m[11]);
    }
    return 1;
}

/* m as a rotation q (x, y, z, w) and a scale per axis column. Returns 0 if
 * the columns, scaled to length 1, aren't a rotation. */
static int split(const float m[12], float q[4], float s[3]) {
    float c[9];
    for (int i = 0; i < 3; i++) {
        s[i] = sqrtf(m[i * 3] * m[i * 3] + m[i * 3 + 1] * m[i * 3 + 1] + m[i * 3 + 2] * m[i * 3 + 2]);
        if (s[i] < 1e-12f) return 0;
        for (int r = 0; r < 3; r++) c[i * 3 + r] = m[i * 3 + r] / s[i];
    }
    for (int i = 0; i < 3; i++)         /* the axes must be at right angles */
        for (int j = i + 1; j < 3; j++)
            if (fabsf(c[i * 3] * c[j * 3] + c[i * 3 + 1] * c[j * 3 + 1] + c[i * 3 + 2] * c[j * 3 + 2]) > 1e-3f) return 0;
#define R(r, k) c[(k) * 3 + (r)]
    const float det = R(0, 0) * (R(1, 1) * R(2, 2) - R(1, 2) * R(2, 1)) - R(0, 1) * (R(1, 0) * R(2, 2) - R(1, 2) * R(2, 0)) +
                      R(0, 2) * (R(1, 0) * R(2, 1) - R(1, 1) * R(2, 0));
    if (det < 0) return 0;              /* a mirror */
    const float tr = R(0, 0) + R(1, 1) + R(2, 2);
    if (tr > 0) {
        const float k = 0.5f / sqrtf(tr + 1.0f);
        q[3] = 0.25f / k;
        q[0] = (R(2, 1) - R(1, 2)) * k;
        q[1] = (R(0, 2) - R(2, 0)) * k;
        q[2] = (R(1, 0) - R(0, 1)) * k;
    } else if (R(0, 0) > R(1, 1) && R(0, 0) > R(2, 2)) {
        const float k = 2.0f * sqrtf(1.0f + R(0, 0) - R(1, 1) - R(2, 2));
        q[3] = (R(2, 1) - R(1, 2)) / k;
        q[0] = 0.25f * k;
        q[1] = (R(0, 1) + R(1, 0)) / k;
        q[2] = (R(0, 2) + R(2, 0)) / k;
    } else if (R(1, 1) > R(2, 2)) {
        const float k = 2.0f * sqrtf(1.0f + R(1, 1) - R(0, 0) - R(2, 2));
        q[3] = (R(0, 2) - R(2, 0)) / k;
        q[0] = (R(0, 1) + R(1, 0)) / k;
        q[1] = 0.25f * k;
        q[2] = (R(1, 2) + R(2, 1)) / k;
    } else {
        const float k = 2.0f * sqrtf(1.0f + R(2, 2) - R(0, 0) - R(1, 1));
        q[3] = (R(1, 0) - R(0, 1)) / k;
        q[0] = (R(0, 2) + R(2, 0)) / k;
        q[1] = (R(1, 2) + R(2, 1)) / k;
        q[2] = 0.25f * k;
    }
#undef R
    return 1;
}

void bpr_mat_blend(const float a[12], const float b[12], float t, float out[12]) {
    float qa[4], qb[4], sa[3], sb[3];
    if (!split(a, qa, sa) || !split(b, qb, sb)) {
        for (int i = 0; i < 12; i++) out[i] = a[i] + (b[i] - a[i]) * t;
        return;
    }
    float d = qa[0] * qb[0] + qa[1] * qb[1] + qa[2] * qb[2] + qa[3] * qb[3];
    if (d < 0) { for (int i = 0; i < 4; i++) qb[i] = -qb[i]; d = -d; }     /* the short way round */
    float ka = 1.0f - t, kb = t;
    if (d < 0.9995f) {                  /* slerp; nearly equal ones blend linearly */
        const float th = acosf(d), sn = sinf(th);
        ka = sinf((1.0f - t) * th) / sn;
        kb = sinf(t * th) / sn;
    }
    float q[4], n = 0;
    for (int i = 0; i < 4; i++) { q[i] = qa[i] * ka + qb[i] * kb; n += q[i] * q[i]; }
    n = 1.0f / sqrtf(n);
    const float x = q[0] * n, y = q[1] * n, z = q[2] * n, w = q[3] * n;
    const float rot[9] = {      /* columns */
        1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
        2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
        2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y) };
    for (int c = 0; c < 3; c++) {
        const float s = sa[c] + (sb[c] - sa[c]) * t;
        for (int r = 0; r < 3; r++) out[c * 3 + r] = rot[c * 3 + r] * s;
    }
    for (int r = 0; r < 3; r++) out[9 + r] = a[9 + r] + (b[9 + r] - a[9 + r]) * t;
}

void bpr_mat_distance(const float a[12], const float b[12], float *move, float *turn) {
    *move = *turn = 0;
    for (int r = 0; r < 3; r++) {
        const float d = fabsf(a[9 + r] - b[9 + r]);
        if (d > *move) *move = d;
    }
    for (int i = 0; i < 9; i++) {
        const float d = fabsf(a[i] - b[i]);
        if (d > *turn) *turn = d;
    }
}

/* ---- primitives ---------------------------------------------------------- */

void bpr_retransform(const psp_xform *xf, const psp_vertex *in, int n, int fog, psp_vertex *out) {
    const float *W = xf->world, *V = xf->view, *P = xf->proj;
    for (int i = 0; i < n; i++) {
        psp_vertex o = in[i];
        const float *p = in[i].pos;
        /* The interpreter's to_clip, term for term, so the same matrices give the same bits. */
        float w[3], v[3];
        for (int r = 0; r < 3; r++)
            w[r] = W[r] * p[0] + W[3 + r] * p[1] + W[6 + r] * p[2] + W[9 + r];
        for (int r = 0; r < 3; r++)
            v[r] = V[r] * w[0] + V[3 + r] * w[1] + V[6 + r] * w[2] + V[9 + r];
        for (int r = 0; r < 4; r++)
            o.clip[r] = P[r] * v[0] + P[4 + r] * v[1] + P[8 + r] * v[2] + P[12 + r];
        if (fog) o.fog = psp_fog(xf, v[2]);
        o.behind = !psp_project(xf, o.clip, &o);
        out[i] = o;
    }
}

uint64_t bpr_prim_key(uint32_t vaddr, int prim, int count) {
    return (uint64_t)vaddr << 32 | (uint64_t)(prim & 7) << 24 | (uint64_t)(count & 0xFFFFFF);
}

/* Bit 27, above the type: set in 2D keys only. */
uint64_t bpr_prim_key_2d(int prim, const psp_vertex *v, int count, uint32_t tex) {
    uint32_t h = 2166136261u;           /* FNV-1a over the texture and each vertex's u, v and colour */
    uint32_t w[3] = { tex, 0, 0 };
    for (int k = -1; k < count; k++) {
        if (k >= 0) {
            const float u = v[k].u == 0.0f ? 0.0f : v[k].u, t = v[k].v == 0.0f ? 0.0f : v[k].v;   /* -0 as 0 */
            memcpy(&w[0], &u, 4);
            memcpy(&w[1], &t, 4);
            w[2] = v[k].rgba;
        }
        const unsigned char *b = (const unsigned char *)w;
        for (int j = 0; j < (k < 0 ? 4 : 12); j++) h = (h ^ b[j]) * 16777619u;
    }
    return (uint64_t)h << 32 | 1u << 27 | (uint64_t)(prim & 7) << 24 | (uint64_t)(count & 0xFFFFFF);
}

typedef struct { uint64_t key; int i; } keyed;

static int cmp_keyed(const void *x, const void *y) {
    const keyed *a = x, *b = y;
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    return (a->i > b->i) - (a->i < b->i);
}

int bpr_lerp_2d(const psp_vertex *va, const psp_vertex *vb, int n, float t, psp_vertex *out) {
    for (int k = 0; k < n; k++)
        if (abs(va[k].x - vb[k].x) > 64 * 16 || abs(va[k].y - vb[k].y) > 64 * 16 ||
            va[k].u != vb[k].u || va[k].v != vb[k].v || va[k].rgba != vb[k].rgba) return 0;
    for (int k = 0; k < n; k++) {
        out[k] = vb[k];
        out[k].x = va[k].x + (int)lroundf((float)(vb[k].x - va[k].x) * t);
        out[k].y = va[k].y + (int)lroundf((float)(vb[k].y - va[k].y) * t);
    }
    return 1;
}

static int cmp_i64(const void *x, const void *y) {
    const int64_t a = *(const int64_t *)x, b = *(const int64_t *)y;
    return (a > b) - (a < b);
}

/* Of runs a[0..ra) and b[0..rb) of 2D primitives with one key: the shift s
 * (b's m-th with a's (m + s)-th) whose pairs moved least by their median, so
 * that one copy far off doesn't outweigh the rest. d: room for min(ra, rb). */
static int best_shift(const keyed *a, int ra, const keyed *b, int rb, const int *xy_a, const int *xy_b, int64_t *d) {
    const int lo = (ra < rb ? ra - rb : 0) - 1, hi = (ra > rb ? ra - rb : 0) + 1;
    const int m = ra < rb ? ra : rb;
    if (((int64_t)hi - lo + 1) * m > 1 << 16) return 0;     /* too many to try: by order */
    int best = 0;
    int64_t best_d = -1;
    for (int k = 0; k <= 2 * (hi > -lo ? hi : -lo); k++) {
        const int s = k & 1 ? (k + 1) / 2 : -(k / 2);      /* 0, 1, -1, 2, -2, ...: a tie keeps the smaller */
        if (s < lo || s > hi) continue;
        int n = 0;
        for (int j = s < 0 ? -s : 0; j < rb && j + s < ra; j++, n++) {
            const int *p = xy_b + 2 * b[j].i, *q = xy_a + 2 * a[j + s].i;
            d[n] = llabs((int64_t)p[0] - q[0]) + llabs((int64_t)p[1] - q[1]);
        }
        if (!n) continue;
        qsort(d, (size_t)n, sizeof *d, cmp_i64);
        if (best_d < 0 || d[(n - 1) / 2] < best_d) {
            best_d = d[(n - 1) / 2];
            best = s;
        }
    }
    return best;
}

void bpr_pair(const uint64_t *keys_a, int na, const uint64_t *keys_b, int nb, const int *xy_a, const int *xy_b,
              int *pair) {
    for (int i = 0; i < nb; i++) pair[i] = -1;
    keyed *a = malloc(((size_t)na + 1) * sizeof *a), *b = malloc(((size_t)nb + 1) * sizeof *b);
    int64_t *d = xy_a && xy_b ? malloc(((size_t)nb + 1) * sizeof *d) : NULL;
    unsigned char *copy = d ? calloc((size_t)nb + 1, 1) : NULL;        /* one of several copies: 1, gone: 2 */
    if (a && b) {
        for (int i = 0; i < na; i++) a[i] = (keyed){ keys_a[i], i };
        for (int i = 0; i < nb; i++) b[i] = (keyed){ keys_b[i], i };
        qsort(a, (size_t)na, sizeof *a, cmp_keyed);
        qsort(b, (size_t)nb, sizeof *b, cmp_keyed);
        /* Equal keys sort by order: a run of one key in each, paired k-th with k-th, or shifted (above). */
        for (int i = 0, j = 0; i < na && j < nb;) {
            if (a[i].key < b[j].key) { i++; continue; }
            if (a[i].key > b[j].key) { j++; continue; }
            int i1 = i, j1 = j;
            while (i1 < na && a[i1].key == a[i].key) i1++;
            while (j1 < nb && b[j1].key == b[j].key) j1++;
            const int ra = i1 - i, rb = j1 - j;
            const int s = d && (a[i].key >> 27 & 1) && (ra > 1 || rb > 1)
                              ? best_shift(a + i, ra, b + j, rb, xy_a, xy_b, d) : 0;
            for (int m = 0; m < rb; m++) {
                if (m + s >= 0 && m + s < ra) pair[b[j + m].i] = a[i + m + s].i;
                if (copy && (a[i].key >> 27 & 1) && (ra > 1 || rb > 1)) copy[b[j + m].i] = 1;
            }
            i = i1;
            j = j1;
        }
    }
    /* A copy that moved more than 2 pixels keeps its pair only beside a 2D neighbour in b's draw
     * order that moved by the same offset: text rewritten in place leaves each letter's copies
     * elsewhere, so letters paired across it would slide, where a row or panel moving together
     * moves as one. */
    for (int i = 0; copy && i < nb; i++) {
        if (copy[i] != 1 || pair[i] < 0) continue;
        const int dx = xy_b[2 * i] - xy_a[2 * pair[i]], dy = xy_b[2 * i + 1] - xy_a[2 * pair[i] + 1];
        int with = abs(dx) <= 2 * 16 && abs(dy) <= 2 * 16;     /* a wobble: tiles of a moving background */
        for (int n = i - 1; n <= i + 1 && !with; n += 2)
            with = n >= 0 && n < nb && (keys_b[n] >> 27 & 1) && pair[n] >= 0 &&
                   xy_b[2 * n] - xy_a[2 * pair[n]] == dx && xy_b[2 * n + 1] - xy_a[2 * pair[n] + 1] == dy;
        if (!with) copy[i] = 2;
    }
    for (int i = 0; copy && i < nb; i++)
        if (copy[i] == 2) pair[i] = -1;
    free(a);
    free(b);
    free(d);
    free(copy);
}

void bpr_pair_starts(const uint64_t *keys_b, int nb, const int *xy_a, const int *xy_b, const unsigned char *moved_a,
                     unsigned char *moved_b, int *pair) {
    for (int i = 0; i < nb; i++) {
        moved_b[i] = 0;
        const int j = pair[i];
        if (j < 0 || !(keys_b[i] >> 27 & 1) || (xy_b[2 * i] == xy_a[2 * j] && xy_b[2 * i + 1] == xy_a[2 * j + 1])) continue;
        moved_b[i] = 1;
        const int jump = 8 * 16;    /* a few pixels from rest is a wobble or a slow start; more is a jump */
        if ((!moved_a || !moved_a[j]) &&
            (abs(xy_b[2 * i] - xy_a[2 * j]) > jump || abs(xy_b[2 * i + 1] - xy_a[2 * j + 1]) > jump))
            pair[i] = -1;
    }
}

void bpr_reach(const psp_vertex *v, int count, int lines, int x0, int y0, int x1, int y1,
               int *left, int *right, int *bottom) {
    int b = y0, r = x0, l = x1;
    for (int i = 0; i < count; i++) {
        const int y = lines ? v[i].y >> 4 : (v[i].y - 1) >> 4;
        const int x = lines ? v[i].x >> 4 : (v[i].x - 1) >> 4;
        const int yc = y < y1 ? y : y1, xc = x < x1 ? x : x1, lx = v[i].x >> 4 > x0 ? v[i].x >> 4 : x0;
        b = v[i].behind ? y1 : b > yc ? b : yc;
        r = v[i].behind ? x1 : r > xc ? r : xc;
        l = v[i].behind ? x0 : l < lx ? l : lx;
    }
    *left = l;
    *right = r;
    *bottom = b;
}

int bpr_plain_box(const psp_vertex *v, int count, int prim, const psp_draw_state *st, int stride, int rows,
                  int box[4]) {
    const int lines = prim == PSP_PRIM_POINTS || prim == PSP_PRIM_LINES || prim == PSP_PRIM_LINE_STRIP;
    const int x0 = st->sc_x0 > 0 ? st->sc_x0 : 0, y0 = st->sc_y0 > 0 ? st->sc_y0 : 0;
    if (st->sc_x1 < x0 || st->sc_y1 < y0) return 0;
    int left, right, bottom;
    bpr_reach(v, count, lines, x0, y0, st->sc_x1, st->sc_y1, &left, &right, &bottom);
    if (right > stride - 1) right = stride - 1;
    if (bottom > rows - 1) bottom = rows - 1;
    if (right < x0 || bottom < y0) return 0;
    box[0] = x0;
    box[1] = y0;
    box[2] = right;
    box[3] = bottom;
    return 1;
}

