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
 * GPU did not draw it (the window then shows guest VRAM). Any thread may ask. */
SDL_GPUTexture *bpr_backend_picture(int *scale);

/* With bpr_backend_smooth, the picture for now: the newest frame drawn again
 * for the time since the game showed it. Otherwise bpr_backend_picture. */
SDL_GPUTexture *bpr_backend_frame(int *scale);

/* Whether bpr_backend_smooth is on: the window then presents every refresh. */
int bpr_backend_smoothing(void);

/* The window's aspect (width / height), each present: widescreen draws at it. */
void bpr_backend_window_aspect(float aspect);

/* The shown picture's aspect as the window shows it: the PSP's, or wider
 * when widescreen drew it squeezed. */
float bpr_backend_aspect(void);

#endif
