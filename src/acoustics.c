/* SPDX-License-Identifier: MPL-2.0 */
/* Geometry-aware reverb: see acoustics.h. */
#include "acoustics.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define GX 16
#define GY 9
#define FAR 100.0f              /* metres: past this, open */
#define ABSORB 0.25f            /* the walls' absorption, one value for every surface */
#define BUDGET 500000           /* sample tests a frame: past it, the rest of the triangles are left out */

static const bpr_room NONE = { 0, 1, 0 };

/* What the room absorbs: its walls ABSORB, what is open all of it. */
static float absorption(float open) { return (1 - open) * ABSORB + open; }

/* Eyring: RT60 = 0.161 V / (-S ln(1 - a)), with the mean free path 4V / S taken as the mean
 * distance (size), and what is open as a surface that absorbs all. */
static float eyring(float size, float open) {
    const float a = absorption(open);
    return a < 1 ? fminf(0.04f * size / -logf(1 - a), 8) : 0;
}

/* Whether the triangle, seen from the camera at the origin, faces up: its normal turned toward
 * the camera within about 45 degrees of up. */
static int faces_up(const bpr_acv *a, const bpr_acv *b, const bpr_acv *c, const float up[3]) {
    if (!up) return 0;
    const float e[3] = { b->p[0] - a->p[0], b->p[1] - a->p[1], b->p[2] - a->p[2] };
    const float f[3] = { c->p[0] - a->p[0], c->p[1] - a->p[1], c->p[2] - a->p[2] };
    float nv[3] = { e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0] };
    if (nv[0] * a->p[0] + nv[1] * a->p[1] + nv[2] * a->p[2] > 0)
        for (int k = 0; k < 3; k++) nv[k] = -nv[k];         /* toward the camera */
    const float d = nv[0] * up[0] + nv[1] * up[1] + nv[2] * up[2];
    const float nn = nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2], uu = up[0] * up[0] + up[1] * up[1] + up[2] * up[2];
    return d > 0 && d * d > 0.5f * nn * uu;                  /* cos > 0.707; NaN: not floor */
}

int bpr_room_at_eye(const float view[12], const float world[12], float s) {
    float d = 0;
    for (int e = 0; e < 3; e++) {
        const float o = (view[e] * world[9] + view[3 + e] * world[10] + view[6 + e] * world[11] + view[9 + e]) * s;
        d += o * o;
    }
    return d < 0.01f * 0.01f;
}

bpr_room bpr_room_estimate(const bpr_acv *v, int n, int width, int height, const float up[3]) {
    if (width <= 0 || height <= 0) return NONE;
    float best[GX * GY];
    unsigned char floor_at[GX * GY];
    for (int i = 0; i < GX * GY; i++) best[i] = FAR, floor_at[i] = 0;
    const float cw = (float)width / GX, ch = (float)height / GY;
    long tests = 0;
    for (int t = 0; t < n && tests < BUDGET; t++) {
        const bpr_acv *a = &v[3 * t], *b = a + 1, *c = a + 2;
        const float area = (b->sx - a->sx) * (c->sy - a->sy) - (c->sx - a->sx) * (b->sy - a->sy);
        if (!isfinite(area) || area == 0) continue;
        int is_floor = -1;                                  /* worked out once it covers a point */
        const float x0 = fminf(a->sx, fminf(b->sx, c->sx)), x1 = fmaxf(a->sx, fmaxf(b->sx, c->sx));
        const float y0 = fminf(a->sy, fminf(b->sy, c->sy)), y1 = fmaxf(a->sy, fmaxf(b->sy, c->sy));
        /* off screen, or NaN: no sample point in it (and the casts below stay in range) */
        if (!(x1 >= 0 && x0 <= (float)width && y1 >= 0 && y0 <= (float)height)) continue;
        /* the sample points (i + 0.5) * cw inside x0..x1 */
        const int i0 = (int)fmaxf(ceilf(x0 / cw - 0.5f), 0), i1 = (int)fminf(floorf(x1 / cw - 0.5f), GX - 1);
        const int j0 = (int)fmaxf(ceilf(y0 / ch - 0.5f), 0), j1 = (int)fminf(floorf(y1 / ch - 0.5f), GY - 1);
        if (i0 > i1 || j0 > j1) continue;       /* between the sample points */
        const float inv = 1.0f / area;
        tests += (long)(i1 - i0 + 1) * (j1 - j0 + 1);
        for (int j = j0; j <= j1; j++)
            for (int i = i0; i <= i1; i++) {
                const float px = (i + 0.5f) * cw, py = (j + 0.5f) * ch;
                const float la = ((b->sx - px) * (c->sy - py) - (c->sx - px) * (b->sy - py)) * inv;
                const float lb = ((c->sx - px) * (a->sy - py) - (a->sx - px) * (c->sy - py)) * inv;
                const float lc = 1 - la - lb;
                if (!(la >= 0 && lb >= 0 && lc >= 0)) continue;
                const float wa = la * a->iw, wb = lb * b->iw, wc = lc * c->iw, ws = wa + wb + wc;
                if (!(ws > 0)) continue;
                float d = 0;
                for (int k = 0; k < 3; k++) {
                    const float q = wa * a->p[k] + wb * b->p[k] + wc * c->p[k];
                    d += q * q;
                }
                d = sqrtf(d) / ws;
                if (d < best[j * GX + i]) {
                    if (is_floor < 0) is_floor = faces_up(a, b, c, up);
                    best[j * GX + i] = d;
                    floor_at[j * GX + i] = (unsigned char)is_floor;
                }
            }
    }
    int floors = 0;
    for (int i = 0; i < GX * GY; i++) floors += best[i] < FAR && floor_at[i];
    const int skip = GX * GY - floors >= GX * GY / 8;      /* enough of the view isn't floor */
    int hits = 0, points = 0;
    float sum = 0;
    for (int i = 0; i < GX * GY; i++) {
        if (skip && best[i] < FAR && floor_at[i]) continue;
        points++;
        if (best[i] < FAR) { hits++; sum += best[i]; }
    }
    if (!hits) return NONE;
    bpr_room r;
    r.open = 1.0f - (float)hits / (float)points;
    r.size = sum / (float)hits;
    r.decay = eyring(r.size, r.open);
    return r;
}

