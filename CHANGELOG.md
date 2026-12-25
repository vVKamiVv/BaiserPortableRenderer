# Changelog

BaiserPortableRenderer follows [semantic versioning](https://semver.org/) with `include/bpr/bpr.h`
and `include/bpr/platform.h` as the contract. Before 1.0, a minor version may also change the API.

## Unreleased

### psprecomp
- The submodule moves to psprecomp 6d4e8a1, whose sound mixer (sceSasCore) follows the PSP's
  interpolation and envelopes and has the PSP's nine reverb types, used when no hook is set. Nothing
  in BPR's API changes: `psp_sas_set_effect(bpr_reverb)` still puts the geometry-aware reverb in
  place of psprecomp's. `psp_sas_set_effect(NULL)`, the default, now means psprecomp's own reverb
  instead of none.
- A game's sound can be louder or quieter than before, with either reverb: `SetSimpleADSR`'s
  envelopes are now followed, and so are `CoreWithMix`'s volumes for the sound already in its
  buffer. `RevVON` can now mute the direct sound without a hook too.

### Website
- A new look in night blue, gold and magenta, with Space Grotesk for the text and the blackletter
  name kept. Captions sit under the footage instead of on it, and nothing covers or tints a picture.
- The exactness clip is recorded again from `bpr_demo` at 480 x 272 (240 frames, 30 a second, each
  pixel shown as 2 x 2), with a second version for phones, its three pictures one above another. The
  4K clip is recorded again at 1920 x 1088 without text on it.
- The reverb player shows each clip's own loudness and the room to scale, with the measured distance,
  openness and tail beside it.
- Clips load when they come near and rest out of view. F3 cycles none, CRT and LCD on the page, as in
  the renderer's window. Releases before 0.3.0 are folded away.
- More motion: sparks, and cuts between far sections. All of it is off under reduced motion.

## 0.3.4 (2026-12-19)

### Fixes
- Drawing above 1x without MSAA (`bpr_backend_options` with `scale` above 1 and `msaa` 1): a blend
  that differs from the software's only in rounding no longer reads its target (README, "Blending,
  and drawing that reads the target"); the GPU's fixed-function blending draws it, as it already did
  with MSAA. This covers two cases. On any GPU: a blend whose two terms the GPU multiplies by a
  factor other than one or zero, since the GPU rounds their sum once where the software rounds each
  product. On a GPU whose blend unit rounds a product unlike the software (`init` tests for this): a
  blend with one such term. Above 1x, edges and interpolation already differ from the software's, so
  exact rounding isn't worth a copy of the target for every run. The cost showed on AMD's integrated
  Radeon (Direct3D 12, 8x), whose blend unit rounds unlike the software: nearly every alpha blend
  (source term made in the shader, destination factor 1 - As) read its target, about 100 runs a
  frame, and Persona's cutscenes lagged. Unchanged: at 1x without MSAA these blends still read the
  target, and without MSAA the README list's 16-bit framebuffer and dither cases still read it at
  every scale. Known limit: above 1x, a blended picture that a game reads back as data (a CLUT
  index, a colour key) can be a rounding step off, as it already could with MSAA. Measured headless
  on Persona's scripted route (boot, load, a dungeon walk into a battle, about 7,080 game frames) at
  8x without MSAA, with `init`'s rounding test forced to report such a GPU: runs that read their
  target (`bpr_backend_report`) fell from 723,490 to 0, and the route, timed twice, took 16.1 s and
  16.9 s instead of 25.5 s and 20.8 s. The last frame is identical in every measurement. At 1x,
  726,975 runs read their target before and after.
- On a GPU whose blending rounds unlike the software's, `init`'s log line now ends in "left to the
  GPU's blending above 1x and with MSAA", except at 1x without MSAA, where it still ends in "those
  blends read the target".

## 0.3.3 (2026-12-18)

### Fixes
- Drawing above 1x (`bpr_backend_options` with `scale` above 1): bilinearly filtered sprites cut
  from a texture sheet no longer show thin lines along their edges. Previously, outermost pixels at
  higher scales sampled closer to a sprite's texture edge than any 1x PSP pixel does, pulling up to
  half of the neighbouring texel from the sheet (versus about an eighth in the measured Persona
  scene) and turning a faint 1x bleed into a visible line. Now, for sprites (the GE's rectangle
  primitive) and untransformed (through-mode) triangles with two axis-aligned sides and no texture
  projection, when texture alpha is enabled and the draw is not a video frame, each edge uses an
  inset cutoff at the nearer of two positions: the PSP's outermost sample (pixel centre for a
  sprite, 7/16 into the pixel for a triangle) or half a texel inside the edge. The half-texel
  distance uses the coarsest sampled mip level (including texture-pack mip levels), plus half a
  target pixel when anisotropic filtering is active. Any pixel closer to the edge than that cutoff
  also samples at the cutoff and keeps whichever of the two samples has lower alpha (`edge_place()`
  in `shaders/ge.hlsl`; `axis_right()` in `src/prims.c`; `BPR_EX_FLAT` in `src/prims.h`). Opaque
  tiles and strips cut from one texture still meet as before because both samples have equal alpha.
  1x draws, 3D triangles, slanted or texture-projected 2D triangles, draws without texture alpha and
  videos are unchanged. Unit tests in `test_backend` now check `BPR_EX_FLAT` assignment and sprite
  corner coordinates. Measured in Persona at 8x (MSAA 1 with an HD texture pack and MSAA 8 without,
  on Direct3D 12 and Vulkan): a battle sprite's edge pixel changed from RGB (114, 112, 105) to (155,
  138, 142) with MSAA 8, and from (105, 108, 95) to (155, 139, 142) with MSAA 1 and the pack,
  against the 1x value of (155, 138, 141). At 2x against 0.3.2 across eight scenes (40 game frames
  each): the menu, a battle start and two cloud maps are identical; a city map differs on 146 pixels
  by at most 2 of 255 per colour channel; and three fight scenes differ on about 22,000 pixels each,
  all along sprite edges.

