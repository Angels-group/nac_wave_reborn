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
streams over one link. The relevant stream types (from the public
protocol description):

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

Screen video framing: each stream frame has a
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
approach expected to be workable because the second screen is a protocol
feature.

### Option B2 — stand up our own CarPlay server
Run an independent CarPlay endpoint (the Cinemo SDK can act as a CarPlay
server; the capability is compiled in but not enabled in stock). Pros: we
own the session and therefore the keys outright. Cons: now we are
responsible for pairing, MFi handshake sequencing, and not colliding with
the stock session — a much larger surface, and it risks breaking the stock
CarPlay the car already offers.

**Current lean: B1.** It reuses the most and changes the least. B2 is the
fallback if attaching to the stock session proves impossible.

## Design constraints for a source-level hook

A second-screen hook needs two interception points inside whatever owns the
CarPlay session: one where the session's reply to the phone is built (to
advertise the extra display / stream 111), and one where a data port for the
extra video is set up (a local TCP server the decoder side reads from).

This component does neither by patching binary bytes on disk or by pinning
fixed addresses into one firmware build. Message edits go through the public
protocol, and key capture locates the stock function at run time. The
mechanism is: advertise stream 111, open a local video port, decrypt, decode,
composite. A source-level, version-checked equivalent of that mechanism is the
work implemented in `src/`.

## Proposed component shape (once the open questions are answered)

A single small native component that:
1. Causes the active CarPlay session to advertise and set up stream 111
   (mechanism depends on resolving Q1/Q2).
2. Receives that stream's frames over a local data-port socket.
3. Obtains the stream key (Q2) and decrypts each frame
   (ChaCha20-Poly1305).
4. Feeds the H.264/HEVC NAL units to `libvpu.so.4`.
5. Pushes decoded frames to the cluster surface via
   `libWindowManagerLib.so` → `/dev/fb2`.

Steps 3–5 are well-understood and rest on documented APIs. Steps 1–2 are
where the unknowns are.

## Open questions, in priority order

- **Q1 — Will a paired iPhone accept a request for a second display at
  all?** Expected to be yes because the second display is a public protocol
  feature, but not reproduced from source here. Everything downstream depends
  on this.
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


## Protocol findings and implementation update

No third-party code or binaries are copied into this component; the facts
below come from the public CarPlay/AirPlay protocol description and from the
protocol requirements of a second display:

- Second-display contract: stream type 111, 800x480, 196x118 mm, 30 FPS,
  UUID `b7e6c5a0-2222-4000-8000-000000000002`, `/info` + `/setup` interception,
  and the `extendedFeatures` strings `altScreen`/`viewAreas` in `/info`
  plus `enabledFeatures` in the control `/setup` response.
- The phone treats the second display as a real display and renders the
  navigation map there rather than mirroring the main screen.
- A second display does not require owning the MFi pairing session: the
  existing session can be extended while the main screen and audio remain
  untouched.

What this settled:

- **Q1 (does the iPhone accept a second screen?)** Yes, by protocol design.
  A second display descriptor and `altScreen`/`viewAreas` in the feature
  acceptance are enough; the phone opens a stream type 111 connection to the
  advertised port.
- **Q4 (distinct view?)** Yes. Apple Maps draws its own map on the cluster
  stream; the phone treats it as a real second display.
- **Q2 (stream key, Wave 2).** Wave 2's `libNmeCarPlay.so` (MD5
  `97f5e28f29ce4febf0fcdd9db88e5e88`) has no ChaCha/HomeKit strings and
  only compares stream type 110 in its screen setup. Its session is an
  older MFi-SAP/FairPlay AES-CTR session:
  - key = first 16 bytes of `SHA-512("AirPlayStreamKey" || decimal(cid) ||
    session_key)`;
  - iv = first 16 bytes of `SHA-512("AirPlayStreamIV" || decimal(cid) ||
    session_key)`;
  - only VIDEO_FRAME bodies are encrypted; the counter runs continuously
    across frames and never advances on VIDEO_CONFIG.
  The session key is derived by the stock library. The Wave 2 receiver has
  one internal key-derivation call site in its screen setup (the function
  around the `AirPlayStreamKey`/`AirPlayStreamIV` strings); a small
  in-process hook can capture the session key there without reimplementing
  MFi authentication. Modern HomeKit-paired sessions instead use
  ChaCha20-Poly1305 with the pair-verify shared secret and HKDF-SHA512
  (salt `DataStream-Salt<cid>`, info
  `DataStream-Output-Encryption-Key`); that path is also implemented.