/* ---- the world kept across frames, and rays through it ---- */

#define RAYS 128
#define MIN_KEPT 32
#define CELLS 32                /* the ray grid's cells along each axis, at most */
#define SPAN 64                 /* cells one triangle may sit in; a larger one every ray tests */

typedef struct {
    float p[9];
    uint64_t key;               /* its model space bits, or (with none) its place to the millimetre */
    uint32_t seen;              /* the update that last drew it */
    uint32_t hits;              /* updates that drew it */
} wtri;

#define SAME 0.25f              /* metres: the same model this near where it was kept is the one kept */

struct bpr_world {
    wtri *t;
    int n, cap;
    uint32_t *hash;             /* index + 1 into t, 0 empty */
    uint32_t hmask;
    uint32_t frame, rays;       /* updates, and rays cast (marks a triangle tested by one) */
    float eye[3];
    int has_eye;
    float dir[RAYS][3];
    uint32_t seen[RAYS];        /* the update each ray's direction was last in view, 0 never (since a new place) */
    /* the ray grid, made again each time from what lies within FAR of the eye */
    int *cand, ncand, *start, *items, citems, *big, nbig;
    uint32_t *stamp, *age;
    /* registration: the frame's space into the kept one's (the camera's moves, where a game puts
     * them in the world matrix), from the triangles of the last update, matched by their model
     * space positions */
    float up[3];                /* the world's up in kept space */
    float rot[9], move[3];      /* frame space to kept space: rot (column by column) times p, plus move */
    uint64_t *pkey;             /* the last update's triangles drawn once, by model space key */
    float *pp;                  /* their frame space positions */
    int np;
    uint32_t *phash, *chash;    /* index + 1 into pkey; the frame's keys, to find those drawn twice */
    uint64_t *ckey;
    unsigned char *cdup;
    int *pair;                  /* frame triangle, last update's triangle */
    float *wt;                  /* the frame's triangles in kept space */
    uint32_t seed;
};

static uint64_t bits_key(const float *p) {      /* model space: the same bits drawn again */
    uint64_t h = 0xCBF29CE484222325u;
    for (int i = 0; i < 9; i++) {
        uint32_t b;
        memcpy(&b, &p[i], sizeof b);
        h = (h ^ b) * 0x100000001B3u;
        h ^= h >> 29;
    }
    return h | 1;               /* never 0 */
}

/* The rotation (column by column) and move taking points a to b best, in the least squares
 * sense: Horn's quaternion, its eigenvector by Jacobi. Returns 0 if the points don't fix it. */