## 0.3.2 (2026-12-18)

### Fixes
- Frames in between (`bpr_backend_smooth`): rewritten 2D text no longer slides repeated letters
  across a line, and menu cursors or highlights jumping a row no longer appear halfway between
  rows. When one 2D picture appears more than once in either frame (such as tiles or repeated
  letters), a copy whose first vertex moved more than 2 PSP pixels in x or y now keeps its pair
  (`bpr_pair`) only when the primitive drawn immediately before or immediately after it in the
  newer frame is also a paired 2D primitive whose first vertex moved by the exact same (x, y)
  offset; otherwise BPR draws it as in the newer frame. The 2-pixel allowance keeps a tiled
  background whose tiles wobble by a pixel or two moving together without opening seams. After
  pairing, BPR unpairs any 2D primitive whose first vertex moved more than 8 PSP pixels in x or y
  from rest (`bpr_pair_starts`) and draws it as in the newer frame; a primitive counts as at rest
  when its pair in the older frame had not moved since the kept frame before that, or was new
  there. Primitives already moving (such as a sliding
  panel or scrolling row) and moves of up to 8 PSP pixels from rest still interpolate. Measured
  headless in Persona with the same game frames (in-between pixels more than 24 off both
  neighbouring game frames, 0.3.1 to this change): battle menu while the cursor moves 7,158 to 192;
  a second cursor stretch 480 to 480; menu 0, city map 0, two cloud maps and four battle scenes
  equal or lower.
- Presenting a frame (`bpr_backend.present`) now limits queued GPU work to at most two frames:
  after submitting the current frame's draws, the game's thread waits for the GPU to finish the
  frame from two presents earlier, and `bpr_backend.shutdown` releases any remaining fences. When
  the GPU keeps up, the game's thread does not wait; when the GPU falls two frames behind, the
  game's thread waits for it. Before, nothing made the game's thread wait for the GPU (the window's
  thread waited only for its own presents, and headless runs had no wait at all). When the GPU was
  slower than the game (for example at high scale with MSAA, or in a headless run on a fixed
  clock), frames queued without limit, each holding its cycled upload and uniform buffers, until
  memory ran out and SDL crashed. Seen in 0.3.0 and 0.3.1 at 8x scale with 8x MSAA and an HD
  texture pack without a window: private memory rose from 1.6 GB to 9.7 GB in seconds before a
  segfault (3 of 3 runs crashed at the same frame); now 6 of 6 runs reach the end with private
  memory peaking at 2.8 GB, and 400 headless Persona game frames are byte-identical with and without
  the wait. Runs in a window at 8x scale, 8x MSAA, full colour, frames in between and the HD
  texture pack ran 134 and 150 seconds with no errors.

## 0.3.1 (2026-12-18)

### Fixes
- Frames in between (`bpr_backend_smooth`): 2D primitives no longer slide into another sprite's
  place. Before, BPR paired all primitives across the two kept frames by vertex address; a game
  writing 2D vertices into reused memory shifts every later sprite's address whenever one sprite
  more or fewer is drawn before it, moving each sprite toward its neighbour (such as Persona's
  menu text and battle sprites built from parts). 3D primitives keep vertex-address keys (address,
  type, vertex count, then draw order). 2D primitives (through-mode draws, whose vertices are
  already in screen coordinates without a 3D transform) are now keyed by their picture: primitive
  type, vertex count, texture address (0 when untextured or a clear), and every vertex's texture
  coordinates and colour, ignoring screen position. Copies of one picture (tiles, repeated
  letters) are paired in draw order, or with a small index shift around the difference in copy
  counts when that lowers the median distance their first vertices moved (such as when copies
  scroll on or off at the front of the list; ties keep the smaller shift). A paired 2D primitive
  moves linearly in x and y only when both frames use the same GPU texture buffer, every vertex's
  texture coordinates and colour match, and no vertex moved more than 64 pixels in x or y; an
  animation frame change, a fade, a texture update, a scroll by texture coordinates or a jump past
  64 pixels is drawn as in the newer frame. Measured headless in Persona with the same game frames
  (in-between pixels more than 24 off both neighbouring game frames): menu 8,206 to 0, city map
  2,574 to 0, cloud map 1,221 to 224 (a bouncing arrow).
