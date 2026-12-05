/* The SDL3 platform layer. See include/bpr/platform.h. */

#include "bpr/platform.h"
#include "psprecomp/hle.h"

#include <SDL3/SDL.h>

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

void bpr_fit(int cw, int ch, int *x, int *y, int *w, int *h) {
    int fw = cw, fh = (int)((long long)cw * H / W);
    if (fh > ch) { fh = ch; fw = (int)((long long)ch * W / H); }
    *x = (cw - fw) / 2;
    *y = (ch - fh) / 2;
    *w = fw;
    *h = fh;
}

void bpr_stick(int x, int y, uint8_t *ax, uint8_t *ay) {
    *ax = *ay = 128;
    if ((long long)x * x + (long long)y * y <= (long long)STICK_DEAD * STICK_DEAD) return;
    *ax = (uint8_t)((x + 32768) >> 8);
    *ay = (uint8_t)((y + 32768) >> 8);
}

/* ---- the window ---------------------------------------------------------- */

static SDL_AtomicInt g_closed;
static const char *g_title = "psprecomp";
static int g_scale;
static SDL_Semaphore *g_ready;
static int g_ok;

static uint32_t keyboard(SDL_Window *win) {
    static const struct { SDL_Scancode k; uint32_t bit; } K[] = {
        { SDL_SCANCODE_UP, B_UP }, { SDL_SCANCODE_RIGHT, B_RIGHT },
        { SDL_SCANCODE_DOWN, B_DOWN }, { SDL_SCANCODE_LEFT, B_LEFT },
        { SDL_SCANCODE_Z, B_CROSS }, { SDL_SCANCODE_X, B_CIRCLE },
        { SDL_SCANCODE_A, B_SQUARE }, { SDL_SCANCODE_S, B_TRIANGLE },
        { SDL_SCANCODE_Q, B_L }, { SDL_SCANCODE_W, B_R },
        { SDL_SCANCODE_RETURN, B_START }, { SDL_SCANCODE_BACKSPACE, B_SELECT },
    };
    if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS)) return 0;   /* keys only when focused */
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

/* Black, then the PSP picture scaled into the swapchain with its aspect. */
static void present(SDL_GPUDevice *dev, SDL_Window *win, SDL_GPUTexture *tex, SDL_GPUTransferBuffer *tb,
                    int smooth) {
    static uint32_t px[W * H];
    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) return;
    SDL_GPUTexture *sw;
    Uint32 sw_w, sw_h;
    /* Waits for the display's next refresh: this is what paces the window. */
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(cmd, win, &sw, &sw_w, &sw_h) || !sw) {
        SDL_SubmitGPUCommandBuffer(cmd);        /* minimised: nothing to draw into */
        SDL_Delay(16);                          /* no vsync wait then: don't spin */
        return;
    }
    const int have = psp_display_read(px) == 0;
    if (have) {
        uint32_t *dst = SDL_MapGPUTransferBuffer(dev, tb, true);
        if (dst) {
            for (int i = 0; i < W * H; i++) dst[i] = px[i] | 0xFF000000u;   /* alpha is the PSP's stencil */
            SDL_UnmapGPUTransferBuffer(dev, tb);
            SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
            const SDL_GPUTextureTransferInfo from = { .transfer_buffer = tb, .pixels_per_row = W, .rows_per_layer = H };
            const SDL_GPUTextureRegion to = { .texture = tex, .w = W, .h = H, .d = 1 };
            SDL_UploadToGPUTexture(copy, &from, &to, true);
            SDL_EndGPUCopyPass(copy);
        }
    }
    const SDL_GPUColorTargetInfo clear = { .texture = sw, .load_op = SDL_GPU_LOADOP_CLEAR,
                                           .store_op = SDL_GPU_STOREOP_STORE, .clear_color = { 0, 0, 0, 1 } };
    SDL_EndGPURenderPass(SDL_BeginGPURenderPass(cmd, &clear, 1, NULL));
    if (have) {
        int x, y, w, h;
        bpr_fit((int)sw_w, (int)sw_h, &x, &y, &w, &h);
        const SDL_GPUBlitInfo blit = {
            .source = { .texture = tex, .w = W, .h = H },
            .destination = { .texture = sw, .x = (Uint32)x, .y = (Uint32)y, .w = (Uint32)w, .h = (Uint32)h },
            .load_op = SDL_GPU_LOADOP_LOAD,
            .filter = smooth ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST,
        };
        SDL_BlitGPUTexture(cmd, &blit);
    }
    SDL_SubmitGPUCommandBuffer(cmd);
}