static int fit(const float *a, const float *b, int n, float rot[9], float move[3]) {
    if (n < 3) return 0;
    double ca[3] = { 0 }, cb[3] = { 0 }, S[3][3] = { { 0 } };
    for (int i = 0; i < n; i++)
        for (int e = 0; e < 3; e++) ca[e] += a[3 * i + e], cb[e] += b[3 * i + e];
    for (int e = 0; e < 3; e++) ca[e] /= n, cb[e] /= n;
    for (int i = 0; i < n; i++)
        for (int x = 0; x < 3; x++)
            for (int y = 0; y < 3; y++) S[x][y] += (a[3 * i + x] - ca[x]) * (b[3 * i + y] - cb[y]);
    double N[4][4] = {
        { S[0][0] + S[1][1] + S[2][2], S[1][2] - S[2][1], S[2][0] - S[0][2], S[0][1] - S[1][0] },
        { S[1][2] - S[2][1], S[0][0] - S[1][1] - S[2][2], S[0][1] + S[1][0], S[2][0] + S[0][2] },
        { S[2][0] - S[0][2], S[0][1] + S[1][0], -S[0][0] + S[1][1] - S[2][2], S[1][2] + S[2][1] },
        { S[0][1] - S[1][0], S[2][0] + S[0][2], S[1][2] + S[2][1], -S[0][0] - S[1][1] + S[2][2] } };
    double V[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    for (int sweep = 0; sweep < 30; sweep++) {      /* cyclic Jacobi */
        double off = 0;
        for (int p = 0; p < 4; p++)
            for (int q = p + 1; q < 4; q++) off += N[p][q] * N[p][q];
        if (off < 1e-20) break;
        for (int p = 0; p < 4; p++)
            for (int q = p + 1; q < 4; q++) {
                if (fabs(N[p][q]) < 1e-30) continue;
                const double th = (N[q][q] - N[p][p]) / (2 * N[p][q]);
                const double t = (th >= 0 ? 1 : -1) / (fabs(th) + sqrt(th * th + 1)), c = 1 / sqrt(t * t + 1), sn = t * c;
                for (int k = 0; k < 4; k++) {
                    const double kp = N[k][p], kq = N[k][q];
                    N[k][p] = c * kp - sn * kq;
                    N[k][q] = sn * kp + c * kq;
                }
                for (int k = 0; k < 4; k++) {
                    const double pk = N[p][k], qk = N[q][k];
                    N[p][k] = c * pk - sn * qk;
                    N[q][k] = sn * pk + c * qk;
                }
                for (int k = 0; k < 4; k++) {
                    const double kp = V[k][p], kq = V[k][q];
                    V[k][p] = c * kp - sn * kq;
                    V[k][q] = sn * kp + c * kq;
                }
            }
    }
    int m = 0;
    for (int k = 1; k < 4; k++)
        if (N[k][k] > N[m][m]) m = k;
    double qw = V[0][m], qx = V[1][m], qy = V[2][m], qz = V[3][m];
    const double qn = sqrt(qw * qw + qx * qx + qy * qy + qz * qz);
    if (!(qn > 0) || !isfinite(qn)) return 0;
    qw /= qn, qx /= qn, qy /= qn, qz /= qn;
    const double R[9] = { 1 - 2 * (qy * qy + qz * qz), 2 * (qx * qy + qw * qz), 2 * (qx * qz - qw * qy),
                          2 * (qx * qy - qw * qz), 1 - 2 * (qx * qx + qz * qz), 2 * (qy * qz + qw * qx),
                          2 * (qx * qz + qw * qy), 2 * (qy * qz - qw * qx), 1 - 2 * (qx * qx + qy * qy) };
    for (int i = 0; i < 9; i++) rot[i] = (float)R[i];
    for (int e = 0; e < 3; e++) move[e] = (float)(cb[e] - (R[e] * ca[0] + R[3 + e] * ca[1] + R[6 + e] * ca[2]));
    return isfinite(move[0]) && isfinite(move[1]) && isfinite(move[2]);
}

static void apply(const float rot[9], const float move[3], const float p[3], float o[3]) {
    for (int e = 0; e < 3; e++) o[e] = rot[e] * p[0] + rot[3 + e] * p[1] + rot[6 + e] * p[2] + move[e];
}

static uint64_t tri_key(const float *p) {
    uint64_t h = 0x9E3779B97F4A7C15u;
    for (int i = 0; i < 9; i++) {           /* to the millimetre: the same triangle drawn again */
        const int64_t q = (int64_t)llrintf(p[i] * 1000.0f);
        h ^= (uint64_t)q + 0x9E3779B97F4A7C15u + (h << 6) + (h >> 2);
        h *= 0xFF51AFD7ED558CCDu;
    }
    return h ^ (h >> 33);
}

static int tri_ok(const float *p) {
    for (int i = 0; i < 9; i++)
        if (!isfinite(p[i]) || fabsf(p[i]) > 1e6f) return 0;
    return 1;
}

static float dist2(const float *a, const float *b) {     /* between two triangles' centres */
    float d = 0;
    for (int e = 0; e < 3; e++) {
        const float x = (a[e] + a[3 + e] + a[6 + e] - b[e] - b[3 + e] - b[6 + e]) / 3;
        d += x * x;
    }
    return d;
}

/* The kept triangle with key near p (the same model drawn again: after the camera's move is
 * taken out it lands within a few millimetres, so not on the same millimetre). */
static int hash_find(const bpr_world *w, uint64_t key, const float *p) {
    for (uint32_t i = (uint32_t)key & w->hmask;; i = (i + 1) & w->hmask) {
        const uint32_t e = w->hash[i];
        if (!e) return -1;
        if (w->t[e - 1].key == key && dist2(w->t[e - 1].p, p) < SAME * SAME) return (int)e - 1;
    }
}

static void hash_put(bpr_world *w, int idx) {
    uint32_t i = (uint32_t)w->t[idx].key & w->hmask;
    while (w->hash[i]) i = (i + 1) & w->hmask;
    w->hash[i] = (uint32_t)idx + 1;
}

static void hash_rebuild(bpr_world *w) {
    memset(w->hash, 0, sizeof *w->hash * ((size_t)w->hmask + 1));
    for (int i = 0; i < w->n; i++) hash_put(w, i);
}

bpr_world *bpr_world_new(int cap) {
    if (cap < MIN_KEPT || cap > (1 << 22)) return NULL;
    bpr_world *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    uint32_t h = 1;
    while (h < 2u * (uint32_t)cap) h <<= 1;   /* never more than half full */
    w->cap = cap;
    w->hmask = h - 1;
    w->t = malloc(sizeof *w->t * (size_t)cap);
    w->hash = calloc(h, sizeof *w->hash);
    w->cand = malloc(sizeof *w->cand * (size_t)cap);
    w->big = malloc(sizeof *w->big * (size_t)cap);
    w->stamp = calloc((size_t)cap, sizeof *w->stamp);
    w->age = malloc(sizeof *w->age * (size_t)cap);
    w->start = malloc(sizeof *w->start * (CELLS * CELLS * CELLS + 1));
    w->pkey = malloc(sizeof *w->pkey * (size_t)cap);
    w->pp = malloc(sizeof *w->pp * 9 * (size_t)cap);
    w->phash = calloc(h, sizeof *w->phash);
    w->chash = calloc(h, sizeof *w->chash);
    w->ckey = malloc(sizeof *w->ckey * (size_t)cap);
    w->cdup = malloc((size_t)cap);
    w->pair = malloc(sizeof *w->pair * 2 * (size_t)cap);
    w->wt = malloc(sizeof *w->wt * 9 * (size_t)cap);
    if (!w->t || !w->hash || !w->cand || !w->big || !w->stamp || !w->age || !w->start || !w->pkey || !w->pp ||
        !w->phash || !w->chash || !w->ckey || !w->cdup || !w->pair || !w->wt) {
        bpr_world_free(w);
        return NULL;
    }
    bpr_world_clear(w);
    for (int i = 0; i < RAYS; i++) {        /* a Fibonacci sphere: even, and the same every time */
        const float y = 1 - (2 * i + 1) / (float)RAYS, r = sqrtf(fmaxf(0, 1 - y * y));
        const float a = (float)i * 2.39996323f;
        w->dir[i][0] = r * cosf(a);
        w->dir[i][1] = y;                   /* +y up: as many rays above as below */
        w->dir[i][2] = r * sinf(a);
    }
    return w;
}

void bpr_world_free(bpr_world *w) {
    if (!w) return;
    free(w->t);
    free(w->hash);
    free(w->cand);
    free(w->big);
    free(w->stamp);
    free(w->age);
    free(w->start);
    free(w->items);
    free(w->pkey);
    free(w->pp);
    free(w->phash);
    free(w->chash);
    free(w->ckey);
    free(w->cdup);
    free(w->pair);
    free(w->wt);
    free(w);
}

/* Nothing kept, and kept space the next frame's. */
static void forget(bpr_world *w) {
    w->n = 0;
    memset(w->hash, 0, sizeof *w->hash * ((size_t)w->hmask + 1));
    static const float I[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    memcpy(w->rot, I, sizeof I);
    memset(w->move, 0, sizeof w->move);
    w->up[0] = 0, w->up[1] = 1, w->up[2] = 0;
    memset(w->seen, 0, sizeof w->seen);
}

void bpr_world_clear(bpr_world *w) {
    if (!w) return;
    forget(w);
    w->has_eye = 0;
    w->np = 0;
}

int bpr_world_count(const bpr_world *w) { return w ? w->n : 0; }

/* Whether p (kept space, metres) projects inside the frame's view (a little inside its edges). */
static int in_view(const bpr_world *w, const float view[12], const float proj[16], float s, const float p[3]) {
    const float d[3] = { p[0] - w->move[0], p[1] - w->move[1], p[2] - w->move[2] };
    const float *r = w->rot;    /* back to frame space: the transpose */
    const float f[3] = { r[0] * d[0] + r[1] * d[1] + r[2] * d[2], r[3] * d[0] + r[4] * d[1] + r[5] * d[2],
                         r[6] * d[0] + r[7] * d[1] + r[8] * d[2] };
    const float u[3] = { f[0] / s, f[1] / s, f[2] / s };
    float v[3], c[4];
    for (int e = 0; e < 3; e++) v[e] = view[e] * u[0] + view[3 + e] * u[1] + view[6 + e] * u[2] + view[9 + e];
    for (int e = 0; e < 4; e++) c[e] = proj[e] * v[0] + proj[4 + e] * v[1] + proj[8 + e] * v[2] + proj[12 + e];
    return c[3] > 0 && fabsf(c[0]) < 0.95f * c[3] && fabsf(c[1]) < 0.95f * c[3];
}

static float det3(const float a[3], const float b[3], const float c[3]) {
    return a[0] * (b[1] * c[2] - b[2] * c[1]) - b[0] * (a[1] * c[2] - a[2] * c[1]) + c[0] * (a[1] * b[2] - a[2] * b[1]);
}

static int cmp_u32(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static int key_find(const uint32_t *h, uint32_t mask, const uint64_t *keys, uint64_t key) {
    for (uint32_t i = (uint32_t)key & mask;; i = (i + 1) & mask) {
        if (!h[i]) return -1;
        if (keys[h[i] - 1] == key) return (int)h[i] - 1;
    }
}

static void key_put(uint32_t *h, uint32_t mask, uint64_t key, int idx) {
    uint32_t i = (uint32_t)key & mask;
    while (h[i]) i = (i + 1) & mask;
    h[i] = (uint32_t)idx + 1;
}

#define TRIES 48                /* single triangles tried as the move */
#define AGREE 0.03f             /* metres: a corner this near where the move takes it agrees */
#define TESTED 512              /* pairs a try is tested on, at most */
#define FITTED 4096             /* pairs the move is fitted to, at most */

/* How far the move takes the corners of pair k's frame triangle from the last update's. */
static float miss(const bpr_world *w, const float *tri, int k, const float rot[9], const float move[3]) {
    const float *a = &tri[9 * w->pair[2 * k]], *b = &w->pp[9 * w->pair[2 * k + 1]];
    float worst = 0;
    for (int v = 0; v < 3; v++) {
        float o[3];
        apply(rot, move, &a[3 * v], o);
        const float d = (o[0] - b[3 * v]) * (o[0] - b[3 * v]) + (o[1] - b[3 * v + 1]) * (o[1] - b[3 * v + 1]) +
                        (o[2] - b[3 * v + 2]) * (o[2] - b[3 * v + 2]);
        worst = fmaxf(worst, d);
    }
    return sqrtf(worst);
}

/* The move taking the frame's space into the last update's: of the triangles drawn once in
 * both (matched by their model space positions), a rigid move most of them agree on (RANSAC on
 * single triangles; those that move on their own disagree), fitted to all that agree. Returns 0
 * if there is no last update or no such move. */
static int register_frame(bpr_world *w, const float *tri, const float *local, int n, float rot[9], float move[3]) {
    memset(w->chash, 0, sizeof *w->chash * ((size_t)w->hmask + 1));
    for (int i = 0; i < n; i++) {
        w->cdup[i] = 0;
        w->ckey[i] = tri_ok(&tri[9 * i]) && tri_ok(&local[9 * i]) ? bits_key(&local[9 * i]) : 0;
        if (!w->ckey[i]) continue;
        const int j = key_find(w->chash, w->hmask, w->ckey, w->ckey[i]);
        if (j >= 0) w->cdup[i] = w->cdup[j] = 1;    /* the same model twice in a frame: which is which? */
        else key_put(w->chash, w->hmask, w->ckey[i], i);
    }
    if (!w->np) return 0;
    int np = 0;
    for (int i = 0; i < n; i++) {
        if (!w->ckey[i] || w->cdup[i]) continue;
        const int j = key_find(w->phash, w->hmask, w->pkey, w->ckey[i]);
        if (j < 0) continue;
        w->pair[2 * np] = i;
        w->pair[2 * np + 1] = j;
        np++;
    }
    if (np < 8) return 0;
    const int step = np > TESTED ? np / TESTED : 1;
    int best = 0, tested = 0;
    for (int k = 0; k < np; k += step) tested++;
    for (int t = 0; t < TRIES; t++) {
        w->seed = w->seed * 1664525u + 1013904223u;
        const int k = (int)((w->seed >> 8) % (uint32_t)np);
        const float *a = &tri[9 * w->pair[2 * k]], *b = &w->pp[9 * w->pair[2 * k + 1]];
        const float e1[3] = { a[3] - a[0], a[4] - a[1], a[5] - a[2] }, e2[3] = { a[6] - a[0], a[7] - a[1], a[8] - a[2] };
        const float cx = e1[1] * e2[2] - e1[2] * e2[1], cy = e1[2] * e2[0] - e1[0] * e2[2], cz = e1[0] * e2[1] - e1[1] * e2[0];
        if (cx * cx + cy * cy + cz * cz < 1e-4f) continue;     /* under about 0.005 m2: too small to fix it */
        float r[9], m[3];
        if (!fit(a, b, 3, r, m)) continue;
        int agree = 0;
        for (int j = 0; j < np; j += step) agree += miss(w, tri, j, r, m) <= AGREE;
        if (agree > best) {
            best = agree;
            memcpy(rot, r, sizeof r);
            memcpy(move, m, sizeof m);
        }
    }
    if (best < 8 || best * 5 < tested) return 0;   /* under a fifth agree: not the camera's move */
    /* fitted to every pair that agrees (up to FITTED) */
    const int cap = np < FITTED ? np : FITTED;
    float *pa = malloc(sizeof *pa * 18 * (size_t)cap);
    if (!pa) return 1;
    float *pb = pa + 9 * cap;
    int na = 0;
    const int fstep = np > FITTED ? np / FITTED + 1 : 1;
    for (int k = 0; k < np && na < cap; k += fstep)
        if (miss(w, tri, k, rot, move) <= AGREE) {
            memcpy(&pa[9 * na], &tri[9 * w->pair[2 * k]], sizeof *pa * 9);
            memcpy(&pb[9 * na], &w->pp[9 * w->pair[2 * k + 1]], sizeof *pb * 9);
            na++;
        }
    float r[9], m[3];
    if (na >= 3 && fit(pa, pb, 3 * na, r, m)) {
        memcpy(rot, r, sizeof r);
        memcpy(move, m, sizeof m);
    }
    free(pa);
    return 1;
}

/* a := a b (rotations, column by column), the columns made orthonormal again */
static void compose(float a[9], const float b[9]) {
    float o[9];
    for (int c = 0; c < 3; c++)
        for (int e = 0; e < 3; e++) o[3 * c + e] = a[e] * b[3 * c] + a[3 + e] * b[3 * c + 1] + a[6 + e] * b[3 * c + 2];
    for (int c = 0; c < 3; c++) {           /* Gram-Schmidt: rounding builds up over many frames */
        float *v = &o[3 * c];
        for (int p = 0; p < c; p++) {
            const float *u = &o[3 * p], d = v[0] * u[0] + v[1] * u[1] + v[2] * u[2];
            for (int e = 0; e < 3; e++) v[e] -= d * u[e];
        }
        const float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 0) for (int e = 0; e < 3; e++) v[e] /= l;
    }
    memcpy(a, o, sizeof o);
}

int bpr_world_update(bpr_world *w, const float *tri, const float *local, int n, const float view[12], const float proj[16],
                     const float up[3], float s) {
    if (!w || !view || !proj || !(s > 0) || !isfinite(s)) return 0;
    if (n < 0 || !tri) n = 0;
    if (n > w->cap) n = w->cap;
    const uint32_t f = ++w->frame;
    /* the eye, in frame space: where view takes a point to the origin, view's columns times it =
     * -translation (Cramer's rule) */
    const float *c0 = view, *c1 = view + 3, *c2 = view + 6, mt[3] = { -view[9], -view[10], -view[11] };
    const float det = det3(c0, c1, c2);
    float eye[3];
    int has_eye = 0;
    if (isfinite(det) && fabsf(det) > 1e-12f) {
        eye[0] = det3(mt, c1, c2) / det * s, eye[1] = det3(c0, mt, c2) / det * s, eye[2] = det3(c0, c1, mt) / det * s;
        has_eye = isfinite(eye[0]) && isfinite(eye[1]) && isfinite(eye[2]);
    }
    /* the frame's space into kept space, by the camera's move since the last update; none found
     * after one that was there: a new place */
    int cut = 0;
    if (local && n > 0) {
        float r[9], m[3];
        const int had = w->np > 0;
        if (register_frame(w, tri, local, n, r, m)) {
            float nm[3];
            apply(w->rot, w->move, m, nm);
            compose(w->rot, r);
            memcpy(w->move, nm, sizeof nm);
        } else if (had && w->n > 0) {
            cut = 1;
            forget(w);
        }
        memset(w->phash, 0, sizeof *w->phash * ((size_t)w->hmask + 1));
        w->np = 0;
        for (int i = 0; i < n; i++)         /* this frame's, for the next */
            if (w->ckey[i] && !w->cdup[i]) {
                w->pkey[w->np] = w->ckey[i];
                memcpy(&w->pp[9 * w->np], &tri[9 * i], sizeof *w->pp * 9);
                key_put(w->phash, w->hmask, w->ckey[i], w->np++);
            }
    }
    const float ul = up ? sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]) : 0;
    if (ul > 0 && isfinite(ul)) {           /* into kept space: rotated only */
        const float *r = w->rot;
        for (int e = 0; e < 3; e++) w->up[e] = (r[e] * up[0] + r[3 + e] * up[1] + r[6 + e] * up[2]) / ul;
    }
    if (has_eye) {
        apply(w->rot, w->move, eye, w->eye);
        w->has_eye = 1;
        for (int i = 0; i < RAYS; i++) {    /* the directions the game showed: nothing drawn there is open */
            const float p[3] = { w->eye[0] + w->dir[i][0] * 10, w->eye[1] + w->dir[i][1] * 10, w->eye[2] + w->dir[i][2] * 10 };
            if (in_view(w, view, proj, s, p)) w->seen[i] = f;
        }
    }
    for (int i = 0; i < n; i++)
        for (int v = 0; v < 3; v++) apply(w->rot, w->move, &tri[9 * i + 3 * v], &w->wt[9 * i + 3 * v]);
    tri = w->wt;
    /* how many are kept already: few of many, a new place */
    int valid = 0, known = 0;
    for (int i = 0; i < n; i++) {
        if (!tri_ok(&tri[9 * i])) continue;
        valid++;
        known += hash_find(w, local && w->ckey[i] ? w->ckey[i] : tri_key(&tri[9 * i]), &tri[9 * i]) >= 0;
    }
    if (w->n > 0 && valid >= 64 && known * 10 < valid) {
        cut = 1;
        w->n = 0;
        memset(w->hash, 0, sizeof *w->hash * ((size_t)w->hmask + 1));
        known = 0;
    }
    /* room for the new ones: those drawn longest ago go */
    const int fresh = valid - known;
    if (w->n > 0 && w->n + fresh > w->cap) {
        const int drop = w->n + fresh - w->cap < w->n ? w->n + fresh - w->cap : w->n;
        for (int i = 0; i < w->n; i++) w->age[i] = w->t[i].seen;
        qsort(w->age, (size_t)w->n, sizeof *w->age, cmp_u32);
        const uint32_t last = w->age[drop - 1];     /* the newest of those to go */
        int k = 0, dropped = 0;
        for (int i = 0; i < w->n; i++)
            if (dropped < drop && w->t[i].seen <= last) dropped++;
            else w->t[k++] = w->t[i];
        w->n = k;
        hash_rebuild(w);
    }
    for (int i = 0; i < n; i++) {
        const float *p = &tri[9 * i];
        if (!tri_ok(p)) continue;
        const uint64_t key = local && w->ckey[i] ? w->ckey[i] : tri_key(p);
        const int at = hash_find(w, key, p);
        if (at >= 0) {                      /* where it is now: the move's error doesn't build up */
            memcpy(w->t[at].p, p, sizeof w->t[at].p);
            w->t[at].seen = f;
            w->t[at].hits += w->t[at].hits < 0xFFFF;
            continue;
        }
        if (w->n >= w->cap) break;          /* more in one frame than the cache holds */
        wtri *o = &w->t[w->n];
        memcpy(o->p, p, sizeof o->p);
        o->key = key;
        o->seen = f;
        o->hits = 1;
        hash_put(w, w->n++);
    }
    /* in view and not drawn: gone. Drawn once and not again: something that moves on its own (a
     * character, an effect), wherever it is now: gone. */
    int k = 0;
    for (int i = 0; i < w->n; i++) {
        const wtri *t = &w->t[i];
        if (t->seen != f && t->hits < 2 && f - t->seen >= 2) continue;
        if (t->seen != f) {
            const float c[3] = { (t->p[0] + t->p[3] + t->p[6]) / 3, (t->p[1] + t->p[4] + t->p[7]) / 3,
                                 (t->p[2] + t->p[5] + t->p[8]) / 3 };
            if (in_view(w, view, proj, s, c)) continue;
        }
        if (k != i) w->t[k] = *t;
        k++;
    }
    if (k != w->n) {
        w->n = k;
        hash_rebuild(w);
    }
    return cut;
}

