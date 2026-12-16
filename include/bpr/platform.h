/* SPDX-License-Identifier: MPL-2.0 */
/* BaiserPortableRenderer -- the SDL3 platform layer.
 *
 * A window that shows the PSP display, turns the keyboard and a gamepad into
 * sceCtrl input, and an audio output. It replaces psprecomp's Win32 window
 * (psprecomp/window.h). The window lives on the process's main thread, as
 * macOS requires, so the host runs the game on a thread of its own: open the
 * window on the main thread, start the game's thread, then run the window's
 * loop on the main thread. The window reads the game's front buffer, so it
 * never waits on the game and the game never waits on it.
 *
 *   Keyboard            Gamepad (by position)   PSP
 *   arrows              d-pad                   d-pad
 *   (none)              left stick              analog stick
 *   Z                   south (A / Cross)       Cross
 *   X                   east  (B / Circle)      Circle
 *   A                   west  (X / Square)      Square
 *   S                   north (Y / Triangle)    Triangle
 *   Q / W               L1, L2 / R1, R2         L / R
 *   Enter               Start                   Start
 *   Backspace           Back / Select           Select
 *
 *   F11                 borderless fullscreen on and off
 *   Alt+Enter           exclusive fullscreen on and off
 *   F2                  scaling: sharp bilinear (the default), nearest, linear
 *   F3                  the look: none (the default), CRT, LCD (bpr_window_post)
 *
 * BPR_FULLSCREEN=1 opens the window in borderless fullscreen, =2 in exclusive.
 * BPR_POST sets bpr_window_post for a host that doesn't: comma-separated
 * fxaa, sharpen (or sharpen=0..1), crt, lcd.
 *
 * The picture is drawn through SDL's GPU API (Direct3D 12, Vulkan or Metal),
 * scaled to the window with the PSP's aspect. It is presented when the game
 * shows a new picture, with vsync, so a variable-refresh display follows the
 * game's frame rate.
 */
#ifndef BPR_PLATFORM_H
#define BPR_PLATFORM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Open the window, `scale` times the PSP's 480x272, or with `scale` 0 as
 * large a whole multiple as fits most of the screen. Call on the main thread,
 * before bpr_backend.init: once init has made its device, this returns -1.
 * Returns 0 once the window is open, -1 if it could not be. */
int bpr_window_open(const char *title, int scale);

/* Run the window on the main thread: input, presenting, until the user closes
 * it or `quit` (if not NULL) returns nonzero. */
void bpr_window_run(int (*quit)(void));

/* Nonzero once the window has closed. Any thread may ask. */
int bpr_window_closed(void);

/* Play 16-bit stereo at `rate` Hz on the default device. The device thread
 * calls `fill` for `block` frames at a time whenever it needs more. Returns 0
 * if the device opened. Returns -1 if it did not, if rate or block is 0 or
 * less, if fill is NULL, or if sound is already playing (call bpr_audio_stop
 * first). */
int bpr_audio_start(int rate, int block, void (*fill)(int16_t *stereo, int frames));

/* Stops the sound bpr_audio_start started and closes the device. Once it
 * returns, `fill` is not called again. With nothing playing, it does nothing.
 * Never call start and stop at the same time from different threads, and never
 * call either from inside `fill`. */
void bpr_audio_stop(void);

/* The largest rectangle of the PSP's aspect inside a cw x ch area, centred:
 * where the picture goes, black bars around it. */
void bpr_fit(int cw, int ch, int *x, int *y, int *w, int *h);

/* The window's last passes over the picture, opt-in, from any thread at any
 * time: FXAA (nonzero; only while the backend draws without MSAA), sharpening
 * (0 off .. 1 strongest, contrast-adaptive), and a look: a CRT's scanlines and
 * aperture grille, or an LCD's pixel grid. A look takes one colour per PSP line
 * (CRT) or PSP pixel (LCD), so with an upscaled backend it gives up that detail,
 * and it fades in from 2 window pixels per PSP pixel (none) to 4 (full). They
 * draw only what the window shows: VRAM, the backend's picture and
 * bpr_backend_screenshot stay as drawn. All off by default. */
enum { BPR_LOOK_NONE, BPR_LOOK_CRT, BPR_LOOK_LCD };
void bpr_window_post(int fxaa, float sharpen, int look);

/* The picture as the window would show it in a w x h window (bars, scaling
 * filter, bpr_window_post's passes): w x h RGBA8 pixels, alpha opaque; free()
 * it. NULL when the GPU did not draw the buffer shown. Works without a window
 * too. On the game's thread, after a present: it waits for the GPU. Drawn the
 * way the window draws it, but into RGBA8 rather than the window's swapchain
 * format, and without frames in between (bpr_backend_smooth). */
uint32_t *bpr_window_screenshot(int w, int h);

/* A stick at x, y (-32768..32767, y down) to the PSP's 0..255 axes, 128 at
 * rest, with a round dead zone. */
void bpr_stick(int x, int y, uint8_t *ax, uint8_t *ay);

#ifdef __cplusplus
}
#endif

#endif
