# Design notes: carplay-cluster-video

This records the plan for routing an iPhone's CarPlay map video onto the
instrument cluster, the building blocks it relies on, and — most
importantly — the questions that are still open. There is **no
implementation yet**; this is the document that has to be right before any
code is worth writing.

Treat every constant, path, and stream number here as a hypothesis to be
re-checked against your own target firmware, not as fact.

## Scope

In scope: getting the phone's *rendered map picture* onto the cluster
display as a second CarPlay video stream.

Out of scope here (handled elsewhere or not at all yet):
- The native cluster maneuver widget — that's
  [`cluster-nav-mirror`](../../cluster-nav-mirror/).
- Android Auto. CarPlay first, by project priority; Android Auto is a
  separate transport and a separate design.
- Any audio stream. This is video only.

## The building blocks we intend to reuse (not rebuild)

Everything in this list already exists on NAC Wave 2 (21.08.87.32) and is
used by the stock CarPlay feature. The whole point of the design is to lean
on these rather than reimplement them.

1. **MFi authentication.** The head unit carries an Apple authentication
   coprocessor (version 2.0C) reached over a USB-to-I2C bridge, and a
   driver library (`libNmeAppleAuthImpl.so`, exporting the I2C/DDP/SMSC
   create functions plus certificate and challenge-response calls). The
   stock CarPlay session already authenticates successfully through it.
   **Conclusion: MFi is not a blocker and nothing about it needs
   reimplementing.** We must not end up re-deriving or dumping anything
   here.

2. **The CarPlay session / protocol stack.** The stock stack
   (`libNmeCarPlay.so`, a Cinemo SDK build) already negotiates and runs a
   full CarPlay session with the paired phone. The design reuses that
   session rather than opening a competing one.

3. **The video decoder.** `/usr/lib/libvpu.so.4` is the NXP i.MX6 hardware
   video decoder with a documented C API (`vpu_Init`, `vpu_DecOpen`,
   `vpu_DecGetInitialInfo`, `vpu_DecStartOneFrame`, etc.). It decodes the
   H.264/HEVC NAL units a CarPlay screen stream carries. We call that
   documented API rather than writing a decoder of our own.

4. **The compositor / display.** `libWindowManagerLib.so` exposes a clean C
   API (`WM_ClientInit`, `WM_RegisterNewClient`, `WM_EGLCreateBGSurface`,
   `WM_SetGraphicsMode`, `WM_SetVisibility`). `/etc/windowmanager.conf` is
   byte-identical between Wave 2 and Wave 4 and already names the cluster
   as a display client. `/dev/fb2` is the LVDS2 cluster framebuffer. We
   draw the decoded frames there through this API, not by poking the
   framebuffer blindly.

## The protocol side: why a "second screen" is a real thing

The CarPlay transport is AirPlay-derived and multiplexes several typed
streams over one link. The relevant stream types (from the open
`steelbrain/carplay` protocol work, `carplay-airplay` stream info):

| Type | Meaning |
|---|---|
| 100 | main audio |
| 101 | alternate audio |
| 102 | main high audio |
| 110 | **main screen** (the phone UI the driver sees) |
| 111 | **alternate screen** (a second display — the cluster) |
| 130 | data |

A second display is, at the protocol level, one more entry in the session's
`displays` array plus a stream SETUP with type 111. In other words the
protocol was built to drive more than one screen; we are using it as
intended, not subverting it.

Screen video framing (from the same protocol work): each stream frame has a
fixed-size header, the payload is encrypted with ChaCha20-Poly1305, and the
plaintext is H.264/HEVC NAL units. The per-stream key is derived with
HKDF-SHA512 from the session's shared secret, salted per stream id
(`"DataStream-Salt{id}"`, output label
`"DataStream-Output-Encryption-Key"`). This matters because of open
question Q2 below: the key is a function of the session secret, which the
stock stack owns.

## Two ways to get the second stream, and the trade-off

### Option B1 — reuse the stock session, add stream 111 to it (preferred)
Attach to the running stock CarPlay session and have it (or us, on its
behalf) request the extra display. Pros: MFi, pairing, session management
and the main screen all keep working untouched; we add one stream.
Cons: we don't own the session, so getting at stream 111's decryption key
(derived from the session secret) is the hard part — see Q2. This is the
approach the original project's result implies is workable.