/* Where the ray o + t d (t > 0) meets triangle p, either side (Moller and Trumbore); -1 if not. */
static float ray_tri(const float o[3], const float d[3], const float *p) {
    const float e1[3] = { p[3] - p[0], p[4] - p[1], p[5] - p[2] }, e2[3] = { p[6] - p[0], p[7] - p[1], p[8] - p[2] };
    const float q[3] = { d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0] };
    const float det = e1[0] * q[0] + e1[1] * q[1] + e1[2] * q[2];
    if (!(fabsf(det) > 1e-12f)) return -1;
    const float inv = 1 / det, sv[3] = { o[0] - p[0], o[1] - p[1], o[2] - p[2] };
    const float u = (sv[0] * q[0] + sv[1] * q[1] + sv[2] * q[2]) * inv;
    if (!(u >= 0 && u <= 1)) return -1;
    const float r[3] = { sv[1] * e1[2] - sv[2] * e1[1], sv[2] * e1[0] - sv[0] * e1[2], sv[0] * e1[1] - sv[1] * e1[0] };
    const float v = (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) * inv;
    if (!(v >= 0 && u + v <= 1)) return -1;
    const float t = (e2[0] * r[0] + e2[1] * r[1] + e2[2] * r[2]) * inv;
    return t > 1e-4f ? t : -1;
}

