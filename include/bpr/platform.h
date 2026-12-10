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
 *
 * BPR_FULLSCREEN=1 opens the window in borderless fullscreen, =2 in exclusive.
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
 * large a whole multiple as fits most of the screen. Call on the main thread.
 * Returns 0 once the window is open, -1 if it could not be. */
int bpr_window_open(const char *title, int scale);

/* Run the window on the main thread: input, presenting, until the user closes
 * it or `quit` (if not NULL) returns nonzero. */
void bpr_window_run(int (*quit)(void));

/* Nonzero once the window has closed. Any thread may ask. */
int bpr_window_closed(void);

/* Play 16-bit stereo at `rate` Hz on the default device. The device thread
 * calls `fill` for `block` frames at a time whenever it needs more. Returns 0
 * if the device opened. */
int bpr_audio_start(int rate, int block, void (*fill)(int16_t *stereo, int frames));

/* The largest rectangle of the PSP's aspect inside a cw x ch area, centred:
 * where the picture goes, black bars around it. */
void bpr_fit(int cw, int ch, int *x, int *y, int *w, int *h);

/* A stick at x, y (-32768..32767, y down) to the PSP's 0..255 axes, 128 at
 * rest, with a round dead zone. */
void bpr_stick(int x, int y, uint8_t *ax, uint8_t *ay);

#ifdef __cplusplus
}
#endif

#endif
