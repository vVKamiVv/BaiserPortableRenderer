/* SPDX-License-Identifier: MPL-2.0 */
/* Geometry-aware reverb: see acoustics.h. */
#include "acoustics.h"

#include <math.h>
#include <string.h>

#define GX 16
#define GY 9
#define FAR 100.0f              /* metres: past this, open */
#define ABSORB 0.25f            /* the walls' absorption, one value for every surface */
#define BUDGET 500000           /* sample tests a frame: past it, the rest of the triangles are left out */

static const bpr_room NONE = { 0, 1, 0 };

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
    /* Eyring: RT60 = 0.161 V / (-S ln(1 - a)), with the mean free path 4V / S taken as the mean
     * distance, and what is open as a surface that absorbs all. */
    const float a = (1 - r.open) * ABSORB + r.open;
    r.decay = a < 1 ? fminf(0.04f * r.size / -logf(1 - a), 8) : 0;
    return r;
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
    const float k = (float)rate / 44100.0f;  /* Freeverb's delays are for 44.1 kHz */
    int cl[2][8], al[2][4];
    float g[2][8];
    for (int ch = 0; ch < 2; ch++) {
        for (int i = 0; i < 8; i++) {
            cl[ch][i] = delay(COMB[i] + ch * SPREAD, k, 2048);     /* up to 48 kHz in full */
            /* the feedback that takes the comb's loop down 60 dB in the decay time */
            g[ch][i] = decay > 0 ? fminf(powf(10.0f, -3.0f * (float)cl[ch][i] / ((float)rate * decay)), 0.999f) : 0;
        }
        for (int i = 0; i < 4; i++) al[ch][i] = delay(ALLP[i] + ch * SPREAD, k, 640);
    }
    /* no decay: nothing comes back; open ground: little */
    const float wet = decay > 0 ? (1 - open) * (1 - open) : 0;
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