- Frames in between: in camera-hook and interpolation modes, each plain draw (a draw that does not
  wrap past the target's stride) now gets its clipping rectangle (scissor box) recomputed for its
  moved vertex positions, bounded by the game's scissor rectangle (from 0), the target's stride
  and the target's row count. Before, moved primitives kept the scissor box shrunk to their right
  and bottom edges in the game's frame, so a background in two strips scrolling a pixel at a time
  showed a black column where the strips met, and walls the camera moved closer lost slices. VRAM
  snapshots and 2D draws that wrapped past the stride keep their recorded box. Each plain draw now
  records its target's stride, so the window thread's redraw no longer reads the target table.
  Measured headless in Persona with the same game frames (camera-moved frames against the game's
  next frame, mean absolute difference per colour channel, 0 to 255): first-person dungeon walk
  9.056 to 0.554, battle 8.383 to 0.414.
- `test_frames` now also checks 2D picture-key pairing (including shifted runs of identical
  copies), 2D movement checks (unchanged picture, within 64 pixels), and the moved-draw clipping
  rectangle (`bpr_plain_box`).

## 0.3.0 (2026-12-18)

### Build
- CI also runs on pull requests. Every CI run gets a token that can only read the repository. A
  new CI job, `tools/shaders.py check`, fails when a committed header in `src/shaders/` was not
  built from the current `shaders/*.hlsl`: each header records a SHA-256 hash of its sources, and
  the check compares it with the hash of the sources as they are.
- SDL3, miniz and Basis Universal are fetched by commit hash, not by tag (tags can be moved):
  the same commits as `release-3.4.22`, `3.1.2` and `v2_0_3`. bcdec already was.

### API
- `bpr_audio_stop()` (new) stops the sound and closes the audio device.
- `bpr_audio_start` returns -1 while sound is already playing. Before, a second call opened a
  second device next to the first. To change the rate, call `bpr_audio_stop` first, then start
  again. It also returns -1 for a `rate` or `block` of 0 or less and for a NULL `fill`. A `block`
  of 0 used to hang SDL's audio thread in an endless loop.

### Docs
- `docs/usage.md` checked line by line against the code and rewritten for a reader new to
  BPR: a glossary, the CMake options, the window's keys and calls, which options work after init,
  the reverb in the contents, and where to report a gap. Corrected: `BPR_POST` takes commas or
  spaces, the window's default scale, and the psprecomp commit the reverb hook needs.

### Fixes
- Texture packs are read as untrusted input, with the checks in the bullets below.
- A `[reducehashranges]` entry whose value is 0 or less, or above 1, is ignored, so that size
  keeps the default of 0.5. Before, a value such as 4.0 hashed memory past the end of the texture.
- File names in a pack's `[games]` file must stay inside the pack, as names in `textures.ini`
  already did.
- A pack file over 258 MB (256 MB plus 2 MB) is not read. For a zip entry, the size the zip
  records is checked before the entry is unpacked. Before, a small PNG, ZIM, DDS or KTX2 file, or
  a zip entry, could claim gigabytes.
- A pack image whose header gives more than 8192 x 8192 pixels in all is not decoded.
- A pack PNG must start with its IHDR chunk (the header that gives its size). Its compressed data
  may not inflate to more than the rows IHDR names, because SDL's PNG decoder grows its buffer to
  whatever the data inflates to.
- A Zstandard-compressed KTX2 level may claim no more bytes than its 4 x 4 blocks hold (16 bytes
  each).
- A decoded pack image (all its mip levels together) larger than `BPR_PACK_MB` is refused, and so
  is one larger than 1 GB, whatever `BPR_PACK_MB` is.
- `[hashranges]`, `[reducehashranges]` and `[filtering]` take at most 65536 entries each. Later
  entries are ignored.
- A `textures.zip` that exists but can't be read refuses the whole pack. Before, the folder's
  loose files were used instead.
- A pack image that can't get GPU memory is logged and tried again the next time its texture is
  decoded. Before, it was left out for the rest of the session.
- With frames in between (`bpr_backend_smooth`) off, a texture decoded again is written into the
  GPU buffer it already has. Draws queued before that write no longer show the new texels: they are
  sent to the GPU first.
- An indexed (palette) texture's cache key hashes as many palette bytes as the largest CLOAD (the
  GE command that loads a palette) has copied, up to 2048. Before, it always hashed the first 1024
  bytes, so palettes that differed only after byte 1024 shared one decoded texture.
