/* SPDX-License-Identifier: MPL-2.0 */
/* The SDL3 platform layer. See include/bpr/platform.h. */

#include "bpr/platform.h"
#include "internal.h"
#include "psprecomp/hle.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>

#define W 480
#define H 272

/* PSP button bits (SceCtrlData.Buttons). */
enum {
    B_SELECT = 0x0001, B_START = 0x0008,
    B_UP = 0x0010, B_RIGHT = 0x0020, B_DOWN = 0x0040, B_LEFT = 0x0080,
    B_L = 0x0100, B_R = 0x0200,
    B_TRIANGLE = 0x1000, B_CIRCLE = 0x2000, B_CROSS = 0x4000, B_SQUARE = 0x8000
};

/* XInput's defaults, which the Win32 window used: a stick dead zone of 7849
 * out of 32767 and a trigger threshold of 30 out of 255. */
#define STICK_DEAD   7849
#define TRIGGER_DOWN (30 * 32767 / 255)

/* bpr_fit for a picture of aspect a (W / H, or wider: widescreen). */
static void fit_in(int cw, int ch, double a, int *x, int *y, int *w, int *h) {
    int fw = cw, fh = (int)((long long)cw * H / W);
    if (a > (double)W / H + 0.001) fh = (int)(cw / a + 0.5);
    if (fh > ch) { fh = ch; fw = a > (double)W / H + 0.001 ? (int)(ch * a + 0.5) : (int)((long long)ch * W / H); }
    *x = (cw - fw) / 2;
    *y = (ch - fh) / 2;
    *w = fw;
    *h = fh;
}

void bpr_fit(int cw, int ch, int *x, int *y, int *w, int *h) { fit_in(cw, ch, bpr_backend_aspect(), x, y, w, h); }

void bpr_stick(int x, int y, uint8_t *ax, uint8_t *ay) {
    *ax = *ay = 128;
    if ((long long)x * x + (long long)y * y <= (long long)STICK_DEAD * STICK_DEAD) return;
    *ax = (uint8_t)((x + 32768) >> 8);
    *ay = (uint8_t)((y + 32768) >> 8);
}

/* ---- the window ---------------------------------------------------------- */

enum { SHARP, NEAREST, LINEAR, FILTERS };   /* F2 cycles through these */
/* bpr_window_post's, from any thread: FXAA, sharpening x 1000, the look; set once a host chose. */
static SDL_AtomicInt g_fxaa, g_sharp, g_look, g_post_set, g_filter;

void bpr_window_post(int fxaa, float sharpen, int look) {
    SDL_SetAtomicInt(&g_fxaa, fxaa != 0);
    SDL_SetAtomicInt(&g_sharp, (int)(SDL_clamp(sharpen, 0.0f, 1.0f) * 1000.0f + 0.5f));
    SDL_SetAtomicInt(&g_look, look == BPR_LOOK_CRT || look == BPR_LOOK_LCD ? look : BPR_LOOK_NONE);
    SDL_SetAtomicInt(&g_post_set, 1);
}

/* BPR_POST, for a host with no setting of its own: comma-separated fxaa, sharpen[=0..1] (0.5
 * alone), crt, lcd. */
static void post_env(void) {
    const char *e = SDL_getenv("BPR_POST");
    if (!e || SDL_GetAtomicInt(&g_post_set)) return;
    int fxaa = 0, look = BPR_LOOK_NONE;
    float sharpen = 0;
    char buf[128];
    SDL_strlcpy(buf, e, sizeof buf);
    char *save = NULL;
    for (char *t = SDL_strtok_r(buf, ", ", &save); t; t = SDL_strtok_r(NULL, ", ", &save)) {
        if (!SDL_strcasecmp(t, "fxaa")) fxaa = 1;
        else if (!SDL_strcasecmp(t, "crt")) look = BPR_LOOK_CRT;
        else if (!SDL_strcasecmp(t, "lcd")) look = BPR_LOOK_LCD;
        else if (!SDL_strncasecmp(t, "sharpen", 7)) sharpen = t[7] == '=' ? (float)SDL_atof(t + 8) : 0.5f;
    }
    bpr_window_post(fxaa, sharpen, look);
}