### Option B2 — stand up our own CarPlay server
Run an independent CarPlay endpoint (the Cinemo SDK can act as a CarPlay
server; the capability is compiled in but not enabled in stock). Pros: we
own the session and therefore the keys outright. Cons: now we are
responsible for pairing, MFi handshake sequencing, and not colliding with
the stock session — a much larger surface, and it risks breaking the stock
CarPlay the car already offers.

**Current lean: B1.** It reuses the most and changes the least. B2 is the
fallback if attaching to the stock session proves impossible.

## How the original project appears to do it (for reference, not to copy)

Understanding the reference implementation is useful for knowing the
approach is sound; the code here is still to be written from the protocol
spec, not transcribed.

- The reference adds the second stream by intercepting two points inside
  the stock CarPlay library's own flow: one where the session's reply to
  the phone is built (to advertise the extra display / stream 111), and one
  where a data port for the extra video is set up (a local TCP server the
  decoder side reads from).
- It reuses the stock library's *internal* dictionary-style API to inject
  the extra stream description, rather than hand-rolling the wire bytes.
- Those interception points are **hardcoded offsets into one exact build**
  of the stock library. That is precisely the firmware-pinning this project
  exists to avoid (see the root README). An attempt to carry those offsets
  from the Wave 4 build to the Wave 2 build by matching functions
  one-to-one failed badly (about one function in twenty matched) — the
  Cinemo SDK was recompiled enough between the two versions that
  offset-level porting is not realistic.

**Takeaway:** the *mechanism* (advertise stream 111, open a local video
port, decode, composite) is sound and proven to work once. The *delivery*
(inline patches at fixed offsets) is exactly what not to reuse. A
source-level, version-checked equivalent of "advertise a second display and
route its frames" is the real work.

## Proposed component shape (once the open questions are answered)

A single small native component that:
1. Causes the active CarPlay session to advertise and set up stream 111
   (mechanism depends on resolving Q1/Q2).
2. Receives that stream's frames (a local socket, matching the reference's
   data-port idea).
3. Obtains the stream key (Q2) and decrypts each frame
   (ChaCha20-Poly1305).
4. Feeds the H.264/HEVC NAL units to `libvpu.so.4`.
5. Pushes decoded frames to the cluster surface via
   `libWindowManagerLib.so` → `/dev/fb2`.

Steps 3–5 are well-understood and rest on documented APIs. Steps 1–2 are
where the unknowns are.

## Open questions, in priority order

- **Q1 — Will a paired iPhone accept a request for a second display at
  all?** Inferred "yes" from the original project running on Wave 4, and
  consistent with a BMW iDrive issue thread using the same Cinemo library.
  Not reproduced from source here. Everything downstream depends on this.
- **Q2 — Where does stream 111's decryption key come from under Option
  B1?** The key is derived from the session's shared secret, which the
  stock stack holds. Either we obtain the derived per-stream key from the
  stock session, or we must own the session (Option B2). Unresolved and the
  main reason B1 isn't obviously finishable.
- **Q3 — How does a second component attach to the stock session?** Shared
  socket, an added stream over the existing link, or in-process alongside
  the stock stack. Undecided.
- **Q4 — Does the phone send a *distinct* navigation view on 111, or a
  duplicate of the main screen?** The whole feature's value depends on it
  being the map, not a mirror of the main UI. To be confirmed on hardware.
- **Q5 — Cluster surface ownership.** The cluster already has named window
  manager clients (NAV, RVC, WMDM, by priority). Where our surface sits in
  that priority order, and how it coexists with the native nav widget that
  `cluster-nav-mirror` feeds, needs working out so the two map paths don't
  fight over the screen.

## What would make this real, roughly in order

1. Answer Q1 on hardware: can the stock session be made to advertise a
   second display, and does the phone respond.
2. Settle Q2/Q3: pick B1 vs B2 based on whether the stream key is reachable
   without owning the session.