- Texture uploads go to the GPU in batches of about 256 MB. A batch is sent before an upload would
  take it past 256 MB; one larger upload goes alone. The batch's byte total is counted in 64 bits.
  Before, many large pack images queued at once wrapped the 32-bit total. The staging buffer that
  uploads are copied through is released after a batch once it has grown past 512 MB, instead of
  being kept for the session.
- BPR keeps 4 depth buffers. A fifth depth-buffer address takes over the buffer used longest ago
  (never the one for address 0), after that buffer's depth is copied back to VRAM. Before, every
  draw with a fifth depth buffer used the first buffer's depth.
- These limits are logged once each when a game reaches them: more than 4 depth buffers, more than
  8 framebuffers (the ninth and later are drawn in software), and more than 256 GPU pipelines
  (draws that need a new one are not drawn). A swapchain texture that can't be acquired is also
  logged once.
- With frames in between on, a frame taller than 512 rows is not redrawn as an in-between frame.
  Its draws could copy past the 512 rows the redraw's pictures hold.
- Depth copied back to VRAM stops at the last row its depth texture holds.
- A CPU store into VRAM no longer checks every cached texture. It checks them only when the store
  lands inside the address range of the VRAM textures drawn this frame.
- A minimised window does no GPU work and waits 10 ms between turns of its loop. Before, it tried
  to present again at once, which on Vulkan kept a CPU core busy (measured: about 0.9 s of CPU time
  a second before, 0.2 to 0.3 s after).
- A window that fails to open shuts down only SDL's video and gamepad parts, not the audio a host
  started.
- Unplugging the gamepad in use switches to another one still plugged in.
- Above 48 kHz, the reverb's delays keep the lengths in samples they have at 48 kHz, so they are
  shorter in time. Before, at 96 kHz all eight comb filters were cut to the same 2048-sample
  buffer length, so the reverb tail repeated every 2048 samples.