/* The passes the window draws the picture through now, or 0 for a plain scale. */
static int post_now(bpr_post *o, int filter) {
    o->fxaa = SDL_GetAtomicInt(&g_fxaa) && bpr_backend_msaa() == 1;    /* MSAA's edges are smooth already */
    o->sharpen = (float)SDL_GetAtomicInt(&g_sharp) / 1000.0f;
    o->look = SDL_GetAtomicInt(&g_look);
    o->filter = filter;
    return o->fxaa || o->sharpen > 0 || o->look;
}

static SDL_AtomicInt g_closed;
static SDL_Window *g_win;
static SDL_GPUDevice *g_dev;
static SDL_GPUTexture *g_tex;               /* the PSP picture, 480x272 */
static SDL_GPUTexture *g_big;               /* SHARP's whole-multiple copy of it */
static int g_display_h;                     /* bpr_platform_display_height, read on the main thread */
static int display_height(void);
static int g_big_w;                         /* its width, to know when to remake it */
static SDL_GPUTransferBuffer *g_tb;

static uint32_t keyboard(void) {
    static const struct { SDL_Scancode k; uint32_t bit; } K[] = {
        { SDL_SCANCODE_UP, B_UP }, { SDL_SCANCODE_RIGHT, B_RIGHT },
        { SDL_SCANCODE_DOWN, B_DOWN }, { SDL_SCANCODE_LEFT, B_LEFT },
        { SDL_SCANCODE_Z, B_CROSS }, { SDL_SCANCODE_X, B_CIRCLE },
        { SDL_SCANCODE_A, B_SQUARE }, { SDL_SCANCODE_S, B_TRIANGLE },
        { SDL_SCANCODE_Q, B_L }, { SDL_SCANCODE_W, B_R },
        { SDL_SCANCODE_RETURN, B_START }, { SDL_SCANCODE_BACKSPACE, B_SELECT },
    };
    if (!(SDL_GetWindowFlags(g_win) & SDL_WINDOW_INPUT_FOCUS)) return 0;   /* keys only when focused */
    const bool *down = SDL_GetKeyboardState(NULL);
    uint32_t b = 0;
    for (size_t i = 0; i < sizeof K / sizeof K[0]; i++)
        if (down[K[i].k]) b |= K[i].bit;
    if (SDL_GetModState() & SDL_KMOD_ALT) b &= ~(uint32_t)B_START;     /* Alt+Enter is fullscreen */
    return b;
}

static uint32_t gamepad(SDL_Gamepad *pad, uint8_t *ax, uint8_t *ay) {
    static const struct { SDL_GamepadButton k; uint32_t bit; } P[] = {
        { SDL_GAMEPAD_BUTTON_DPAD_UP, B_UP }, { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, B_RIGHT },
        { SDL_GAMEPAD_BUTTON_DPAD_DOWN, B_DOWN }, { SDL_GAMEPAD_BUTTON_DPAD_LEFT, B_LEFT },
        { SDL_GAMEPAD_BUTTON_SOUTH, B_CROSS }, { SDL_GAMEPAD_BUTTON_EAST, B_CIRCLE },
        { SDL_GAMEPAD_BUTTON_WEST, B_SQUARE }, { SDL_GAMEPAD_BUTTON_NORTH, B_TRIANGLE },
        { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, B_L }, { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, B_R },
        { SDL_GAMEPAD_BUTTON_START, B_START }, { SDL_GAMEPAD_BUTTON_BACK, B_SELECT },
    };
    if (!pad) return 0;
    uint32_t b = 0;
    for (size_t i = 0; i < sizeof P / sizeof P[0]; i++)
        if (SDL_GetGamepadButton(pad, P[i].k)) b |= P[i].bit;
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > TRIGGER_DOWN) b |= B_L;
    if (SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > TRIGGER_DOWN) b |= B_R;
    bpr_stick(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY), ax, ay);
    return b;
}

