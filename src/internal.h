/* What the platform layer and the backend share inside the library. */
#ifndef BPR_INTERNAL_H
#define BPR_INTERNAL_H

#include <SDL3/SDL.h>

/* The window's GPU device, or NULL when no window is open (headless): the
 * backend then makes its own. */
SDL_GPUDevice *bpr_platform_device(void);

/* The backend's picture of the framebuffer the game shows, a 512 x 272
 * R8G8B8A8 texture, or NULL when the GPU did not draw it (the window then
 * shows guest VRAM). Any thread may ask. */
SDL_GPUTexture *bpr_backend_picture(void);

#endif