- Texture packs load on Windows from a folder whose path has characters outside the ANSI code
  page (a user name in another script, a dash or quote in a mod's name): their files are opened
  through the UTF-8 path the host passes (`textures.zip` already was). `BPR_CHECK_DIR` images too.
- `bpr_window_open` fails, with a log line, once `bpr_backend.init` has succeeded: the backend's
  own device could not show its textures in that window.
- `BPR_ROOM_LOG=0` (or empty) is off, as for `BPR_CHECK`.
- psprecomp moved to 91b60b1 on its `persona` branch: VRAM accesses reported before they happen,
  the SAS effect hook for the reverb, a bounds check in `psp_mem_ptr` that a size near 4 GB
  wrapped round and passed, and its other fixes since 2985002.
- Header comments: `init` also takes MSL; `BPR_CHECK_DIR` saves frames above `BPR_CHECK_MIN`;
  `bpr_window_screenshot` draws as the window does. `test_upscale` builds without fused
  multiply-adds like the other tests.

### Website
- A new design in violet and gold, in manga ink and screentone, with a blackletter wordmark. The
  ten demos are a list beside one player: sliders for resolution, MSAA, anisotropic filtering,
  texture packs, upscaling, widescreen and the CRT look, the 4K clip, and the reverb clips labelled
  with the room the rays measured at each moment. The status can be filtered by done and opt-in; the
  games are rows; a real `BPR_CHECK` line from the demo answers the code; keys and environment
  settings are listed apart; the releases sit on a timeline, each linking to its page.
- Motion where it means something: the wordmark's plate settling into register, the check log
  typed out, each game's Matched stamped in. All of it is off under reduced motion, and the hero
  and exactness videos pause off screen.
- A skip link, a main landmark, keyboard use of the tabs, sliders and audio player, text for
  every video and comparison, links to a single demo, and a share preview.

## 0.2.0 (2026-12-11)

### Widescreen (opt-in)
- `bpr_backend_widescreen(max_aspect)` (from any thread at any time, from the next frame on; at
  most 8, 0 off, the default), or `BPR_WIDE=<aspect>` for a host with no setting of its own (read
  at init when the host set none). The PSP's 480 x 272 is already about 16:9, so it is for wider
  displays (21:9, 32:9). It draws at the window's aspect when that is at least 3% wider than the
  PSP's, up to the maximum; headless, at the maximum.
- VRAM, targets, copy-backs and textures stay as they are. Into a full-width buffer the game
  showed in the last eight presents, with the whole width's scissor, 3D in perspective is squeezed
  toward the screen's middle through its transform, so what lay past the PSP's edges comes into
  the 480 columns, and the window stretches it back out. While the buffer is wide, 2D (and
  orthographic 3D) is squeezed about the middle too, so a HUD keeps the PSP's aspect. Clears,
  draws across the whole width, 2D textured from a buffer the GPU drew and anything before the
  buffer is wide are left as they are. A colour clear or an opaque 2D picture over the whole
  screen, or the CPU writing all of it (a movie), starts the buffer over at the PSP's aspect.
  An opaque copy over the whole screen of a frame shown takes that frame's aspect, a CPU copy of
  a picture drawn wide keeps it, and a buffer made taller keeps its own. A texture over bytes the
  CPU rewrote is not taken for a copy of a frame.
- `bpr_backend_widescreen_hud(mode)` (from any thread at any time), or `BPR_WIDE_HUD=edges` for a
  host with no setting of its own (read at init): `BPR_HUD_MIDDLE`, the default, or
  `BPR_HUD_EDGES`, which pins a 2D draw wholly in the left or right 40% of the screen to that edge
  of the wider screen. Opt-in, as 2D drawn over the 3D (particles drawn as sprites) moves with it
  and text drawn a letter at a time across the 40% mark comes apart.
- The window reports its aspect as it opens, so the first frames are drawn at it rather than at
  the maximum, and fits the picture at the aspect it was drawn at, read together with the picture
  (a refresh never pairs one frame's aspect with another's picture); `bpr_backend_screenshot`
  stretches the picture to that aspect.
- Squeezed 2D that maps one texel to one PSP pixel keeps taking the nearest texel at a scale
  above 1. Where the squeeze times the scale is under 1 (at 2x, aspects past about 3.5), that
  drops texel columns.
- Off whenever the software draws (`BPR_CHECK`, `BPR_SOFTWARE`); off, output is unchanged. Tried
  headless in Monster Hunter Freedom Unite at 2.37 (more of the house on both sides, the dialogue
  box keeps its shape) and in Kingdom Hearts Birth by Sleep in a window at 21:9. Limits are in
  docs/usage.md.

### Post-processing (opt-in)
- `bpr_window_post(fxaa, sharpen, look)` (from any thread at any time) with `BPR_LOOK_NONE`,
  `BPR_LOOK_CRT` and `BPR_LOOK_LCD`, or `BPR_POST` for a host with no setting of its own
  (comma-separated `fxaa`, `sharpen` or `sharpen=0..1`, `crt`, `lcd`; read when the window opens,
  and only while the host has called none). F3 in the window cycles the look: none, CRT, LCD.
- The window's last passes over the picture (`shaders/post.hlsl`, `src/post.c`): FXAA at the
  picture's own size, only while the backend draws without MSAA; contrast-adaptive sharpening, 0
  to 1, as it is scaled; a CRT look (scanlines for each PSP line and an aperture grille) or an
  LCD look (a pixel grid and a red, green and blue tint across each pixel). At the PSP's size a
  look takes one colour per PSP line or pixel; a picture drawn at a higher scale keeps its
  detail. The LCD's cells stay square under widescreen. A look fades in from 2 window pixels per
  PSP line (none) to 4 (full). F3 steps from the look in effect, so a host's `bpr_window_post`
  made at the same moment is not lost.
- All off by default; off, the window draws exactly as before. VRAM, the backend's picture and
  `bpr_backend_screenshot` are untouched. If the passes can't be made, the window draws the plain
  scale for the rest of the run. There is no SMAA: of the roadmap's "FXAA or SMAA", FXAA was
  built.
- `bpr_window_screenshot(w, h)` gives the picture as a w x h window would show it (bars, scaling
  filter, passes), on the game's thread after a present, with or without a window. It draws
  through the window's own path, so it follows the window's filter (sharp bilinear by default)
  and the picture's aspect, and shows the game's frame, not the frames in between.

### Texture upscaling (opt-in)
- `bpr_backend_upscale(factor)` (from any thread at any time; 2 to 4, more taken as 4, 0 or 1 off,
  the default), or `BPR_UPSCALE=<factor>` for a host with no setting of its own (read at init, and
  only when the host has not turned it on). A change decodes every texture again. Off whenever the
  software draws (`BPR_CHECK`, `BPR_SOFTWARE`).
- The game's textures, every mip level, drawn `factor` times larger each way without a pack,
  through an edge-directed filter in the manner of xBR written for this library (`src/upscale.c`;
  xBRZ's own code is GPL and was not used): diagonal edges smoothed, gradients blended smoothly,
  straight edges and text kept sharp. Where alpha varies, transparent texels add no colour; a
  texture of one alpha throughout keeps its RGB as it is.
- Filtered on worker threads (a quarter of the cores, 1 to 4), so the game's thread never waits:
  a texture is drawn at the game's size until its job comes back, and the result goes in at the
  next present (or 100 ms after the last present, for a host that presents rarely). One
  rewritten within 60 frames of its last decode is filtered once it has held still for 30 frames.
  At most 256 textures (256 MiB of texels) wait for a worker. If no worker thread can be made,
  upscaling stays off (logged). Left at the game's size: a pack's images (a pack wins), videos,
  textures built on the GPU from pictures it drew or over a buffer it draws into, textures drawn
  with a colour test (exact colours), a texture past 16 MiB upscaled, and any texture that would
  take the texture cache's buffers past 1 GiB. While upscaling, the wrap or clamp mode is part of
  a texture's cache key.
- Kingdom Hearts Birth by Sleep at 3x with `BPR_UPSCALE=3` and widescreen ran 4,206 game frames in
  110 s against 4,251 without either. Limits
  (a tight atlas's next tile at a tile's edges) are in docs/usage.md.

### Changed
- Projected textures with a vertex q at or below 0 are drawn on the GPU: such a primitive keeps
  w and passes u, v and q per vertex, and the shader divides u and v by q per pixel. 1x stays
  exact against the software.
- A primitive that reaches past its target's stride (on the PSP it goes on into the next rows)
  is drawn on the GPU, once for each stride it reaches, moved back a stride and down a row each
  time and cut to the stride, the dither matrix taken at the pixel's place before the move.
- Left to the software, one primitive at a time: mip levels past 1024 texels (or more than 7
  levels; only out-of-range registers reach it) and, past the stride, a primitive as wide as the
  stride or wider, one with a vertex behind the eye, or one using depth of another stride. None
  of the game runs logged reaches them. The report's clause reads "(mip levels past 1024 texels;
  past a target's stride as wide as it, behind the eye or with depth of another stride)".
- When another target was drawn over a target's bytes (another stride or format over the same
  VRAM), its picture goes to VRAM and the target takes the overlapped rows back before its next
  draw, so both show what the PSP's one memory holds. `bpr_backend_report` counts these as "N
  syncs for a target drawn over another's bytes" (0 in Monster Hunter Freedom Unite and Kingdom
  Hearts Birth by Sleep runs).