/* Leaves fullscreen, or enters it: exclusive (the display's own mode) or
 * borderless (a window the size of the desktop). */
static void fullscreen(int exclusive) {
    if (SDL_GetWindowFlags(g_win) & SDL_WINDOW_FULLSCREEN) { SDL_SetWindowFullscreen(g_win, false); return; }
    SDL_SetWindowFullscreenMode(g_win, exclusive ? SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(g_win)) : NULL);
    SDL_SetWindowFullscreen(g_win, true);
}

static void blit(SDL_GPUCommandBuffer *cmd, SDL_GPUTexture *src, int sw, int sh,
                 SDL_GPUTexture *dst, int x, int y, int w, int h, SDL_GPUFilter filter) {
    const SDL_GPUBlitInfo b = {
        .source = { .texture = src, .w = (Uint32)sw, .h = (Uint32)sh },
        .destination = { .texture = dst, .x = (Uint32)x, .y = (Uint32)y, .w = (Uint32)w, .h = (Uint32)h },
        .load_op = SDL_GPU_LOADOP_LOAD, .filter = filter,
    };
    SDL_BlitGPUTexture(cmd, &b);
}

/* The picture src (480 x 272 times scale) into (x, y, w, h) of dst: through the post passes when
 * any is on, else a plain scale. SHARP is "sharp bilinear": a nearest-neighbour copy at the
 * largest whole multiple that fits (into *big, made or grown here), then a linear scale for the
 * rest, so pixels stay square and only their edges blend. The window and a screenshot both draw
 * through it, so they match. */
static void draw_picture(SDL_GPUCommandBuffer *cmd, SDL_GPUDevice *dev, SDL_GPUTexture *src, int scale,
                         SDL_GPUTexture *dst, SDL_GPUTextureFormat fmt, int x, int y, int w, int h, int filter,
                         SDL_GPUTexture **big, int *big_w) {
    const int pw = W * scale, ph = H * scale, k = h / ph;     /* the picture: scale x the PSP's */
    bpr_post po;
    if (post_now(&po, filter) && bpr_post_draw(cmd, dev, src, pw, ph, dst, fmt, x, y, w, h, &po) == 0) return;
    if (filter == SHARP && k > 1 && *big_w != pw * k) {
        if (*big) SDL_ReleaseGPUTexture(dev, *big);
        const SDL_GPUTextureCreateInfo ti = {
            .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
            .width = (Uint32)(pw * k), .height = (Uint32)(ph * k), .layer_count_or_depth = 1, .num_levels = 1 };
        *big = SDL_CreateGPUTexture(dev, &ti);
        *big_w = *big ? pw * k : 0;
    }
    if (filter == SHARP && k > 1 && *big) {
        blit(cmd, src, pw, ph, *big, 0, 0, pw * k, ph * k, SDL_GPU_FILTER_NEAREST);
        blit(cmd, *big, pw * k, ph * k, dst, x, y, w, h, SDL_GPU_FILTER_LINEAR);
    } else {
        blit(cmd, src, pw, ph, dst, x, y, w, h, filter == NEAREST ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR);
    }
}