3. Prove the decode+composite tail (steps 3–5) in isolation, by feeding
   `libvpu.so.4` a known H.264 stream and drawing it on `/dev/fb2` — this
   can be built and tested independently of the CarPlay side.
4. Only then wire the two halves together.

Step 3 is the one piece that can be started now without resolving any of
the CarPlay unknowns, and it's the natural first bit of actual code for
this feature.

## The decoder (`src/decoder/`) — implemented

Step 3's first half is written: a self-contained H.264 decoder wrapper.

### What it is
- `vpu_decoder.h` — a small C API (`vpu_decoder_create` / `_run` /
  `_destroy`) that takes an H.264 Annex-B byte stream and calls back with
  each decoded frame as NV12. It exposes none of the underlying `vpu_lib`
  types, so the rest of the project never depends on them.
- `vpu_decoder.c` — the implementation over the i.MX VPU API: `vpu_Init`
  → `vpu_DecOpen` (AVC, `chromaInterleave=1` for NV12) → prime the 4 MB
  bitstream ring buffer → `vpu_DecGetInitialInfo` → allocate and register
  frame buffers → a loop of `vpu_DecStartOneFrame` / wait on `vpu_IsBusy`
  + `vpu_WaitForInt` / `vpu_DecGetOutputInfo` / emit / `vpu_DecClrDispFlag`.
- `main.c` — a bench harness: decode a `.h264` file to a `.nv12` file.
  Not a deployed component, just a way to exercise the decoder on device.