- Geometry-aware reverb: the room estimate (the kept triangles and the 128 rays) runs on a thread
  of its own, "bpr room", started at the first estimate and stopped by the backend's shutdown.
  The drawing path only copies the triangles and hands them over; in Monster Hunter Freedom
  Unite's house it takes 0.23 to 0.28 ms per estimate, from 5.7 to 5.9 ms. The room reaches the
  reverb one estimate (four shown frames) later. Without the thread, the estimate runs on the drawing path as before
  (logged once). `BPR_ROOM_LOG` lines end with the time on the drawing path and on the room's
  thread.
- Geometry-aware reverb: the reverb's level follows the room constant (Sabine's reverberant
  field) instead of openness alone: a small closed room about as loud as before, a big hall
  quieter, open spaces nearly dry. In a recorded Monster Hunter Freedom Unite play the village's
  reverb drops by about 12 dB, to about 20 dB under the house's (was 10 dB under).

### Tools
- `bpr_demo --paths` also draws a dithered strip past a 64-wide target's stride and a projected
  triangle with one vertex's q below 0; both match the software exactly under `BPR_CHECK` on
  Direct3D 12 and Vulkan. `test_backend` checks how a projected triangle's q is passed.
- `bpr_demo --wide A` draws with widescreen at aspect A and saves frames stretched to it (645 x
  272 at 2.37); the macOS CI job checks that size, and that the middle 480 columns of a wide frame
  match a plain run's frame, which the plain frame stretched does not. `--paths` under
  `BPR_CHECK` is unchanged on Direct3D 12 and Vulkan. `test_platform` checks `bpr_fit` with a 21:9 picture.
- `bpr_demo --post LIST` (as `BPR_POST`) turns on the window's passes and `--shot WxH` (1920 x
  1080 by default with `--post`) saves each frame as `wNNNN.ppm` through `bpr_window_screenshot`;
  the macOS CI job runs `--post fxaa,sharpen,crt --shot 960x544` and checks the picture's size and
  that it is lit.
- `bpr_demo --upscale N` draws the demo's textures N times larger through the upscaling filter
  (`bpr_backend_upscale`); at 4x the panels come out crisp and the glows smooth.
- `test_upscale` (ctest `upscale`) checks the filter: flat textures unchanged at every factor, a
  straight edge left sharp, a diagonal staircase smoothed, no colour from transparent texels, a
  gentle ramp smooth and rising, an alpha-0 texture's RGB kept, an odd factor on an odd, non-square
  size, and bad sizes refused.
- `test_acoustics` checks a roofed room whose back the camera never sees (closed, where the same
  room without a roof reads open) and the reverb's level (a small closed room far louder than a
  big half-open space).
- `tools/shaders.py` also compiles `shaders/post.hlsl` into `src/shaders/post_dxil.h`,
  `post_spirv.h` and `post_msl.h`.

### Website
- A site on GitHub Pages (`site/`, published by `.github/workflows/pages.yml`): the demos as videos,
  sliders to compare the PSP's resolution with 4x, MSAA, anisotropic filtering and a texture pack,
  and the reverb's recording, all from `bpr_demo`, with God of War: Chains of Olympus's own sound,
  the reverb off and on.