/* Whether the ray d met triangle p from above: the side it met faces up (within 45 degrees). */
static int floor_met(const float *p, const float d[3], const float up[3]) {
    const float e1[3] = { p[3] - p[0], p[4] - p[1], p[5] - p[2] }, e2[3] = { p[6] - p[0], p[7] - p[1], p[8] - p[2] };
    const float nv[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
    float u = nv[0] * up[0] + nv[1] * up[1] + nv[2] * up[2];
    if (nv[0] * d[0] + nv[1] * d[1] + nv[2] * d[2] > 0) u = -u;     /* the side facing the ray */
    const float nn = nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2];
    return u > 0 && u * u > 0.5f * nn;
}

/* The grid over the triangles within FAR of the eye: each in the cells its box meets (start[c]
 * to start[c + 1] in items), or in big, which every ray tests, if that is more than SPAN. */
static int grid(bpr_world *w, float lo[3], float cs[3], int dim[3]) {
    const float *eye = w->eye;
    float hi[3];
    for (int e = 0; e < 3; e++) lo[e] = eye[e] + FAR, hi[e] = eye[e] - FAR;
    w->ncand = 0;
    for (int i = 0; i < w->n; i++) {
        const float *p = w->t[i].p;
        float a[3], b[3];
        int near = 1;
        for (int e = 0; e < 3; e++) {
            a[e] = fminf(p[e], fminf(p[3 + e], p[6 + e]));
            b[e] = fmaxf(p[e], fmaxf(p[3 + e], p[6 + e]));
            near &= b[e] >= eye[e] - FAR && a[e] <= eye[e] + FAR;
        }
        if (!near) continue;
        w->cand[w->ncand++] = i;
        for (int e = 0; e < 3; e++) lo[e] = fminf(lo[e], a[e]), hi[e] = fmaxf(hi[e], b[e]);
    }
    for (int e = 0; e < 3; e++) {
        lo[e] = fmaxf(lo[e], eye[e] - FAR);
        hi[e] = fminf(hi[e], eye[e] + FAR);
        if (!(hi[e] > lo[e])) hi[e] = lo[e] + 1;
        const int d = (int)ceilf((hi[e] - lo[e]) / 4.0f);  /* 4 m cells, or fewer and larger */
        dim[e] = d < 1 ? 1 : d > CELLS ? CELLS : d;
        cs[e] = (hi[e] - lo[e]) / (float)dim[e];
    }
    const int ncell = dim[0] * dim[1] * dim[2];
    memset(w->start, 0, sizeof *w->start * (size_t)(ncell + 1));
    for (int pass = 0; pass < 2; pass++) {      /* counted, then placed */
        if (pass == 1) {
            int sum = 0;
            for (int c = 0; c < ncell; c++) {
                const int k = w->start[c];
                w->start[c] = sum;
                sum += k;
            }
            w->start[ncell] = sum;
            if (sum > w->citems) {
                int *ni = realloc(w->items, sizeof *ni * (size_t)(sum > 0 ? sum : 1));
                if (!ni) return 0;
                w->items = ni;
                w->citems = sum;
            }
        }
        w->nbig = 0;
        for (int j = 0; j < w->ncand; j++) {
            const float *p = w->t[w->cand[j]].p;
            int a[3], b[3];
            for (int e = 0; e < 3; e++) {
                const float mn = fminf(p[e], fminf(p[3 + e], p[6 + e])), mx = fmaxf(p[e], fmaxf(p[3 + e], p[6 + e]));
                const float fa = floorf((mn - lo[e]) / cs[e]), fb = floorf((mx - lo[e]) / cs[e]);
                a[e] = fa < 0 ? 0 : fa >= (float)dim[e] ? dim[e] - 1 : (int)fa;
                b[e] = fb < 0 ? 0 : fb >= (float)dim[e] ? dim[e] - 1 : (int)fb;
            }
            if ((b[0] - a[0] + 1) * (b[1] - a[1] + 1) * (b[2] - a[2] + 1) > SPAN) {
                w->big[w->nbig++] = w->cand[j];
                continue;
            }
            for (int z = a[2]; z <= b[2]; z++)
                for (int y = a[1]; y <= b[1]; y++)
                    for (int x = a[0]; x <= b[0]; x++) {
                        const int c = (z * dim[1] + y) * dim[0] + x;
                        if (pass == 0) w->start[c]++;
                        else w->items[w->start[c]++] = w->cand[j];
                    }
        }
    }
    for (int c = ncell; c > 0; c--) w->start[c] = w->start[c - 1];     /* start[c] ran to c + 1's */
    w->start[0] = 0;
    return 1;
}

