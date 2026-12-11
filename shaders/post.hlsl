// SPDX-License-Identifier: MPL-2.0
// The window's last passes over the picture (src/post.c): FXAA at the picture's own size, then
// one pass into the window that scales it (sharp bilinear, nearest or linear), sharpens it and
// gives it a CRT's or an LCD's look. They draw only what is shown, never into VRAM.

// The picture: a target's texture, of which the top-left P.xy texels are the PSP's 480 x 272
// times the scale.
[[vk::combinedImageSampler]][[vk::binding(0, 2)]] Texture2D<float4> D : register(t0, space2);
[[vk::combinedImageSampler]][[vk::binding(0, 2)]] SamplerState DS : register(s0, space2);

[[vk::binding(0, 3)]] cbuffer U : register(b0, space3) {
    float4 P;       // the picture's texels used (x, y); the rectangle drawn into, in pixels (z, w)
    float4 Q;       // sharpening 0..1; look (0 none, 1 CRT, 2 LCD); filter (0 sharp bilinear, 1 nearest, 2 linear)
};

struct VSO {
    float4 pos : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;      // 0..1 over the rectangle drawn into
};

// One triangle over the viewport: ids 0, 1, 2 at (0, 0), (2, 0), (0, 2) in uv.
VSO vs_post(uint id : SV_VertexID) {
    VSO o;
    const float2 p = float2((id << 1) & 2, id & 2);
    o.uv = p;
    o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

float2 dims() {
    float2 d;
    D.GetDimensions(d.x, d.y);
    return d;
}

// A texel position (texels, 0..P.xy) sampled linearly, kept within the used part.
float3 at(float2 t) {
    const float2 c = clamp(t, 0.5, P.xy - 0.5);
    return D.SampleLevel(DS, c / dims(), 0).rgb;
}

float luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }

// FXAA (after Timothy Lottes' FXAA 3.11, its quality preset's steps): an edge's direction from
// the luma around the pixel, its two ends searched along it, and the pixel's colour taken from
// across the edge by how far it is from the nearer end; a lone bright or dark pixel is blended
// with its neighbours (subpixel aliasing).
float4 ps_fxaa(VSO i) : SV_Target {
    const float2 t = i.uv * P.xy;
    const float3 cM = at(t);
    const float lM = luma(cM), lN = luma(at(t + float2(0, -1))), lS = luma(at(t + float2(0, 1)));
    const float lW = luma(at(t + float2(-1, 0))), lE = luma(at(t + float2(1, 0)));
    const float lMax = max(lM, max(max(lN, lS), max(lW, lE)));
    const float lMin = min(lM, min(min(lN, lS), min(lW, lE)));
    const float range = lMax - lMin;
    if (range < max(0.0312, lMax * 0.125)) return float4(cM, 1);

    const float lNW = luma(at(t + float2(-1, -1))), lNE = luma(at(t + float2(1, -1)));
    const float lSW = luma(at(t + float2(-1, 1))), lSE = luma(at(t + float2(1, 1)));
    const float eH = abs(-2 * lW + lNW + lSW) + 2 * abs(-2 * lM + lN + lS) + abs(-2 * lE + lNE + lSE);
    const float eV = abs(-2 * lN + lNW + lNE) + 2 * abs(-2 * lM + lW + lE) + abs(-2 * lS + lSW + lSE);
    const bool horz = eH >= eV;
    const float l1 = horz ? lN : lW, l2 = horz ? lS : lE;
    const bool first = abs(l1 - lM) >= abs(l2 - lM);
    const float grad = 0.25 * max(abs(l1 - lM), abs(l2 - lM));
    const float stepLen = first ? -1.0 : 1.0;
    const float lLocal = 0.5 * ((first ? l1 : l2) + lM);

    // Along the edge, from half a texel toward the side with the larger step.
    const float2 across = horz ? float2(0, stepLen) : float2(stepLen, 0);
    const float2 along = horz ? float2(1, 0) : float2(0, 1);
    const float2 c = t + 0.5 * across;
    float2 p1 = c - along, p2 = c + along;
    float e1 = luma(at(p1)) - lLocal, e2 = luma(at(p2)) - lLocal;
    bool r1 = abs(e1) >= grad, r2 = abs(e2) >= grad;
    const float STEPS[10] = { 1, 1, 1, 1, 1.5, 2, 2, 2, 4, 8 };
    [loop] for (int k = 0; k < 10 && !(r1 && r2); k++) {
        if (!r1) { p1 -= along * STEPS[k]; e1 = luma(at(p1)) - lLocal; r1 = abs(e1) >= grad; }
        if (!r2) { p2 += along * STEPS[k]; e2 = luma(at(p2)) - lLocal; r2 = abs(e2) >= grad; }
    }
    const float d1 = dot(t - p1, along), d2 = dot(p2 - t, along);
    const bool near1 = d1 < d2;
    const float off = 0.5 - min(d1, d2) / (d1 + d2);
    const bool fits = ((near1 ? e1 : e2) < 0) != (lM < lLocal);    // the end's luma crosses the edge's middle
    const float lAvg = (2 * (lN + lS + lW + lE) + lNW + lNE + lSW + lSE) / 12;
    const float s1 = saturate(abs(lAvg - lM) / range);
    const float s2 = (-2 * s1 + 3) * s1 * s1;
    const float o = max(fits ? off : 0, s2 * s2 * 0.75);
    return float4(at(t + o * across), 1);
}