### Fixed
- Geometry-aware reverb: a sky drawn round the camera (a model with its origin at the eye) is left
  out of the room, as it would close every ray. Found in a local God of War: Chains of Olympus test,
  where the open fields read as a 5 m closed room; with the sky left out they read 26 to 41 m and
  about 60 to 77% open, against 17 m in the throne room and 10 m in a hallway.
- Geometry-aware reverb: walls behind the camera that the game never draws no longer read as open
  indoors. A ray that meets nothing counts as open where the game has shown that direction since
  the last new place; one never in view counts by how much sky is open overhead (rays within 45
  degrees of up that meet a surface facing down are a roof). In a recorded Monster Hunter Freedom
  Unite play the house reads 12% open (was 16%); the village keeps its openness.

## 0.1.2 (2026-12-10)

### Fixed
- Drawn larger, text, menus and logos no longer show thin lines at their edges, nor blur: a 2D
  draw that maps the game's texture one texel to one PSP pixel takes the nearest texel, as the
  PSP's picture made larger, where the game's bilinear filter had reached into the texels beside
  each sprite (Persona's title screen and Atlus logo). 1x is unchanged.

### Geometry-aware reverb
- The room comes from rays cast round the camera through the triangles kept across frames, not
  only from what the view shows: walls behind the camera and a ceiling above it count once they
  have been drawn, and open sky above reads as open. A game that puts the camera in the world
  matrix (Monster Hunter Freedom Unite) has its camera's move found from the triangles drawn in
  two frames in a row; things that move on their own are let go. Up comes from each draw's world
  matrix, not the camera's, for these rays and the view's estimate, which stands in while the
  store fills. Estimated every fourth frame. In MHFU's village the reverb's level is now under a
  third of the house's (it had been nearly the same). `BPR_ROOM_LOG=1` logs how it was measured.
- `bpr_demo` hands the GE's transform over as a game does: world positions, the camera in the
  view matrix, and triangles reaching behind the eye handed over and marked, not dropped.

## 0.1.1 (2026-12-10)

### Fixed
- MSAA: no more seams where triangles meet, and no fringe past a shape's edge. Triangles are
  moved a sixteenth of a pixel so that the GPU's pixel centre is the software's sample point;
  with MSAA the samples decide instead, and a moved shape whose edge lay on a pixel's covered a
  sixteenth of the next column and row. Each draw is clipped at its last pixel, so where two
  shapes met those samples were drawn by neither: Persona's movies, drawn in strips 64 pixels
  wide, showed a dark line every 64 pixels at 4x. With MSAA triangles now stay where the GE
  puts them. (A first fix widened the clip instead, which let a single shape's edge bleed a
  quarter of an output row into the next.) `bpr_demo --paths` draws such strips.

### Licence
- The renderer is now under the Mozilla Public License 2.0 (it was MIT): a game can use it
  whatever its own licence, a changed file of the renderer is shared under the MPL, and a game
  that ships it says where its source is. Each source file carries an SPDX line, and
  `tools/shaders.py` writes one into the headers it generates. 0.1.0 stays MIT.

### Pipeline list (opt-in)
- `bpr_backend_pipeline_cache(path)`: the pipelines a game makes are listed in a file, and the
  next start makes them on a thread in the background, so the first use of an effect doesn't
  wait for its pipeline (up to 0.7 s each on Vulkan with the driver's cache empty). The thread
  takes the draw lock only to look up and add, and the backend's shutdown stops it. Keys are
  checked on load (hex digits only, no SDL INVALID enum where the field is used), at most 128
  are kept, a file over 4 KB or a damaged one starts afresh, and an unwritable one gets nothing added. The report gives the time
  spent making pipelines while drawing and at start. `bpr_demo --pipes FILE` uses it.

### Geometry-aware reverb (opt-in)
- `bpr_backend_room(units_per_metre)`: each frame's opaque 3D triangles, sampled at 16 x 9 points
  through the screen as rays from the camera meet them, give the room's size, openness and decay
  (`bpr_backend_room_now`). Floor (a surface facing the world's +y) encloses nothing, so open
  ground reads as open: in Monster Hunter Freedom Unite's village the floor had made it read as
  nearly closed (3 to 22% open), close to a house.
- `bpr_reverb(send, mix, frames, rate)`: the sound a host sends to it through a Freeverb-style
  reverb set by that room, added into its mix. `test_acoustics` checks the estimate and the
  reverb without a GPU.
- With psprecomp, `psp_sas_set_effect(bpr_reverb)` hands it the reverb sends a game gives its
  SAS voices, the game's effect volume and on/off switches respected (docs/usage.md).

### Fixes
- Fog's last multiply-add in the shader could be fused by the GPU's compiler and round unlike the
  software: a few fogged pixels a step (1/255) off. It, and the same step for w (the slope mode's
  level) and a sprite's u and v, now stay unfused.

### Tools
- `bpr_demo`'s 3D draws carry their transform, as the GE's do, so its fog shows (before, the
  floor and the cubes were drawn without it).
- `bpr_demo --paths` also draws through the compute shaders (pictures and depth used as
  textures), draws that read their target and a depth read-back; the macOS CI job runs it on
  Metal (the 60-frame run checked against the software rasterizer, the 2x / 4x MSAA run not) and
  fails unless the report shows each GPU-side path ran on the GPU.

## 0.1.0 (2026-12-09)

The first release.

### The GPU backend (`bpr_backend`)
- Draws the GE's primitives on Direct3D 12, Vulkan or Metal through SDL_GPU (DXIL, SPIR-V and MSL
  shaders, kept in the repository; `init` uses the first of DXIL, SPIR-V and MSL the device
  takes): texture functions, blending, alpha test, fog, dithering, depth, culling, CLUT textures, a
  texture cache, and VRAM framebuffers as render targets.
- The rest of the GE: stencil, colour test, logic ops, write masks, mip levels (slope mode too),
  texture projection and environment mapping on the GPU; the few cases the GPU can't draw go
  through psprecomp's software rasterizer, one primitive at a time.
- Textures over pictures and depth the GPU drew are built on the GPU where they can be
  (direct-colour, unswizzled, single-level textures; depth when it can be sampled); pictures and
  depth go back to guest VRAM when the CPU side or the software needs them, in draw order where
  they overlap.
- `BPR_CHECK=1` compares every frame with psprecomp's software rasterizer. At the PSP's size,
  without MSAA, full colour, anisotropic filtering above 1 or a texture pack, the GPU's frames
  equal the software's pixel for pixel in the demo and in the checked scenes.
- `BPR_GPU_DEBUG=1` turns on SDL's GPU validation (on macOS, Apple's Metal validation layer); off
  by default.

### Beyond the PSP
- `bpr_backend_options`: up to 8 times the PSP's resolution, 2 to 8 MSAA samples, full colour (no
  dithering or 16-bit rounding).