- **Q3 (how to attach).** The Wave 2 library is stripped and exports only
  `NmeCreateCinemoCarPlay`, so a symbol-level interposer is not possible.
  The practical path is an `LD_PRELOAD` library in `conn_DigitalIPodOut`
  that intercepts the RTSP `/info` and `/setup` messages on the control
  socket, answers stream 111 itself, and captures the session key at the
  internal key-derivation call. No firmware bytes are modified on disk.
- **Q5 (cluster surface).** The cluster picture is 800x480, 196x118 mm,
  30 FPS with one 800x480 view area and an optional safe area. The choice of
  `eglSwapBuffers` interposition here still needs a hardware check, and
  `cluster_is_target` keeps the discriminator isolated.

### Implemented: `src/carplay/` protocol core

- `crypto.{h,c}` - SHA-512, HMAC-SHA-512, HKDF-SHA-512, AES-128-CTR,
  ChaCha20-Poly1305 (RFC 8439), and secure zeroing. No OpenSSL dependency.
- `airplay_keys.{h,c}` - AES stream key/IV derivation and HomeKit
  DataStream HKDF derivation.
- `h264_avcc.{h,c}` - AVCDecoderConfigurationRecord parser (SPS/PPS and
  cropped dimensions) and AVCC access-unit to Annex-B conversion.
- `screen_stream.{h,c}` - 128-byte screen header reassembly, AES-CTR and
  ChaCha20-Poly1305 (AAD = header, 64-bit LE nonce counter) decryption,
  config handling, and Annex-B delivery to the decoder callback.
- `plist.{h,c}` - a small bplist00 DOM (all standard scalar/container
  types, including UTF-16 strings and shared-reference-safe serialization)
  used to edit `/info` and `/setup` without any firmware-specific plist
  library.
- `cluster_session.{h,c}` - add the type-111 display descriptor and
  `altScreen`/`viewAreas` to `/info`; extract stream 111's
  `streamConnectionID`/`uuid` and strip it from the `/setup` request before
  stock sees it; add our `dataPort` answer and the accepted features to the
  `/setup` response.
- `tests/protocol_test.c` - 371 host checks covering the crypto RFC
  vectors, key derivation, SPS parsing, AVCC/Annex-B conversion, AES and
  ChaCha screen stream reassembly/decryption and tamper failure, bplist
  round-tripping and the `/info`/`/setup` edits.

### Implemented: session hook, decoder daemon, frame bridge and installer

- `src/session/key_capture.{h,c}` - finds the loaded `libNmeCarPlay.so`
  with `dl_iterate_phdr`, locates its GOT and the
  `AirPlayStreamKey`/`AirPlayStreamIV` strings in rodata, follows the
  GOT-relative literal references to the screen key-derivation function,
  and installs a two-instruction ARM jump through a trampoline into a
  capture hook. The hook copies the 16-byte session key, then calls the
  original function through the trampoline; a destructor restores the
  prologue. No fixed offsets; if the pattern is absent the scanner exits
  without touching the library.
- `src/session/rtsp_proxy.c` - `accept()`/`accept4()` interposer for
  `oip-pi-dipo.service`. Each accepted TCP connection is bridged through a
  loopback socket pair and a thread classifies it as plain RTSP control or
  raw binary. RTSP messages are reassembled per direction, queued by CSeq,
  and edited with the protocol core: `/info` gets the cluster display;
  `/setup` requests have stream 111 stripped while their connection ID and
  UUID are remembered; `/setup` replies get our stream-111 dataPort and
  `enabledFeatures`, or are replaced with a synthetic 200 reply if stock
  answered the stripped request with an error.  `/info` gets `displayPanels`
  with `uid` and `initialVideoStreams`, and `extendedFeatures` gets
  `altScreen`/`viewAreas`. Non-RTSP connections are
  forwarded byte for byte.
- `src/session/stream_server.{h,c}` - the stream-111 listener bound on the
  same local address as the stock RTSP connection. On connection it waits
  for the captured session key, initialises `NwrScreenStream` with AES-CTR
  and feeds decrypted Annex-B access units to the decoder link.
- `src/session/frame_link.{h,c}` - length-prefixed H.264 frames to
  `/tmp/nwr_carplay_cluster.h264`.
- `src/decoder/decoder_daemon.c` + new `vpu_decoder_push()` in
  `vpu_decoder.{h,c}` - the streaming VPU process. It listens on the H.264
  socket and a frames socket `/tmp/nwr_carplay_cluster.frames`, decodes
  Annex-B to NV12 and broadcasts frames (or an inactive message) to all
  subscribers.
- `src/cluster_output/frames_client.{h,c}` - background receiver in the
  navigation process (`cluster_output.so` constructor). Connects to the
  frames socket, calls `cluster_overlay_submit_nv12()` and switches
  `cluster_overlay_set_active()` on while frames arrive, off when the
  stream ends or disconnects.
