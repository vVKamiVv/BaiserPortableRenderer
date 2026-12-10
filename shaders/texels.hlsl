// SPDX-License-Identifier: MPL-2.0
// A texture over framebuffers the GPU drew, built on the GPU as a copy-back to VRAM and
// psp_tex_fetch would build it (backend.c, gpu_texels), with no read-back: guest VRAM's bytes
// over the texture's span are uploaded to S, cs_zpack writes the depth the GPU drew there
// (older than the pictures) as zsync would, cs_pack writes each such target's picture over
// them as VRAM stores it (its format and stride: a 1x pixel, with a scale its scale x scale
// block's mean, rounded, as vram_sync takes it), and cs_decode reads the texels from those
// bytes in the texture's own format -- which may differ from the target's, as when a game reads
// a 16-bit picture as 32-bit texels. Written as RGBA8, one uint a texel, as the CPU's decode.

[[vk::combinedImageSampler]][[vk::binding(0, 0)]] Texture2D<float4> P : register(t0, space0);
[[vk::combinedImageSampler]][[vk::binding(0, 0)]] SamplerState PS : register(s0, space0);
[[vk::binding(0, 1)]] RWByteAddressBuffer S : register(u0, space1);    // the span's bytes
[[vk::binding(1, 1)]] RWByteAddressBuffer T : register(u1, space1);    // the texels (cs_decode)
[[vk::binding(0, 2)]] cbuffer C : register(b0, space2) {
    int4 c;
    int4 r;     // cs_pack: the rows and columns a copy-back writes, x0 y0 x1 y1
};

// cs_pack, a thread a 32-bit word of the target's rows r.y..r.w: c.x its first byte in S (below 0
// when it begins before the span), c.y its stride, c.z format | scale << 4, c.w S's bytes. Only
// pixels in r's columns are written, as vram_sync writes them; VRAM's bytes stay elsewhere.
uint stored(uint x, uint y, uint fmt, uint sc) {
    uint4 acc = 0;
    for (uint j = 0; j < sc; j++)
        for (uint i = 0; i < sc; i++)
            acc += (uint4)(P.Load(int3(x * sc + i, y * sc + j, 0)) * 255.0 + 0.5);
    const uint n = sc * sc;
    const uint4 p = (acc + n / 2) / n;
    if (fmt == 0) return p.r >> 3 | (p.g >> 2) << 5 | (p.b >> 3) << 11;
    if (fmt == 1) return p.r >> 3 | (p.g >> 3) << 5 | (p.b >> 3) << 10 | (p.a >> 7) << 15;
    if (fmt == 2) return p.r >> 4 | (p.g >> 4) << 4 | (p.b >> 4) << 8 | (p.a >> 4) << 12;
    return p.r | p.g << 8 | p.b << 16 | p.a << 24;
}

[numthreads(64, 1, 1)]
void cs_pack(uint3 id : SV_DispatchThreadID) {
    const uint stride = (uint)c.y, fmt = (uint)c.z & 15, sc = ((uint)c.z >> 4) & 15;
    const uint per = fmt == 3 ? 1 : 2, wpr = stride / per;     // pixels a word, words a row
    const uint y = (uint)r.y + id.x / wpr, x = id.x % wpr * per;
    const bool in0 = x >= (uint)r.x && x < (uint)r.z, in1 = per == 2 && x + 1 >= (uint)r.x && x + 1 < (uint)r.z;
    if (y >= (uint)r.w || !(in0 || in1)) return;
    const int at = c.x + (int)((y * stride + x) * (4 / per));
    if (at < 0 || at + 4 > c.w) return;
    if (per == 1) { S.Store((uint)at, stored(x, y, fmt, sc)); return; }
    const uint old = S.Load((uint)at);
    const uint lo = in0 ? stored(x, y, fmt, sc) : old & 0xFFFF, hi = in1 ? stored(x + 1, y, fmt, sc) : old >> 16;
    S.Store((uint)at, lo | hi << 16);
}

// cs_zpack, a thread a 32-bit word (two depths) of a depth buffer's rows r.y..r.w, from P (the
// depth texture, or its resolved colour copy with MSAA): c.x its first byte in S, c.y its width,
// c.z the scale, c.w S's bytes. Each depth as zsync stores it: the sample at x * sc + k,
// y * sc + k (k = sc * 7 / 16), in 16 bits; only r's columns are written.
uint zstored(uint x, uint y, uint sc) {
    const uint k = sc * 7 / 16;
    return (uint)(saturate(P.Load(int3(x * sc + k, y * sc + k, 0)).r) * 65535.0 + 0.5);
}

[numthreads(64, 1, 1)]
void cs_zpack(uint3 id : SV_DispatchThreadID) {
    const uint zbw = (uint)c.y, sc = (uint)c.z, wpr = zbw / 2;
    const uint y = (uint)r.y + id.x / wpr, x = id.x % wpr * 2;
    const bool in0 = x >= (uint)r.x && x < (uint)r.z, in1 = x + 1 >= (uint)r.x && x + 1 < (uint)r.z;
    if (y >= (uint)r.w || !(in0 || in1)) return;
    const int at = c.x + (int)((y * zbw + x) * 2);
    if (at < 0 || at + 4 > c.w) return;
    const uint old = S.Load((uint)at);
    const uint lo = in0 ? zstored(x, y, sc) : old & 0xFFFF, hi = in1 ? zstored(x + 1, y, sc) : old >> 16;
    S.Store((uint)at, lo | hi << 16);
}

// cs_decode, a thread a texel: c.x the texture's first byte in S, c.y bw | format << 16,
// c.z w | h << 16, c.w the columns read (0 past them, as snapshot() leaves a row past the stride).
uint wide5(uint v) { return v << 3 | v >> 2; }
uint wide6(uint v) { return v << 2 | v >> 4; }

[numthreads(8, 8, 1)]
void cs_decode(uint3 id : SV_DispatchThreadID) {
    const uint bw = (uint)c.y & 0xFFFF, fmt = (uint)c.y >> 16, w = (uint)c.z & 0xFFFF, h = (uint)c.z >> 16;
    if (id.x >= w || id.y >= h) return;
    if (id.x >= (uint)c.w) { T.Store((id.y * w + id.x) * 4, 0); return; }
    const uint at = (uint)c.x + (id.y * bw + id.x) * (fmt == 3 ? 4 : 2);
    const uint word = S.Load(at & ~3u), v = fmt == 3 ? word : (word >> ((at & 2) * 8)) & 0xFFFF;
    uint4 o;
    if (fmt == 0)      o = uint4(wide5(v & 31), wide6(v >> 5 & 63), wide5(v >> 11 & 31), 255);
    else if (fmt == 1) o = uint4(wide5(v & 31), wide5(v >> 5 & 31), wide5(v >> 10 & 31), v >> 15 ? 255 : 0);
    else if (fmt == 2) o = uint4(v & 15, v >> 4 & 15, v >> 8 & 15, v >> 12) * 17;
    else               o = uint4(v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24);
    T.Store((id.y * w + id.x) * 4, o.r | o.g << 8 | o.b << 16 | o.a << 24);
}