- `bpr_backend_anisotropy`: anisotropic filtering, up to 16 samples, settable at any time.
- Texture packs in PPSSPP's format (`bpr_backend_textures`, `bpr_backend_texture_packs`,
  `bpr_backend_game`): PNG, DDS, KTX2 and ZIM images, hash ranges, mip levels, per-game files;
  new textures can be dumped under the names a pack gives them.
- `bpr_backend_smooth` (opt-in): frames in between the game's, interpolated or moved on by a host's
  camera hook (`bpr_backend_camera`).
- `bpr_backend_screenshot`: the frame shown, as the GPU drew it.

### Window, input and audio (`baiser`, SDL3)
- Borderless and exclusive fullscreen, three filters, gamepads, 16-bit stereo audio.

### For ports
- psprecomp comes in as a submodule (`external/psprecomp`) at the interface BPR needs; set
  `BPR_PSPRECOMP_DIR` to build against another checkout.
- Needs CMake 3.20, a C11 compiler and a C++17 compiler. The first configure fetches SDL3
  (`release-3.4.22`), miniz, bcdec and Basis Universal.
- On GCC and Clang (`clang-cl` too), BPR's targets and `psprecomp` are built with
  `-ffp-contract=off` (a host's own `psprecomp` target gets the same once the whole project is
  configured), because the GPU matches the software rasterizer to the bit and fused multiply-adds
  (as on ARM64) shift the software's results; a host building `psprecomp` outside CMake needs the
  same flag.
- Platforms: Direct3D 12, then Vulkan when a Direct3D 12 device can't be made, on Windows; Vulkan on
  Linux; Metal on macOS.

### Tools
- `bpr_demo`: an original scene drawn the way a recomp draws, at any scale, MSAA, anisotropic
  filtering or texture pack, checked against the software rasterizer.
- `tools/shaders.py` regenerates the DXIL, SPIR-V and MSL shaders (`ge_dxil.h`, `ge_spirv.h`,
  `ge_msl.h`) from `shaders/ge.hlsl` and `texels.hlsl`.
- CI builds and runs the unit tests on Windows, Linux and macOS (Apple Silicon, `macos-15`). On
  macOS it also runs `bpr_demo` on Metal under `BPR_CHECK` (60 frames matching the software
  rasterizer, then 30 frames at 2x with 4x MSAA and 16x anisotropic filtering, on Apple's
  paravirtual GPU; no physical Mac has been tested, and compute-shader paths and draws that read
  their target are not yet exercised on Metal by CI).

### Tested with
Persona's recomp (the renderer's home game), and through small adapters kept outside the
repository: Kingdom Hearts Birth by Sleep, Monster Hunter Freedom Unite, Valkyria Chronicles II
and 3, and Phantasy Star Portable 2 Infinity's opening screens. Every frame checked in those runs
matched the software rasterizer.