/* The nearest triangle ray d from the eye meets within FAR, through the grid's cells in order
 * (Amanatides and Woo) from where it enters the grid; -1 if none. */
static int cast(bpr_world *w, const float d[3], const float lo[3], const float cs[3], const int dim[3], float *dist) {
    const float *eye = w->eye;
    const uint32_t mark = ++w->rays;
    if (!mark) {                                /* wrapped: the marks start afresh */
        memset(w->stamp, 0, sizeof *w->stamp * (size_t)w->cap);
        w->rays = 1;
    }
    float best = FAR;
    int bi = -1;
    for (int j = 0; j < w->nbig; j++) {
        const float t = ray_tri(eye, d, w->t[w->big[j]].p);
        if (t > 0 && t < best) best = t, bi = w->big[j];
    }
    float t0 = 0, t1 = FAR;
    for (int e = 0; e < 3; e++) {
        const float hi = lo[e] + cs[e] * (float)dim[e];
        if (fabsf(d[e]) < 1e-9f) {
            if (eye[e] < lo[e] || eye[e] > hi) t1 = -1;
            continue;
        }
        float ta = (lo[e] - eye[e]) / d[e], tb = (hi - eye[e]) / d[e];
        if (ta > tb) { const float x = ta; ta = tb; tb = x; }
        t0 = fmaxf(t0, ta);
        t1 = fminf(t1, tb);
    }
    if (t0 <= t1 && t0 < best) {
        int c[3], step[3];
        float next[3], delta[3];
        for (int e = 0; e < 3; e++) {
            const float fc = floorf((eye[e] + d[e] * t0 - lo[e]) / cs[e]);
            c[e] = fc < 0 ? 0 : fc >= (float)dim[e] ? dim[e] - 1 : (int)fc;
            step[e] = d[e] > 0 ? 1 : -1;
            if (fabsf(d[e]) < 1e-9f) {
                next[e] = delta[e] = INFINITY;
                continue;
            }
            next[e] = (lo[e] + (float)(c[e] + (d[e] > 0)) * cs[e] - eye[e]) / d[e];
            delta[e] = cs[e] / fabsf(d[e]);
        }
        for (;;) {
            const int cell = (c[2] * dim[1] + c[1]) * dim[0] + c[0];
            for (int k = w->start[cell]; k < w->start[cell + 1]; k++) {
                const int ti = w->items[k];
                if (w->stamp[ti] == mark) continue;     /* tested in a cell before */
                w->stamp[ti] = mark;
                const float t = ray_tri(eye, d, w->t[ti].p);
                if (t > 0 && t < best) best = t, bi = ti;
            }
            const int e = next[0] < next[1] ? (next[0] < next[2] ? 0 : 2) : (next[1] < next[2] ? 1 : 2);
            if (best <= next[e] || next[e] > t1) break;    /* nothing nearer further on */
            c[e] += step[e];
            if (c[e] < 0 || c[e] >= dim[e]) break;
            next[e] += delta[e];
        }
    }
    *dist = best;
    return bi;
}

