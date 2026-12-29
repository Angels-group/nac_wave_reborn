# cluster_output

The part of `carplay-cluster-video` that actually puts a CarPlay frame onto
the instrument cluster, giving CarPlay priority over the car's own
navigation on that screen — without ever becoming a second writer to the
cluster framebuffer.

## What it does

The instrument cluster has a single graphics surface, created and owned by
the head unit's own window-manager stack. The car's navigation draws into it
every frame with the usual GLES sequence: make the cluster context current,
draw, then `eglSwapBuffers`.

This component is an `LD_PRELOAD` library loaded into the navigation process.
It interposes `eglSwapBuffers`. When a CarPlay session is presenting a map to
the cluster (the override is active) and the swap being made is the cluster's,
it draws the latest CarPlay frame over the same back-buffer — the GL context
is already current at that point, because the navigation has just finished
its own frame — and then lets the real swap happen. The result on the cluster
is the CarPlay frame instead of the navigation's.

When no CarPlay frame is being presented, the interposed `eglSwapBuffers` is a
straight pass-through: the cluster shows the car's own navigation exactly as
before. The main centre screen is a different graphics stack entirely and is
never touched.

## Why this way (single writer, no fighting over the screen)

The cluster framebuffer must have exactly one writer at any instant, or the
two sources interleave into a flickering mess and can even reset the panel's
display mode. So this component never opens the framebuffer and never creates
its own surface. It draws into the *existing* cluster surface, in the one
place per frame where that surface's context is guaranteed current — right
before the swap. At any instant the frame on the cluster is either the car's
navigation (pass-through) or CarPlay (override), never a mix.

Interposing `eglSwapBuffers` — a stable, standard EGL entry point — was
chosen over hooking the navigation app's own internal drawing function on
purpose: the EGL call has a fixed C signature that does not change between
firmware builds, whereas an app-internal function is a moving target.

## Status: written, compiles & links for ARM, NOT run on hardware

- Builds cleanly (`-Wall -Wextra`) and links against the head unit's own
  `libEGL.so.1` / `libGLESv2.so.2`; needs only `libGLESv2.so.2` + a
  `GLIBC_2.4`-era libc (well within the target's). See `../../../../BUILDING.md`.
- The NV12→RGB GLES2 draw (`gles_nv12.c`) is the conventional two-texture
  technique and is implemented in full.
- The frame hand-off / control API (`cluster_overlay.h`) is implemented
  (thread-safe staging of the latest NV12 frame).
- **Open, not yet settled: telling the cluster swap apart from the main
  screen's swap.** Both are swaps in the same process but on different
  EGLDisplays; the exact discriminator is left in one function
  (`cluster_is_target` in `egl_hook.c`) with a couple of env-selectable
  strategies, to be reduced to the single correct one once confirmed on a
  device. See `../../docs/DESIGN_NOTES.md`.
- The frame hand-off is now wired end to end: `frames_client.c` runs a
  background thread (started from the library constructor) that connects to
  the decoder daemon's Unix socket `/tmp/nwr_carplay_cluster.frames`,
  receives NV12 frames, submits them with `cluster_overlay_submit_nv12` and
  drives `cluster_overlay_set_active(1)` while frames arrive and `0` when
  the stream ends. `CLUSTER_OUTPUT_FRAMES_SOCKET` overrides the path and
  `CLUSTER_OUTPUT_DISABLE=1` stops the thread from starting.
- Nothing here has run on an actual head unit.

## Files

- `cluster_overlay.h` — the control API the CarPlay side calls: submit a
  frame, turn the override on/off.
- `egl_hook.c` — the interposed EGL entry points and the override state.
- `gles_nv12.{h,c}` — the GLES2 NV12→RGB full-viewport draw.
- `frames_client.{h,c}` — the decoder-socket receiver thread that feeds the
  staging API and toggles the override.

Read `../../docs/DESIGN_NOTES.md` before extending or porting any of this.