/* Black, then the PSP picture scaled into the swapchain with its aspect. */
static int present(int filter) {
    static uint32_t px[W * H];
    if (SDL_GetWindowFlags(g_win) & SDL_WINDOW_MINIMIZED) return 0;   /* nothing shows: no GPU work */
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(g_dev);
    if (!cmd) return 0;
    SDL_GPUTexture *sw;
    Uint32 sw_w, sw_h;
    const int got = SDL_WaitAndAcquireGPUSwapchainTexture(cmd, g_win, &sw, &sw_w, &sw_h);
    if (!got || !sw) {
        static int told;
        if (!got && !told) { told = 1; SDL_Log("bpr: no swapchain texture: %s", SDL_GetError()); }
        SDL_SubmitGPUCommandBuffer(cmd);        /* minimised: nothing to draw into */
        return 0;
    }
    /* The GPU backend's picture when it drew the shown framebuffer (with
     * frames in between, the newest one drawn again for now), else guest
     * VRAM uploaded. */
    int scale = 1;
    float aspect = (float)W / H;
    SDL_GPUTexture *src = bpr_backend_frame(&scale, &aspect);
    const int have = src || psp_display_read(px) == 0;
    if (!src && have) {
        src = g_tex;
        uint32_t *dst = SDL_MapGPUTransferBuffer(g_dev, g_tb, true);
        if (dst) {
            for (int i = 0; i < W * H; i++) dst[i] = px[i] | 0xFF000000u;   /* alpha is the PSP's stencil */
            SDL_UnmapGPUTransferBuffer(g_dev, g_tb);
            SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
            const SDL_GPUTextureTransferInfo from = { .transfer_buffer = g_tb, .pixels_per_row = W, .rows_per_layer = H };
            const SDL_GPUTextureRegion to = { .texture = g_tex, .w = W, .h = H, .d = 1 };
            SDL_UploadToGPUTexture(copy, &from, &to, true);
            SDL_EndGPUCopyPass(copy);
        }
    }
    const SDL_GPUColorTargetInfo clear = { .texture = sw, .load_op = SDL_GPU_LOADOP_CLEAR,
                                           .store_op = SDL_GPU_STOREOP_STORE, .clear_color = { 0, 0, 0, 1 } };
    SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &clear, 1, NULL));
    bpr_backend_window_aspect((float)sw_w / (float)sw_h);
    if (have) {
        int x, y, w, h;
        fit_in((int)sw_w, (int)sw_h, src == g_tex ? (double)W / H : aspect, &x, &y, &w, &h);
        draw_picture(cmd, g_dev, src, src == g_tex ? 1 : scale, sw, SDL_GetGPUSwapchainTextureFormat(g_dev, g_win),
                     x, y, w, h, filter, &g_big, &g_big_w);
    }
    SDL_SubmitGPUCommandBuffer(cmd);
    return 1;
}

SDL_GPUDevice *bpr_gpu_device_create(void) {
    const SDL_PropertiesID pr = SDL_CreateProperties();
    SDL_SetBooleanProperty(pr, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_DXIL_BOOLEAN, true);
    SDL_SetBooleanProperty(pr, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_SPIRV_BOOLEAN, true);
    SDL_SetBooleanProperty(pr, SDL_PROP_GPU_DEVICE_CREATE_SHADERS_MSL_BOOLEAN, true);
    SDL_SetBooleanProperty(pr, SDL_PROP_GPU_DEVICE_CREATE_PREFERLOWPOWER_BOOLEAN,
                           SDL_getenv("BPR_LOW_POWER") && SDL_getenv("BPR_LOW_POWER")[0] == '1');
    SDL_SetBooleanProperty(pr, SDL_PROP_GPU_DEVICE_CREATE_DEBUGMODE_BOOLEAN,
                           SDL_getenv("BPR_GPU_DEBUG") && SDL_getenv("BPR_GPU_DEBUG")[0] == '1');
    SDL_GPUDevice *dev = SDL_CreateGPUDeviceWithProperties(pr);
    if (!dev && !SDL_getenv("SDL_GPU_DRIVER")) {
        SDL_Log("bpr: %s; trying Vulkan", SDL_GetError());
        SDL_SetStringProperty(pr, SDL_PROP_GPU_DEVICE_CREATE_NAME_STRING, "vulkan");
        dev = SDL_CreateGPUDeviceWithProperties(pr);
    }
    SDL_DestroyProperties(pr);
    return dev;
}