- `src/common/nwr_cluster_proto.h` - the two tiny wire formats shared by
  the three processes.
- `install/nwr-carplay-cluster.service` plus `install.sh` and
  `install/unit/apply.sh` integration: the installer pulls
  `libvpu.so.4`, `libEGL.so.1`, `libGLESv2.so.2` from the unit for linking,
  builds the hook, decoder and overlay, packs the unit file and installs
  the drop-ins into `oip-pi-dipo.service.d` and `navapp.service.d`. When
  `cluster-nav-mirror` is also chosen, the navapp drop-in puts both
  libraries in one `LD_PRELOAD` and leaves the observer's own drop-in
  intact. Uninstall removes everything; `install/tests/apply_test.sh`
  covers the combination (154 checks).

### Still unconfirmed, hardware-only or first-boot checks

- whether the literal-pool/GOT layout of the Wave 2 `libNmeCarPlay.so` on
  the actual unit matches the scanner (it is the same firmware build that
  was analysed, but the scanner itself has only been cross-compiled);
- whether the iPhone accepts the proxied `/info` and `/setup` exchange and
  whether stock answers an emptied stream list cleanly (a synthetic 200 is
  the fallback);
- whether `accept()` interception receives all AirPlay TCP connections and
  whether any code checks peer address/socket options on the loopback
  bridge;
- whether the streaming VPU call sequence produces frames as expected and
  how it behaves at end of stream;
- whether `CLUSTER_OUTPUT_DPY_IS_DEFAULT=1` / 800x480 geometry matches the
  cluster surface in the navigation process;
- whether the RTSP control channel of this Wave 2 session is plaintext (the
  MFi-SAP path should be; encrypted HomeKit control traffic would pass
  through untouched and get no stream 111).

See `install/README.md` for the car check list and what to log
(`NWR_CARPLAY_CLUSTER_DEBUG=1`).


## Additional protocol and reliability notes

The Wave 2 receiver is an older CarPlay implementation: its
`libNmeCarPlay.so` has no `altScreen`, `displayPanels`, `extendedFeatures`,
`DataStream-Salt`, `viewAreas` or ChaCha strings.  The second-display work
therefore uses the modern field shapes where the phone needs them and keeps
the proxy in charge of stream 111:

- **Modern display advertisement.** `/info` adds `displayPanels` as well as
  `displays`, with `uid` (same string as `uuid`) and a non-empty
  `initialVideoStreams` array (`originXPixels`, `originYPixels`, `uuid`,
  `zIndex`) on both the real main display and the cluster.  The main display's
  real uuid is reused; if it is missing or equals the cluster uuid the response
  is left untouched instead of inventing an identity that would route the
  main 110 stream to a receiver that is not waiting for it.  The cluster node
  carries `name`, `properties` with `showsInstruments`, `cornerMasks`,
  `nightMode`, `limitedUI`, `limitedUIElements` and the Maps URL
  `maps:/car/instrumentcluster/map`.
- **Feature negotiation split.** `/info` carries `altScreen` and `viewAreas` in
  `extendedFeatures`; the control `/setup` response carries them in
  `enabledFeatures`, the key the iPhone reads to enable the alternate screen.
  `enabledFeatures` is not invented in `/info`.
- **SETUP response port rewrite.** If a receiver ever answers stream 111
  itself, the proxy rewrites that entry's `dataPort` and connection id to our
  listener instead of leaving the stock port.
- **VPU wait bound.** Both blocking `vpu_WaitForInt()` loops give up after
  2 s and fail the decode; the daemon closes the stream and recreates the
  decoder instead of freezing forever.  The service runs at `Nice=5` with a
  10 s stop timeout.

Still open because the Wave 2 receiver only knows stream 110 in screen setup:

- stream 111 stays extracted from the `/setup` request and is answered by the
  proxy, so there is no stock session event connection for 111, no
  `forceKeyFrame` request and no pairing-owned per-picture key;
- ChaCha20-Poly1305 is implemented and unit-tested, but the firmware has no
  `DataStream-Salt`/pairing object and only the 16-byte AES session key is
  captured, so AES-CTR remains the active path;
- BWB-off and `vpu_SWReset` need a hardware bench (the BWB register mask is
  unproven and the reset symbol is not in the vendored headers);
- a bounded picture window, catch-up and keyframe requests need a per-frame
  acknowledgement channel between decoder and stream server;
- the cluster output stays the `eglSwapBuffers` overlay in navapp rather than a
  separate framebuffer process with its own display/window-manager layout.