- The VPU API declarations are vendored in `third_party/imx-vpu/`
  (upstream i.MX VPU public headers, LGPL — see that directory's README).

### What's verified
- Compiles with `-Wall -Wextra` and no warnings, and links against the
  firmware's own `libvpu.so.4`. A successful link confirms every `vpu_*`
  / `IO*` name the code uses actually exists in the device's library.
- Needs only `libvpu.so.4` and a `GLIBC_2.4`-era libc — within Wave 2's
  GLIBC 2.11.1.

### Deliberate choices
- **NV12 output** (`chromaInterleave=1`): one chroma plane, interleaved
  CbCr, which is what the EGL/GLES display path will want as a texture.
- **Streaming (ring buffer) mode** (`filePlayEnable=0`): the decoder is
  fed incrementally, so the same core works later when frames arrive from
  the CarPlay stream rather than from a file.
- **Frame delivered through a callback**, not written to a file inside the
  library: the bench writes YUV, the real feature will hand the frame to
  the display path, with no change to the decoder.

### Open points on the decoder
- **Not run on hardware.** The whole call sequence is from the public i.MX
  VPU API and documented usage, not confirmed against a live VPU. The most
  likely things to be wrong on first contact: the exact end-of-stream
  signalling (`indexFrameDisplay == -1`), and whether the single prime of
  ~64 KB is enough to read the sequence header for every stream.
- **Frame-buffer release.** The bench maps each display buffer to
  userspace and emits it; a real pipeline must respect the VPU's display
  flag lifecycle (don't overwrite a buffer still queued for display). The
  `vpu_DecClrDispFlag` call is there, but the back-pressure between decode
  and display isn't modelled yet — it will matter once the display path is
  real.
- **H.264 only.** CarPlay can negotiate HEVC; this wrapper opens AVC. HEVC
  (`STD_...`) support, if the negotiated session uses it, is not handled.
- **Resolution/stride assumptions.** Buffers are sized from
  `DecInitialInfo` with 16-byte alignment; unusual crop rectangles aren't
  specially handled beyond passing the decoded width/height to the
  callback.

## The cluster output (`src/cluster_output/`) — implemented

This is the half that gets a decoded frame onto the instrument cluster and
gives CarPlay priority over the car's own navigation on that screen.

### How the cluster is driven (the model this is built on)

The instrument cluster is a separate display from the main centre screen,
with its own single graphics surface owned by the head unit's own
window-manager stack. Only that stack opens the cluster framebuffer. The
car's navigation is one client of it and draws every frame with the normal
GLES sequence — make the cluster context current, draw, `eglSwapBuffers`.

Two facts make the chosen approach safe and possible:
- The cluster surface must have exactly one writer at any instant, or the
  sources interleave into a flickering mess (and a stray writer can reset
  the panel's display mode). So we must never open the framebuffer or add a
  second surface.
- At the moment of `eglSwapBuffers` the cluster GL context is current (the
  navigation has just finished drawing). So we can draw our own frame into
  the same back-buffer right before the real swap.

### What's implemented
- **An `LD_PRELOAD` interposer of `eglSwapBuffers`** (`egl_hook.c`). When the
  override is active and the swap targets the cluster, it draws the staged
  CarPlay frame over the back-buffer, then calls the real `eglSwapBuffers`.
  Otherwise it is a pure pass-through. `eglGetDisplay` / `eglInitialize` are
  interposed only to learn which EGLDisplay is the cluster's.
- **A GLES2 NV12→RGB draw** (`gles_nv12.c`): Y in a `GL_LUMINANCE` texture,
  interleaved CbCr in a `GL_LUMINANCE_ALPHA` texture, BT.601 limited-range
  conversion in the fragment shader, one full-viewport triangle strip. This
  consumes exactly the decoder's NV12 output.
- **A control API** (`cluster_overlay.h`): `cluster_overlay_set_active`
  (on/off) and `cluster_overlay_submit_nv12` (thread-safe staging of the
  latest frame).

### Why interpose `eglSwapBuffers` rather than the app's own draw call
`eglSwapBuffers` is a standard EGL entry point with a fixed C signature that
does not change across firmware builds. Interposing it needs no knowledge of
the navigation app's internal functions or object layout, which do change
between builds. This keeps the component aligned with the project rule of not
pinning to one exact firmware image. The trade-off is that the wrapper must
decide, per swap, whether the swap is the cluster's — see the open point
below.

### What's verified
- Compiles `-Wall -Wextra` clean, links against the firmware's own
  `libEGL.so.1` / `libGLESv2.so.2`. Needs only `libGLESv2.so.2` + a
  `GLIBC_2.4` libc. Exports the three interposed EGL names plus the control
  API; the real EGL functions are reached via `dlsym(RTLD_NEXT, ...)`, so
  there is no hard link-time dependency on `libEGL` (correct for an
  interposer — libEGL is already loaded in the target process).

### Deliberate choices
- **Draw-over, not swap-replacement.** The wrapper draws on top of the
  back-buffer and then lets the stock swap proceed, rather than suppressing
  the stock swap and swapping on its own schedule. One buffer, one swap, one
  writer — the simplest way to guarantee no interleaving.
- **Override off by default.** With the override inactive the cluster is
  byte-for-byte stock. The car's navigation keeps working unchanged; CarPlay
  only takes over while a session is actively presenting to the cluster.
- **The discriminator is isolated in one function.** All the "is this the
  cluster swap?" policy lives in `cluster_is_target`, so it can be reduced
  to the single correct rule once confirmed on a device, without touching
  the rest.

### Open points on the cluster output
- **Telling the cluster swap from the main-screen swap.** Both happen in the
  same process but on different EGLDisplays (the cluster uses the i.MX6
  framebuffer EGLDisplay; the main screen uses a wayland EGLDisplay).
  `cluster_is_target` currently supports: match a positively-identified
  cluster EGLDisplay; or (env `CLUSTER_OUTPUT_DPY_IS_DEFAULT`) treat the
  `eglGetDisplay(EGL_DEFAULT_DISPLAY)` handle as the cluster; or (env
  `CLUSTER_OUTPUT_W`/`_H`) match by surface geometry. The single correct
  discriminator has to be picked on real hardware.
- **The `carplay_active` signal.** `cluster_overlay_set_active` must be
  driven by the CarPlay side (an active cluster video stream). That wiring
  belongs to the still-unbuilt CarPlay session part and is not here yet.
- **Leaving the car's navigation running.** This component only discards the
  navigation's *cluster frames* (by drawing over them) while CarPlay is
  active; the navigation still runs and still renders. Stopping it from
  running at all (to save memory/CPU) is a deliberately deferred,
  higher-risk optimisation, not attempted here.
- **Not run on hardware.** Everything above is written from the stock render
  model, confirmed only for compiling and linking.
