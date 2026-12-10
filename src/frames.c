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

typedef struct { uint64_t key; int i; } keyed;

static int cmp_keyed(const void *x, const void *y) {
    const keyed *a = x, *b = y;
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    return (a->i > b->i) - (a->i < b->i);
}

void bpr_pair(const uint64_t *keys_a, int na, const uint64_t *keys_b, int nb, int *pair) {
    for (int i = 0; i < nb; i++) pair[i] = -1;
    keyed *a = malloc(((size_t)na + 1) * sizeof *a), *b = malloc(((size_t)nb + 1) * sizeof *b);
    if (a && b) {
        for (int i = 0; i < na; i++) a[i] = (keyed){ keys_a[i], i };
        for (int i = 0; i < nb; i++) b[i] = (keyed){ keys_b[i], i };
        qsort(a, (size_t)na, sizeof *a, cmp_keyed);
        qsort(b, (size_t)nb, sizeof *b, cmp_keyed);
        /* Equal keys sort by order, so a merge pairs the k-th of a name in b with the k-th in a. */
        for (int i = 0, j = 0; i < na && j < nb;) {
            if (a[i].key < b[j].key) i++;
            else if (a[i].key > b[j].key) j++;
            else pair[b[j++].i] = a[i++].i;
        }
    }
    free(a);
    free(b);
}
