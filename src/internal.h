/* SPDX-License-Identifier: MPL-2.0 */
/* What the platform layer and the backend share inside the library. */
#ifndef BPR_INTERNAL_H
#define BPR_INTERNAL_H

#include <SDL3/SDL.h>

/* The window's GPU device, or NULL when no window is open (headless): the
 * backend then makes its own. */
SDL_GPUDevice *bpr_platform_device(void);

/* The primary display's height in pixels: read when the window opened (on the
 * main thread), else now, on the caller's thread (headless). */
int bpr_platform_display_height(void);

/* The backend's picture of the framebuffer the game shows, an R8G8B8A8
 * texture of 512 x 272 times *scale (set only with a picture), or NULL when the
 * GPU did not draw it (the window then shows guest VRAM). *aspect (either may
 * be NULL): the aspect that picture is shown at, read with it. Any thread may ask. */
SDL_GPUTexture *bpr_backend_picture(int *scale, float *aspect);

/* With bpr_backend_smooth, the picture for now: the newest frame drawn again
 * for the time since the game showed it. Otherwise bpr_backend_picture. */
SDL_GPUTexture *bpr_backend_frame(int *scale, float *aspect);

/* Whether bpr_backend_smooth is on: the window then presents every refresh. */
int bpr_backend_smoothing(void);

/* The window's aspect (width / height), each present: widescreen draws at it. */
void bpr_backend_window_aspect(float aspect);

/* The shown picture's aspect as the window shows it: the PSP's, or wider
 * when widescreen drew it squeezed. */
float bpr_backend_aspect(void);

/* A new GPU device taking any of DXIL, SPIR-V and MSL, or NULL (SDL_GetError says why), for
 * the window and for the backend headless. BPR_LOW_POWER=1: the low-power GPU where there are
 * two; BPR_GPU_DEBUG=1: SDL's validation (on macOS Apple's Metal layer). A Direct3D 12 device
 * that fails (beside a Vulkan one the host made on the same GPU) is followed by Vulkan. */
SDL_GPUDevice *bpr_gpu_device_create(void);

/* The backend's GPU device (the window's, or its own headless), NULL before init. */
SDL_GPUDevice *bpr_backend_device(void);

/* The backend's MSAA samples (1: none). */
int bpr_backend_msaa(void);

/* The window's last passes (src/post.c, bpr_window_post): FXAA (0/1), sharpening 0..1, the look
 * (BPR_LOOK_*), the scaling filter (0 sharp bilinear, 1 nearest, 2 linear). */
typedef struct { int fxaa; float sharpen; int look; int filter; } bpr_post;

/* The top-left pw x ph of src through the passes into (x, y, w, h) of dst (format fmt), in
 * cmd. -1 if the passes could not be made: draw the picture another way. Any thread. */
int bpr_post_draw(SDL_GPUCommandBuffer *cmd, SDL_GPUDevice *dev, SDL_GPUTexture *src, int pw, int ph,
                  SDL_GPUTexture *dst, SDL_GPUTextureFormat fmt, int x, int y, int w, int h, const bpr_post *o);

#endif