int bpr_window_open(const char *title, int scale) {
    if (bpr_backend_device()) {     /* the backend made its own device; the window could not show its textures */
        SDL_Log("bpr: open the window before bpr_backend.init");
        return -1;
    }
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   /* the pad works unfocused, as with XInput */
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        SDL_Log("bpr: SDL_Init: %s", SDL_GetError());
        return -1;
    }
    g_display_h = display_height();     /* here: display queries belong on the main thread */
    if (scale <= 0) {       /* the largest whole multiple within 70% of the screen's height */
        SDL_Rect r;
        scale = SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &r) ? r.h * 7 / 10 / H : 2;
        if (scale < 1) scale = 1;
    }
    g_win = SDL_CreateWindow(title ? title : "psprecomp", W * scale, H * scale,
                             SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    g_dev = g_win ? bpr_gpu_device_create() : NULL;
    if (g_dev && SDL_ClaimWindowForGPUDevice(g_dev, g_win)) {
        SDL_SetGPUSwapchainParameters(g_dev, g_win, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, SDL_GPU_PRESENTMODE_VSYNC);
        const SDL_GPUTextureCreateInfo ti = { .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                              .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER, .width = W, .height = H,
                                              .layer_count_or_depth = 1, .num_levels = 1 };
        const SDL_GPUTransferBufferCreateInfo bi = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = W * H * 4 };
        g_tex = SDL_CreateGPUTexture(g_dev, &ti);
        g_tb = SDL_CreateGPUTransferBuffer(g_dev, &bi);
    }
    post_env();
    int ww = 0, wh = 0;     /* widescreen's first frames draw at the window's aspect, not the widest */
    if (g_win && SDL_GetWindowSizeInPixels(g_win, &ww, &wh) && ww > 0 && wh > 0)
        bpr_backend_window_aspect((float)ww / (float)wh);
    if (g_tex && g_tb) {
        /* BPR_FULLSCREEN=1: start in borderless fullscreen (exclusive with 2), as F11 (Alt+Enter) would. */
        const char *fs = SDL_getenv("BPR_FULLSCREEN");
        if (fs && (fs[0] == '1' || fs[0] == '2')) fullscreen(fs[0] == '2');
        return 0;
    }
    SDL_Log("bpr: no window: %s", SDL_GetError());
    /* Undo it all, so a host can fall back to another window. */
    if (g_dev) {
        if (g_tex) SDL_ReleaseGPUTexture(g_dev, g_tex);
        if (g_tb) SDL_ReleaseGPUTransferBuffer(g_dev, g_tb);
        SDL_DestroyGPUDevice(g_dev);           /* also releases the window it claimed */
    }
    if (g_win) SDL_DestroyWindow(g_win);
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);     /* not audio a host started */
    g_win = NULL; g_dev = NULL; g_tex = NULL; g_tb = NULL;
    return -1;
}

/* BPR_PACING=1: when the window closes, the times between presents (in ms, a
 * count for each) and the vblanks that passed with no picture of their own. */
static unsigned g_pace[41], g_paced, g_unshown;
static Uint64 g_pace_last;

static void pace(void) {
    const Uint64 now = SDL_GetTicksNS();
    if (g_pace_last) {
        const unsigned ms = (unsigned)((now - g_pace_last + 500000) / 1000000);
        g_pace[ms < 40 ? ms : 40]++;
        g_paced++;
    }
    g_pace_last = now;
}

static void pace_report(void) {
    static int done;
    if (done) return;
    done = 1;
    const SDL_DisplayMode *m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(g_win));
    fprintf(stderr, "bpr pacing: %u presents, display %.0f Hz, %u vblanks without a picture; ms:", g_paced,
            m ? (double)m->refresh_rate : 0.0, g_unshown);
    for (int i = 0; i <= 40; i++)
        if (g_pace[i]) fprintf(stderr, " %s%d:%u", i == 40 ? ">=" : "", i, g_pace[i]);
    fprintf(stderr, "\n");
}