int bpr_world_room(bpr_world *w, bpr_room *r) {
    if (!w || !r || !w->has_eye || w->n < MIN_KEPT) return 0;
    float lo[3], cs[3];
    int dim[3];
    if (!grid(w, lo, cs, dim)) return 0;
    int met[RAYS], top = 0, roofed = 0;
    float at[RAYS];
    const float down[3] = { -w->up[0], -w->up[1], -w->up[2] };
    for (int i = 0; i < RAYS; i++) {
        met[i] = cast(w, w->dir[i], lo, cs, dim, &at[i]);
        if (w->dir[i][0] * w->up[0] + w->dir[i][1] * w->up[1] + w->dir[i][2] * w->up[2] > 0.7071f) {
            top++;                              /* within 45 degrees of up, meeting a ceiling (not a wall) */
            roofed += met[i] >= 0 && floor_met(w->t[met[i]].p, w->dir[i], down);
        }
    }
    /* A ray that meets nothing is open where the game showed that way, or under the sky; under a
     * roof, one never in view more likely meets a wall the game hasn't drawn (behind the camera),
     * so it counts by how much of the sky overhead is open. */
    const float roof = top ? (float)roofed / (float)top : 0;
    float counted = 0, sum = 0;
    int hits = 0;
    for (int i = 0; i < RAYS; i++) {
        const int ti = met[i];
        if (ti >= 0 && floor_met(w->t[ti].p, w->dir[i], w->up)) continue;     /* floor: encloses nothing */
        if (ti >= 0) counted += 1, hits++, sum += at[i];
        else counted += w->seen[i] ? 1.0f : 1.0f - roof;
    }
    if (!hits) {
        *r = NONE;
        return 1;
    }
    r->open = 1.0f - (float)hits / counted;
    r->size = sum / (float)hits;
    r->decay = eyring(r->size, r->open);
    return 1;
}