// The texel position the filter samples for output uv: sharp bilinear keeps each texel a
// square of whole output pixels and blends only at its edges.
float2 sample_pos(float2 uv) {
    const float2 t = uv * P.xy;
    if (Q.z == 1) return floor(t) + 0.5;                    // nearest
    if (Q.z == 2) return t;                                 // linear
    const float2 k = max(P.zw / P.xy, 1.0);                 // output pixels per texel
    const float2 d = frac(t) - 0.5;
    const float2 r = 0.5 - 0.5 / k;
    return floor(t) + (d - clamp(d, -r, r)) * k + 0.5;
}

// Contrast-adaptive sharpening (after AMD's CAS): the cross of texels around p pulls the
// colour away from them, less where the area is already at its brightest or darkest.
float3 sharpen(float2 p, float amount) {
    const float3 m = at(p), n = at(p + float2(0, -1)), s = at(p + float2(0, 1));
    const float3 w = at(p + float2(-1, 0)), e = at(p + float2(1, 0));
    const float3 mn = min(m, min(min(n, s), min(w, e))), mx = max(m, max(max(n, s), max(w, e)));
    const float3 amp = sqrt(saturate(min(mn, 1 - mx) / max(mx, 1e-4)));
    const float3 wt = amp * (-1 / lerp(8.0, 5.0, amount));
    return saturate((m + (n + s + w + e) * wt) / (1 + 4 * wt));
}

float4 ps_post(VSO i) : SV_Target {
    // The looks' cells: PSP lines down, and as many across as square cells fit (480, or more when
    // widescreen stretched the picture wider).
    const float k = P.w / 272;                              // output pixels per PSP line
    const float2 n = float2(round(P.z / k), 272);          // 480 exactly at the PSP's aspect (the width is rounded)
    float2 p = sample_pos(i.uv);
    if (P.y < 1.5 * 272) {      // the PSP's size: each line's or pixel's own colour (a larger picture keeps its detail)
        if (Q.y == 1) p.y = (floor(i.uv.y * 272) + 0.5) * P.y / 272;
        if (Q.y == 2) p = (floor(i.uv * n) + 0.5) * P.xy / n;
    }
    float3 c = Q.x > 0 ? sharpen(p, Q.x) : at(p);
    if (Q.y == 1) {
        // Scanlines: each line a beam across its row, wider when brighter; an aperture grille
        // of red, green and blue columns. Both fade in from 2 pixels a line (none) to 4 (full).
        const float d = frac(i.uv.y * 272) - 0.5;
        const float w = lerp(0.28, 0.42, luma(c));
        const float beam = exp(-d * d / (2 * w * w)) * 1.3;
        float3 mask = 0.85;
        mask[(uint)i.pos.x % 3] = 1.15;
        const float f = saturate((k - 2) / 2);
        c = saturate(lerp(c, c * beam * mask, f));
    } else if (Q.y == 2) {
        // A grid: a darker line between PSP pixels, about an output pixel wide, and each pixel's
        // thirds leaning red, green and blue. Fades in from 2 output pixels a pixel (none) to 4.
        const float2 g = frac(i.uv * n);
        const float2 edge = min(g, 1 - g) * k;              // output pixels to the pixel's edge
        const float seam = min(smoothstep(0.0, 1.0, edge.x), smoothstep(0.0, 1.0, edge.y));
        float3 tint = 0.92;
        tint[min((uint)(g.x * 3), 2u)] = 1.08;
        const float f = saturate((k - 2) / 2);
        c = saturate(lerp(c, c * lerp(0.7, 1.0, seam) * tint, f));
    }
    return float4(c, 1);
}