void bpr_window_run(int (*quit)(void)) {
    const char *pacing_env = SDL_getenv("BPR_PACING");
    const int pacing = pacing_env && pacing_env[0] == '1';
    SDL_Gamepad *pad = NULL;
    int filter = SHARP;
    uint64_t shown = ~0ull;                     /* the vblank whose picture is on screen */
    Uint64 shown_at = 0;
    while (!SDL_GetAtomicInt(&g_closed) && !(quit && quit())) {
        int redraw = 0;
        SDL_Event e;
        /* Events are taken without waiting: SDL_WaitEventTimeout with a 1 ms timeout
         * came back at once on Windows, spinning ~300,000 times a second. The loop
         * sleeps below instead. */
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                if (pacing) pace_report();      /* first: once closed, a host may end the process */
                SDL_SetAtomicInt(&g_closed, 1);
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                if (!pad) pad = SDL_OpenGamepad(e.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                if (pad && SDL_GetGamepadID(pad) == e.gdevice.which) {
                    SDL_CloseGamepad(pad);
                    pad = NULL;
                    int n = 0;          /* another one still plugged in takes over */
                    SDL_JoystickID *ids = SDL_GetGamepads(&n);
                    for (int i = 0; ids && i < n && !pad; i++) pad = SDL_OpenGamepad(ids[i]);
                    SDL_free(ids);
                }
                break;
            case SDL_EVENT_KEY_DOWN:
                if (e.key.repeat) break;
                if (e.key.key == SDLK_F11) fullscreen(0);
                else if (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)) fullscreen(1);
                else if (e.key.key == SDLK_F2) {
                    filter = (filter + 1) % FILTERS;
                    SDL_SetAtomicInt(&g_filter, filter);
                    redraw = 1;
                } else if (e.key.key == SDLK_F3) {      /* the look: none, CRT, LCD */
                    int l = SDL_GetAtomicInt(&g_look);  /* a host's bpr_window_post meanwhile is kept, then stepped */
                    while (!SDL_CompareAndSwapAtomicInt(&g_look, l, (l + 1) % 3)) l = SDL_GetAtomicInt(&g_look);
                    redraw = 1;
                }
                break;
            default:
                if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST) redraw = 1;
                break;
            }
        }
        uint8_t ax = 128, ay = 128;
        const uint32_t b = gamepad(pad, &ax, &ay) | keyboard();
        psp_ctrl_set(b, ax, ay);
        /* A picture is presented when the game has shown a new one (a vblank
         * has passed), not at every display refresh, so a variable-refresh
         * display runs at the game's rate. Window changes and a slow game
         * (every 100 ms) still redraw. With frames in between, every refresh
         * gets one (vsync paces the loop). */
        const uint64_t v = psp_display_vblanks();
        if (bpr_backend_smoothing() || v != shown || redraw || SDL_GetTicks() - shown_at >= 100) {
            if (pacing && shown != ~0ull && v > shown + 1) g_unshown += (unsigned)(v - shown - 1);
            shown = v;
            shown_at = SDL_GetTicks();
            if (!present(filter)) SDL_Delay(10);   /* minimised: no vsync to wait on */
            else if (pacing) pace();
        } else {
            SDL_Delay(1);       /* nothing new to show: about a millisecond, so input and frames stay prompt */
        }
    }
    if (pacing) pace_report();
    SDL_SetAtomicInt(&g_closed, 1);
}

SDL_GPUDevice *bpr_platform_device(void) { return g_dev; }