static int SDLCALL window_main(void *unused) {
    (void)unused;
    SDL_Window *win = NULL;
    SDL_GPUDevice *dev = NULL;
    SDL_GPUTexture *tex = NULL;
    SDL_GPUTransferBuffer *tb = NULL;

    /* Video is initialised here, not on the caller (a guest thread): SDL's video
     * thread is the one that called SDL_Init and must be the one pumping events. */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   /* the pad works unfocused, as with XInput */
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        SDL_Log("bpr: SDL_Init: %s", SDL_GetError());
        SDL_SetAtomicInt(&g_closed, 1);
        SDL_SignalSemaphore(g_ready);
        return 1;
    }
    if (g_scale <= 0) {     /* the largest whole multiple within 70% of the screen's height */
        SDL_Rect r;
        g_scale = SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &r) ? r.h * 7 / 10 / H : 2;
        if (g_scale < 1) g_scale = 1;
    }
    win = SDL_CreateWindow(g_title, W * g_scale, H * g_scale, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    dev = win ? SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL | SDL_GPU_SHADERFORMAT_MSL,
                                    false, NULL) : NULL;
    if (dev && SDL_ClaimWindowForGPUDevice(dev, win)) {
        SDL_SetGPUSwapchainParameters(dev, win, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, SDL_GPU_PRESENTMODE_VSYNC);
        const SDL_GPUTextureCreateInfo ti = { .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                              .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER, .width = W, .height = H,
                                              .layer_count_or_depth = 1, .num_levels = 1 };
        const SDL_GPUTransferBufferCreateInfo bi = { .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, .size = W * H * 4 };
        tex = SDL_CreateGPUTexture(dev, &ti);
        tb = SDL_CreateGPUTransferBuffer(dev, &bi);
    }
    g_ok = tex && tb;
    if (!g_ok) SDL_Log("bpr: no window: %s", SDL_GetError());
    SDL_SignalSemaphore(g_ready);
    if (!g_ok) { SDL_SetAtomicInt(&g_closed, 1); return 1; }

    SDL_Gamepad *pad = NULL;
    int smooth = 0;
    while (!SDL_GetAtomicInt(&g_closed)) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                SDL_SetAtomicInt(&g_closed, 1);
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
                if (!pad) pad = SDL_OpenGamepad(e.gdevice.which);
                break;
            case SDL_EVENT_GAMEPAD_REMOVED:
                if (pad && SDL_GetGamepadID(pad) == e.gdevice.which) { SDL_CloseGamepad(pad); pad = NULL; }
                break;
            case SDL_EVENT_KEY_DOWN:
                if (e.key.repeat) break;
                if (e.key.key == SDLK_F11 || (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT)))
                    SDL_SetWindowFullscreen(win, !(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN));
                else if (e.key.key == SDLK_F2)
                    smooth = !smooth;
                break;
            default:
                break;
            }
        }
        uint8_t ax = 128, ay = 128;
        const uint32_t b = gamepad(pad, &ax, &ay) | keyboard(win);
        psp_ctrl_set(b, ax, ay);
        present(dev, win, tex, tb, smooth);
    }
    return 0;
}

int bpr_window_start(const char *title, int scale) {
    if (title) g_title = title;
    g_scale = scale;
    g_ready = SDL_CreateSemaphore(0);
    SDL_Thread *t = g_ready ? SDL_CreateThread(window_main, "bpr window", NULL) : NULL;
    if (!t) return -1;
    SDL_WaitSemaphore(g_ready);                 /* the window exists, or failed */
    SDL_DetachThread(t);
    return g_ok ? 0 : -1;
}

int bpr_window_closed(void) { return SDL_GetAtomicInt(&g_closed) != 0; }

/* ---- audio --------------------------------------------------------------- */

static void (*g_fill)(int16_t *, int);
static int g_block;
static int16_t *g_pcm;

static void SDLCALL audio_more(void *unused, SDL_AudioStream *s, int need, int total) {
    (void)unused; (void)total;
    for (; need > 0; need -= g_block * 4) {
        g_fill(g_pcm, g_block);
        SDL_PutAudioStreamData(s, g_pcm, g_block * 4);
    }
}

int bpr_audio_start(int rate, int block, void (*fill)(int16_t *stereo, int frames)) {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return -1;
    g_fill = fill;
    g_block = block;
    g_pcm = SDL_malloc((size_t)block * 4);
    if (!g_pcm) return -1;
    char frames[16];
    SDL_snprintf(frames, sizeof frames, "%d", block);
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames);   /* the device asks a block at a time */
    const SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, rate };
    SDL_AudioStream *s = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_more, NULL);
    if (!s) { SDL_Log("bpr: no audio device: %s", SDL_GetError()); return -1; }
    SDL_ResumeAudioStreamDevice(s);
    return 0;
}
