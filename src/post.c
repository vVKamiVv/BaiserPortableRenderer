/* SPDX-License-Identifier: MPL-2.0 */
/* The window's last passes over the picture (shaders/post.hlsl): FXAA at the picture's own size
 * into a texture of its own, then one pass into the rectangle shown that scales, sharpens and
 * gives the CRT or LCD look. Only what is shown: VRAM and the backend's picture stay as drawn. */

#include "internal.h"

#include "shaders/post_dxil.h"
#include "shaders/post_spirv.h"
#include "shaders/post_msl.h"

static void *g_mu;                      /* SDL_GetAtomicPointer: the window's thread and a screenshot's may both draw */
static SDL_GPUDevice *g_dev;
static SDL_GPUShader *g_vs, *g_fxaa, *g_ps;
static SDL_GPUSampler *g_smp;
#define NPIPES 8                        /* two shaders over the formats a window and a screenshot use */
static struct { SDL_GPUShader *ps; SDL_GPUTextureFormat fmt; SDL_GPUGraphicsPipeline *p; } g_pipes[NPIPES];
static SDL_GPUTexture *g_mid;           /* FXAA's output, the largest picture yet (P.xy is the used part) */
static int g_mid_w, g_mid_h;
static int g_failed;                    /* making them failed once: not tried again */

static int init(SDL_GPUDevice *dev) {
    if (g_dev) return g_dev == dev ? 0 : -1;   /* one device for the process's life */
    if (g_failed) return -1;
    const SDL_GPUShaderFormat have = SDL_GetGPUShaderFormats(dev);
    const int k = (have & SDL_GPU_SHADERFORMAT_DXIL) ? 0 : (have & SDL_GPU_SHADERFORMAT_SPIRV) ? 1
                : (have & SDL_GPU_SHADERFORMAT_MSL) ? 2 : -1;
    if (k < 0) return -1;
#define CODE(n) (k == 0 ? post_##n##_dxil : k == 1 ? post_##n##_spirv : post_##n##_msl)
#define SIZE(n) (k == 0 ? sizeof post_##n##_dxil : k == 1 ? sizeof post_##n##_spirv : sizeof post_##n##_msl)
    const SDL_GPUShaderFormat fmt = k == 0 ? SDL_GPU_SHADERFORMAT_DXIL : k == 1 ? SDL_GPU_SHADERFORMAT_SPIRV
                                                                       : SDL_GPU_SHADERFORMAT_MSL;
    const SDL_GPUShaderCreateInfo vs = { .code_size = SIZE(vs), .code = CODE(vs), .entrypoint = "vs_post",
                                         .format = fmt, .stage = SDL_GPU_SHADERSTAGE_VERTEX };
    const SDL_GPUShaderCreateInfo fx = { .code_size = SIZE(fxaa), .code = CODE(fxaa), .entrypoint = "ps_fxaa",
                                         .format = fmt, .stage = SDL_GPU_SHADERSTAGE_FRAGMENT,
                                         .num_samplers = 1, .num_uniform_buffers = 1 };
    SDL_GPUShaderCreateInfo ps = fx;
    ps.code_size = SIZE(ps);
    ps.code = CODE(ps);
    ps.entrypoint = "ps_post";
#undef CODE
#undef SIZE
    const SDL_GPUSamplerCreateInfo si = {
        .min_filter = SDL_GPU_FILTER_LINEAR, .mag_filter = SDL_GPU_FILTER_LINEAR,
        .mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST, .address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
        .address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE, .address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE };
    g_vs = SDL_CreateGPUShader(dev, &vs);
    g_fxaa = SDL_CreateGPUShader(dev, &fx);
    g_ps = SDL_CreateGPUShader(dev, &ps);
    g_smp = SDL_CreateGPUSampler(dev, &si);
    if (!g_vs || !g_fxaa || !g_ps || !g_smp) {
        SDL_Log("bpr: post-processing off: %s", SDL_GetError());
        if (g_vs) SDL_ReleaseGPUShader(dev, g_vs);
        if (g_fxaa) SDL_ReleaseGPUShader(dev, g_fxaa);
        if (g_ps) SDL_ReleaseGPUShader(dev, g_ps);
        if (g_smp) SDL_ReleaseGPUSampler(dev, g_smp);
        g_vs = g_fxaa = g_ps = NULL;
        g_smp = NULL;
        g_failed = 1;
        return -1;
    }
    g_dev = dev;
    return 0;
}