uint32_t *bpr_window_screenshot(int w, int h) {
    post_env();
    SDL_GPUDevice *dev = bpr_backend_device();
    int scale = 1;
    float aspect = (float)W / H;
    SDL_GPUTexture *src = dev && w > 0 && h > 0 && w <= 16384 && h <= 16384 ? bpr_backend_picture(&scale, &aspect) : NULL;
    if (!src) return NULL;
    const SDL_GPUTextureCreateInfo ti = {
        .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
        .usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET, .width = (Uint32)w, .height = (Uint32)h,
        .layer_count_or_depth = 1, .num_levels = 1 };
    const SDL_GPUTransferBufferCreateInfo bi = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, .size = (Uint32)w * (Uint32)h * 4 };
    SDL_GPUTexture *dst = SDL_CreateGPUTexture(dev, &ti);
    SDL_GPUTransferBuffer *tb = dst ? SDL_CreateGPUTransferBuffer(dev, &bi) : NULL;
    SDL_GPUCommandBuffer *cmd = tb ? SDL_AcquireGPUCommandBuffer(dev) : NULL;
    uint32_t *px = NULL;
    SDL_GPUTexture *big = NULL;         /* its own: the window's thread may be drawing with g_big */
    int big_w = 0;
    if (cmd) {
        const SDL_GPUColorTargetInfo clear = { .texture = dst, .load_op = SDL_GPU_LOADOP_CLEAR,
                                               .store_op = SDL_GPU_STOREOP_STORE, .clear_color = { 0, 0, 0, 1 } };
        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &clear, 1, NULL));
        int x, y, fw, fh;
        fit_in(w, h, aspect, &x, &y, &fw, &fh);
        draw_picture(cmd, dev, src, scale, dst, ti.format, x, y, fw, fh, SDL_GetAtomicInt(&g_filter), &big, &big_w);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        const SDL_GPUTextureRegion from = { .texture = dst, .w = (Uint32)w, .h = (Uint32)h, .d = 1 };
        const SDL_GPUTextureTransferInfo to = { .transfer_buffer = tb, .pixels_per_row = (Uint32)w, .rows_per_layer = (Uint32)h };
        SDL_DownloadFromGPUTexture(copy, &from, &to);
        SDL_EndGPUCopyPass(copy);
        SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
        if (fence) {
            SDL_WaitForGPUFences(dev, true, &fence, 1);
            SDL_ReleaseGPUFence(dev, fence);
            const uint32_t *m = SDL_MapGPUTransferBuffer(dev, tb, false);
            px = m ? malloc((size_t)w * h * 4) : NULL;
            if (px) for (size_t i = 0; i < (size_t)w * h; i++) px[i] = m[i] | 0xFF000000u;
            if (m) SDL_UnmapGPUTransferBuffer(dev, tb);
        }
    }
    if (big) SDL_ReleaseGPUTexture(dev, big);
    if (tb) SDL_ReleaseGPUTransferBuffer(dev, tb);
    if (dst) SDL_ReleaseGPUTexture(dev, dst);
    return px;
}

/* The primary display's height in pixels, or 272 if unknown. */
static int display_height(void) {
    const SDL_DisplayID id = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode *m = id ? SDL_GetDesktopDisplayMode(id) : NULL;
    return m ? (int)((float)m->h * (m->pixel_density > 0.0f ? m->pixel_density : 1.0f)) : H;
}

int bpr_platform_display_height(void) { return g_display_h ? g_display_h : display_height(); }

int bpr_window_closed(void) { return SDL_GetAtomicInt(&g_closed) != 0; }

/* ---- audio --------------------------------------------------------------- */

static void (*g_fill)(int16_t *, int);
static int g_block;
static int16_t *g_pcm;
static SDL_AudioStream *g_stream;

static void SDLCALL audio_more(void *unused, SDL_AudioStream *s, int need, int total) {
    (void)unused; (void)total;
    for (; need > 0; need -= g_block * 4) {
        g_fill(g_pcm, g_block);
        SDL_PutAudioStreamData(s, g_pcm, g_block * 4);
    }
}

int bpr_audio_start(int rate, int block, void (*fill)(int16_t *stereo, int frames)) {
    if (rate <= 0 || block <= 0 || !fill || g_stream) return -1;   /* block 0 would loop forever */
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return -1;
    g_fill = fill;
    g_block = block;
    g_pcm = SDL_malloc((size_t)block * 4);
    if (!g_pcm) { SDL_QuitSubSystem(SDL_INIT_AUDIO); return -1; }
    char frames[16];
    SDL_snprintf(frames, sizeof frames, "%d", block);
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames);   /* the device asks a block at a time */
    const SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, rate };
    SDL_AudioStream *s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_more, NULL);
    if (!s) {
        SDL_Log("bpr: no audio device: %s", SDL_GetError());
        SDL_free(g_pcm);
        g_pcm = NULL;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }
    g_stream = s;
    SDL_ResumeAudioStreamDevice(s);
    return 0;
}

void bpr_audio_stop(void) {
    if (!g_stream) return;
    SDL_DestroyAudioStream(g_stream);   /* the device thread is done with fill once it returns */
    g_stream = NULL;
    SDL_free(g_pcm);
    g_pcm = NULL;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}
