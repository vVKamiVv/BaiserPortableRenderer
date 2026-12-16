/* SPDX-License-Identifier: MPL-2.0 */
/* The platform layer's arithmetic: where the picture goes in a window, and a
 * stick to the PSP's axes. No window is opened, so this runs anywhere. */

#include "bpr/platform.h"

#include <stdio.h>

/* psprecomp's, which a host links; unused here. */
int psp_display_read(uint32_t *out) { (void)out; return -1; }
uint64_t psp_display_vblanks(void) { return 0; }
/* The backend's, in the same library. */
#include "internal.h"
SDL_GPUTexture *bpr_backend_picture(int *scale, float *aspect) { (void)scale; (void)aspect; return NULL; }
SDL_GPUTexture *bpr_backend_frame(int *scale, float *aspect) { (void)scale; (void)aspect; return NULL; }
int bpr_backend_smoothing(void) { return 0; }
static float g_aspect = 480.0f / 272.0f;
float bpr_backend_aspect(void) { return g_aspect; }
void bpr_backend_window_aspect(float aspect) { (void)aspect; }
SDL_GPUDevice *bpr_backend_device(void) { return NULL; }
int bpr_backend_msaa(void) { return 1; }
int bpr_post_draw(SDL_GPUCommandBuffer *cmd, SDL_GPUDevice *dev, SDL_GPUTexture *src, int pw, int ph,
                  SDL_GPUTexture *dst, SDL_GPUTextureFormat fmt, int x, int y, int w, int h, const bpr_post *o) {
    (void)cmd; (void)dev; (void)src; (void)pw; (void)ph; (void)dst; (void)fmt; (void)x; (void)y; (void)w; (void)h; (void)o;
    return -1;
}
void psp_ctrl_set(uint32_t buttons, uint8_t ax, uint8_t ay) { (void)buttons; (void)ax; (void)ay; }

static void silence(int16_t *stereo, int frames) { for (int i = 0; i < frames * 2; i++) stereo[i] = 0; }

static int failures;

#define CHECK(cond, ...) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); \
                        fputc('\n', stderr); failures++; } } while (0)

int main(void) {
    int x, y, w, h;
    bpr_fit(480, 272, &x, &y, &w, &h);
    CHECK(x == 0 && y == 0 && w == 480 && h == 272, "1x fills: %d,%d %dx%d", x, y, w, h);
    bpr_fit(1920, 1080, &x, &y, &w, &h);
    CHECK(x == 7 && y == 0 && w == 1905 && h == 1080, "16:9 gets side bars: %d,%d %dx%d", x, y, w, h);
    bpr_fit(1000, 1000, &x, &y, &w, &h);
    CHECK(x == 0 && y == 217 && w == 1000 && h == 566, "square gets top and bottom bars: %d,%d %dx%d", x, y, w, h);
    g_aspect = 2560.0f / 1080.0f;       /* widescreen drew a 21:9 picture */
    bpr_fit(2560, 1080, &x, &y, &w, &h);
    CHECK(x == 0 && y == 0 && w == 2560 && h == 1080, "21:9 fills 21:9: %d,%d %dx%d", x, y, w, h);
    bpr_fit(1920, 1080, &x, &y, &w, &h);
    CHECK(x == 0 && y == 135 && w == 1920 && h == 810, "21:9 in 16:9 gets top and bottom bars: %d,%d %dx%d", x, y, w, h);
    g_aspect = 480.0f / 272.0f;

    uint8_t ax, ay;
    bpr_stick(7000, -3000, &ax, &ay);
    CHECK(ax == 128 && ay == 128, "inside the dead zone is rest: %d %d", ax, ay);
    bpr_stick(32767, 0, &ax, &ay);
    CHECK(ax == 255 && ay == 128, "full right: %d %d", ax, ay);
    bpr_stick(0, -32768, &ax, &ay);
    CHECK(ax == 128 && ay == 0, "full up is 0 (PSP y grows downwards): %d %d", ax, ay);

    /* Sound: what can't play is refused before any device opens (a block of 0 hung the audio
     * thread); stopping with nothing playing does nothing. */
    CHECK(bpr_audio_start(0, 512, silence) == -1, "rate 0 refused");
    CHECK(bpr_audio_start(48000, 0, silence) == -1, "block 0 refused");
    CHECK(bpr_audio_start(48000, -512, silence) == -1, "a negative block refused");
    CHECK(bpr_audio_start(48000, 512, NULL) == -1, "no fill refused");
    bpr_audio_stop();

    if (failures) { fprintf(stderr, "platform: %d failure(s)\n", failures); return 1; }
    puts("platform: all tests passed");
    return 0;
}