static SDL_GPUGraphicsPipeline *pipe_for(SDL_GPUShader *ps, SDL_GPUTextureFormat fmt) {
    int i = 0;
    for (; i < NPIPES && g_pipes[i].p; i++)
        if (g_pipes[i].ps == ps && g_pipes[i].fmt == fmt) return g_pipes[i].p;
    if (i == NPIPES) {
        static int told;
        if (!told) { told = 1; SDL_Log("bpr: post-processing: no room for a pipeline for format %d; drawn plain", (int)fmt); }
        return NULL;
    }
    const SDL_GPUColorTargetDescription ct = { .format = fmt };
    const SDL_GPUGraphicsPipelineCreateInfo pi = {
        .vertex_shader = g_vs, .fragment_shader = ps, .primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
        .rasterizer_state = { .fill_mode = SDL_GPU_FILLMODE_FILL, .cull_mode = SDL_GPU_CULLMODE_NONE },
        .target_info = { .color_target_descriptions = &ct, .num_color_targets = 1 } };
    SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(g_dev, &pi);
    if (p) { g_pipes[i].ps = ps; g_pipes[i].fmt = fmt; g_pipes[i].p = p; }
    else { SDL_Log("bpr: post-processing off: %s", SDL_GetError()); g_failed = 1; }   /* not every frame */
    return p;
}

/* One full-viewport triangle of ps over (x, y, w, h) of dst, sampling src. */
static void pass(SDL_GPUCommandBuffer *cmd, SDL_GPUGraphicsPipeline *p, SDL_GPUTexture *src, SDL_GPUTexture *dst,
                 int load, int x, int y, int w, int h, const float u[8]) {
    const SDL_GPUColorTargetInfo ci = { .texture = dst, .load_op = load ? SDL_GPU_LOADOP_LOAD : SDL_GPU_LOADOP_DONT_CARE,
                                        .store_op = SDL_GPU_STOREOP_STORE, .cycle = !load };
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cmd, &ci, 1, NULL);
    if (!rp) return;
    const SDL_GPUViewport vp = { (float)x, (float)y, (float)w, (float)h, 0, 1 };
    const SDL_Rect sc = { x, y, w, h };
    SDL_BindGPUGraphicsPipeline(rp, p);
    SDL_SetGPUViewport(rp, &vp);
    SDL_SetGPUScissor(rp, &sc);
    const SDL_GPUTextureSamplerBinding sb = { src, g_smp };
    SDL_BindGPUFragmentSamplers(rp, 0, &sb, 1);
    SDL_PushGPUFragmentUniformData(cmd, 0, u, 8 * sizeof(float));
    SDL_DrawGPUPrimitives(rp, 3, 1, 0, 0);
    SDL_EndGPURenderPass(rp);
}

int bpr_post_draw(SDL_GPUCommandBuffer *cmd, SDL_GPUDevice *dev, SDL_GPUTexture *src, int pw, int ph,
                  SDL_GPUTexture *dst, SDL_GPUTextureFormat fmt, int x, int y, int w, int h, const bpr_post *o) {
    SDL_Mutex *mu = (SDL_Mutex *)SDL_GetAtomicPointer(&g_mu);
    if (!mu) {                          /* made once, whichever thread comes first */
        mu = SDL_CreateMutex();
        if (!mu) return -1;
        if (!SDL_CompareAndSwapAtomicPointer(&g_mu, NULL, mu)) { SDL_DestroyMutex(mu); mu = (SDL_Mutex *)SDL_GetAtomicPointer(&g_mu); }
    }
    SDL_LockMutex(mu);
    int r = -1;
    if (init(dev) == 0 && !g_failed) {
        SDL_GPUGraphicsPipeline *pp = pipe_for(g_ps, fmt);
        SDL_GPUGraphicsPipeline *pf = o->fxaa ? pipe_for(g_fxaa, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM) : NULL;
        if (pf && (g_mid_w < pw || g_mid_h < ph)) {       /* grown only: smaller pictures use its corner */
            const int mw = SDL_max(g_mid_w, pw), mh = SDL_max(g_mid_h, ph);
            if (g_mid) SDL_ReleaseGPUTexture(g_dev, g_mid);
            const SDL_GPUTextureCreateInfo ti = {
                .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
                .width = (Uint32)mw, .height = (Uint32)mh, .layer_count_or_depth = 1, .num_levels = 1 };
            g_mid = SDL_CreateGPUTexture(g_dev, &ti);
            g_mid_w = g_mid ? mw : 0;
            g_mid_h = g_mid ? mh : 0;
            if (!g_mid) pf = NULL;
        }
        if (pp) {
            SDL_GPUTexture *s = src;
            if (pf && g_mid) {
                const float u[8] = { (float)pw, (float)ph, (float)pw, (float)ph, 0, 0, 0, 0 };
                pass(cmd, pf, src, g_mid, 0, 0, 0, pw, ph, u);
                s = g_mid;
            }
            const float u[8] = { (float)pw, (float)ph, (float)w, (float)h,
                                 SDL_clamp(o->sharpen, 0.0f, 1.0f), (float)o->look, (float)o->filter, 0 };
            pass(cmd, pp, s, dst, 1, x, y, w, h, u);
            r = 0;
        }
    }
    SDL_UnlockMutex(mu);
    return r;
}