static const int COMB[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
static const int ALLP[4] = { 556, 441, 341, 225 };
#define SPREAD 23               /* the right channel's delays are longer by this */

/* A delay of n samples at 44.1 kHz at this rate, within 1..max (in float: no int overflow). */
static int delay(int n, float k, int max) {
    const float d = (float)n * k;
    return d < 1 ? 1 : d > (float)max ? max : (int)d;
}

/* Feedback state too small to hear, flushed: a subnormal float is slow on many CPUs. */
static float flush(float x) { return fabsf(x) < 1e-20f ? 0.0f : x; }

void bpr_reverb_run(bpr_reverb_state *s, bpr_room r, const int16_t *send, int16_t *mix, int frames, int rate) {
    if (frames <= 0 || rate <= 0) return;
    if (s->rate != rate) {
        memset(s, 0, sizeof *s);
        s->rate = rate;
    }
    const float open = r.open >= 0 && r.open <= 1 ? r.open : 1;      /* NaN: open */
    const float decay = isfinite(r.decay) && r.decay > 0 ? r.decay : 0;
    /* Freeverb's delays are for 44.1 kHz, scaled to the rate up to 48 kHz; above, 48 kHz's: shorter
     * in time, but each still its own (scaled further, all would meet the buffers' end as one). */
    const float k = fminf((float)rate, 48000.0f) / 44100.0f;
    int cl[2][8], al[2][4];
    float g[2][8];
    for (int ch = 0; ch < 2; ch++) {
        for (int i = 0; i < 8; i++) {
            cl[ch][i] = delay(COMB[i] + ch * SPREAD, k, 2048);
            /* the feedback that takes the comb's loop down 60 dB in the decay time */
            g[ch][i] = decay > 0 ? fminf(powf(10.0f, -3.0f * (float)cl[ch][i] / ((float)rate * decay)), 0.999f) : 0;
        }
        for (int i = 0; i < 4; i++) al[ch][i] = delay(ALLP[i] + ch * SPREAD, k, 640);
    }
    /* How loud the reverb is against the direct sound: by the room constant R = S a / (1 - a), S the
     * surface round the listener at the room's size, a its absorption with what is open taking all
     * (Sabine's reverberant field, 4 / R). A small closed room is loud (a closed 6.6 m room about
     * 0.75), a hall less, open ground next to nothing; no decay: nothing comes back. */
    const float size = isfinite(r.size) && r.size > 0 ? r.size : 0, ab = absorption(open);
    const float rc = 4 * 3.14159265f * size * size * ab / fmaxf(1 - ab, 1e-6f);
    const float wet = decay > 0 && ab < 1 ? fminf(1, 10 / sqrtf(fmaxf(rc, 1e-6f))) : 0;
    const float damp = 0.2f;
    for (int f = 0; f < frames; f++) {
        const float in = 0.015f * ((float)send[2 * f] + (float)send[2 * f + 1]);
        for (int ch = 0; ch < 2; ch++) {
            float out = 0;
            for (int i = 0; i < 8; i++) {
                float *buf = s->comb[ch][i];
                int p = s->ci[ch][i];           /* a local index: bounded whatever the state holds */
                if (p < 0 || p >= cl[ch][i]) p = 0;
                const float y = buf[p];
                s->damp[ch][i] = flush(y * (1 - damp) + s->damp[ch][i] * damp);
                buf[p] = flush(in + s->damp[ch][i] * g[ch][i]);
                s->ci[ch][i] = p + 1;
                out += y;
            }
            for (int i = 0; i < 4; i++) {
                float *buf = s->allp[ch][i];
                int p = s->ai[ch][i];
                if (p < 0 || p >= al[ch][i]) p = 0;
                const float y = buf[p];
                buf[p] = flush(out + y * 0.5f);
                s->ai[ch][i] = p + 1;
                out = y - out;
            }
            const float m = (float)mix[2 * f + ch] + out * wet;
            mix[2 * f + ch] = (int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
        }
    }
}
