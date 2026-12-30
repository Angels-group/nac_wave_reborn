# carplay-cluster-video

A design for putting an iPhone's own CarPlay map picture onto the NAC's
instrument cluster screen — by asking the car's existing, already-paired
CarPlay session for a *second* video stream and drawing it on the cluster
display, instead of capturing or copying whatever happens to be on the
main screen.

This is the other half of putting a phone's own map on the cluster, as open
source. Its sibling component
[`cluster-nav-mirror`](../cluster-nav-mirror/) handles the car's **native**
turn-by-turn widget (the arrow, lanes, distance and ETA the cluster draws
itself over CAN). This component handles the **rendered map image** the
phone produces. Both land on the same physical screen; they are otherwise
independent.

> **As Is - not tested on hardware.** The protocol core is host-tested and the
> three target artifacts build and link for the Wave 2 ARM target, but nothing
> here has run on a head unit or a vehicle. The key-capture scanner, the RTSP
> proxy and the cluster-output discriminator are hypotheses for firmware
> `21.08.87.32`. Read [`docs/DESIGN_NOTES.md`](docs/DESIGN_NOTES.md) before
> using it on a car.

## Status: full pipeline implemented and installed by the feature; NOT YET TESTED ON HARDWARE

Every process-side piece now exists and is built for the Wave 2 ARM target
by `install.sh` when the feature is chosen. Nothing has run on a head unit
or a car yet; `docs/DESIGN_NOTES.md` lists the device-only checks.

- **Protocol core** (`src/carplay/`): stream-111 screen framing, AES-CTR and
  ChaCha20-Poly1305 decryption, per-stream key derivation, SPS/AVCC to
  Annex-B conversion, a bplist reader/writer and the `/info` + `/setup`
  message edits. 371 host checks pass (`tests/protocol_test.c`).
- **Session hook** (`src/session/`, `nwr_carplay_cluster_hook.so`, loaded
  into `oip-pi-dipo.service`): an `accept()` interposer bridges accepted
  connections through a local pair and parses the RTSP control stream. It
  adds the cluster display to `/info` (including `displayPanels`, `uid` and
  `initialVideoStreams` for modern iPhones), strips stream 111 from `/setup`
  before stock sees it, answers it with our own listener, captures the
  16-byte session AES key from the stock key-derivation function (located
  at run time through the `AirPlayStreamKey`/`AirPlayStreamIV` strings, no
  fixed offsets) and decrypts the stream with the protocol core.
- **Decoder daemon** (`src/decoder/decoder_daemon.c`,
  `nwr_carplay_cluster_decoder`): receives Annex-B over a Unix socket, drives
  the stock VPU through the new streaming `vpu_decoder_push()` API and
  publishes NV12 frames on a second Unix socket.
- **Cluster output** (`src/cluster_output/`, `cluster_output.so`, loaded
  into `navapp.service`): an `eglSwapBuffers` interposer that receives those
  NV12 frames in a background thread and draws them over the cluster
  surface with a GLES2 NV12->RGB shader while CarPlay is active.
- **Installer**: `install.sh` builds all three, fetches `libvpu.so.4`,
  `libEGL.so.1` and `libGLESv2.so.2` from the unit for linking, installs the
  systemd unit `nwr-carplay-cluster.service`, the two preload drop-ins and
  the version entry; `apply.sh` removes all of it on uninstall and keeps the
  navigation observer preloaded too when both features are selected.

The runtime data path is:

```
iPhone --stream 111--> session hook (decrypt, Annex-B)
                         |  /tmp/nwr_carplay_cluster.h264
                         v
                    nwr_carplay_cluster_decoder (VPU -> NV12)
                         |  /tmp/nwr_carplay_cluster.frames
                         v
                    cluster_output.so in navapp (eglSwapBuffers overlay)
```

The main screen (stream 110) and the stock CarPlay session are passed
through untouched. The decoder daemon sends an "inactive" message when the
stream disappears, so the cluster returns to stock navigation.

Environment switches for trying it on a car:

| variable | default | meaning |
|---|---|---|
| `NWR_CARPLAY_CLUSTER_DISABLE=1` | unset | keep the session hook loaded but inert |
| `NWR_CARPLAY_CLUSTER_DEBUG=1` | set by the drop-in | log RTSP edits, key capture and stream connection to stderr/journal |
| `CLUSTER_OUTPUT_DISABLE=1` | unset | do not start the overlay receiver thread |
| `CLUSTER_OUTPUT_DPY_IS_DEFAULT=1` | set by the drop-in | treat `eglGetDisplay(EGL_DEFAULT_DISPLAY)` (the i.MX6 fb path) as the cluster |
| `CLUSTER_OUTPUT_W` / `CLUSTER_OUTPUT_H` | 800 / 480 in the drop-in | geometry fallback for identifying the cluster surface |
| `NWR_CARPLAY_H264_SOCKET` / `NWR_CARPLAY_FRAMES_SOCKET` | `/tmp/nwr_carplay_cluster.h264` / `.frames` | Unix socket paths if the defaults collide |

See `../../BUILDING.md` for host tests and ARM build commands, and
`../../install/README.md` for what to look at on the car.

## What is here

| path | what it does |
|---|---|
| `src/carplay/` | the protocol core: SHA-512/HKDF/AES-CTR/ChaCha20-Poly1305, stream key derivation, SPS and AVCC to Annex-B, the screen-111 stream reassembler, a bplist DOM and the `/info` + `/setup` message edits |
| `src/session/` | the `LD_PRELOAD` session hook for `oip-pi-dipo.service`: runtime session-key capture, the RTSP `accept()` proxy, the stream-111 listener and the H.264 Unix link |
| `src/decoder/` | the i.MX6 VPU decoder wrapper with its streaming `vpu_decoder_push()` API, the decoder bench harness and `decoder_daemon.c` |
| `src/cluster_output/` | the `eglSwapBuffers` interposer, the GLES2 NV12 draw and the decoder-socket frame client thread |
| `src/common/nwr_cluster_proto.h` | the two Unix-socket wire formats shared by the three processes |
| `install/nwr-carplay-cluster.service` | the systemd boot unit for the decoder daemon |
| `tests/protocol_test.c` | host-side unit tests for the protocol core (371 checks) |
| `docs/DESIGN_NOTES.md` | the design history, protocol facts, implemented pieces and the checks still needed on a car |
| `VERSION` | the feature's own version, shown in the core page's versions view |

## The two map paths, and why they're separate

Getting a phone's navigation onto the cluster is really two data flows that
happen to share one screen:

| Path | Carried by | Content | Component |
|---|---|---|---|
| 1. Rendered map image | CarPlay second video stream (ALT_SCREEN) | the phone's own map UI, as video | **this component** |
| 2. Native maneuver widget | the car's CAN nav display | arrow, lane guidance, distance, ETA | [`cluster-nav-mirror`](../cluster-nav-mirror/) |

The original cluster-map feature shows both at once. You can build either
on its own; together they match the original behaviour.

## The approach, in one paragraph

Do **not** reimplement CarPlay, and do **not** reimplement Apple's MFi
("Made for iPhone") authentication. The NAC already runs a working,
MFi-authenticated CarPlay session through its stock stack. The plan is to
join that existing session and add one extra video stream to it — the
"alternate screen" stream the CarPlay/AirPlay protocol already defines for
exactly this purpose (a second display) — then decode that stream with the
head unit's own hardware video decoder and draw it on the cluster
framebuffer through the head unit's own window manager. Every heavy,
hard-to-rebuild piece (authentication, the session, the decoder, the
compositor) is reused; only the "ask for a second screen and route its
frames to the cluster" glue is new.

## Why not just copy the main screen?

Because the main screen shows whatever the driver last opened — a phone
call, music, settings — not necessarily the map. Capturing it would put the
*wrong* picture on the cluster most of the time. The second-stream approach
asks the phone specifically for its navigation display, which is the whole
point.

## What makes this plausible

- The CarPlay/AirPlay protocol defines a dedicated stream type for a second
  screen; this isn't a hack bolted onto a single-screen protocol, it's a
  first-class feature of it. Stream types and the second-display handshake
  are part of the public protocol description.
- The head unit already ships a hardware H.264/HEVC decoder (`libvpu.so.4`,
  the NXP i.MX6 VPU) with a documented C API, and a window manager
  (`libWindowManagerLib.so`) with a clean C API that already knows about
  the cluster display as a named client.
- The MFi authentication coprocessor and its driver are already present on
  NAC Wave 2 and already used by the stock CarPlay session — so there is
  nothing to crack, dump, or reimplement there. See the design notes.

## Installing

Choose `carplay-cluster-video` in `./install.sh` (it is on by default) or pass
it with `--features`. Three artifacts and three systemd pieces are installed:

- `/opt/nac_wave/lib/nwr_carplay_cluster_hook.so`, loaded into the process
  that owns the CarPlay session (`oip-pi-dipo.service`) through
  `oip-pi-dipo.service.d/10-nwr-carplay-cluster-video.conf`. It advertises
  the cluster display, answers stream 111 and decrypts it.
- `/opt/nac_wave/bin/nwr_carplay_cluster_decoder`, started at boot by
  `nwr-carplay-cluster.service`, turning the decrypted Annex-B into NV12.
- `/opt/nac_wave/lib/cluster_output.so`, loaded into the navigation process
  (`navapp.service`) through `navapp.service.d/20-nwr-carplay-cluster-video.conf`.
  It receives NV12 frames and draws them on the cluster surface while CarPlay
  is sending stream 111.

The stock unit files and the units' own drop-ins are never touched, and
deselecting the feature removes only our three artifacts, the unit and the two
drop-ins. The feature has no switch on the core page, but its version appears
in the versions view like every other installed feature. The CarPlay service
and the navigation app have to be restarted (a reboot) for the hook and the
overlay to take effect; the decoder daemon is restarted by the installer.

The installation switches the feature on because a feature that has to be
switched on by hand cannot be judged at all. The drop-ins set
`NWR_CARPLAY_CLUSTER_DEBUG=1` so the journal shows every protocol edit and the
key-capture result; removing a line or the whole drop-in switches that part
back off. What to look at when nothing shows up is in `install/README.md`,
under "Trying it on a car".

## What is still unconfirmed on hardware

- **The stock CarPlay library shape.** The key-capture scanner assumes ARM
  PIC code that loads `AirPlayStreamKey`/`AirPlayStreamIV` through GOT-
  relative literal pools and starts the function with a push + non-PC-
  relative second instruction. If the unit's `libNmeCarPlay.so` differs, the
  scanner leaves it untouched and logs that key capture is disabled; stream
  111 then gets a SETUP answer but frames cannot be decrypted.
- **The RTSP proxy assumptions.** The hook treats a connection as RTSP when
  its first bytes are an HTTP method, expects plaintext (not HomeKit-encrypted)
  control messages, and assumes stripping stream 111 and adding it to the
  SETUP answer is enough for the iPhone. It intercepts `accept()` for every
  accepted TCP connection in the CarPlay service and passes non-RTSP traffic
  through byte for byte.
- **The cluster surface discriminator.** `cluster_is_target` still supports
  the default-display, environment-selected display and geometry strategies;
  the drop-in turns on default-display plus 800x480. Which one matches the
  unit's cluster swap can only be confirmed on the car.
- **VPU streaming details.** `vpu_decoder_push()` follows the public i.MX6
  API but has never run; partial access unit behaviour and frame draining at
  stream end may need adjustment once logs from a unit exist.
- **The installer drop-in combination.** When both `cluster-nav-mirror` and
  `carplay-cluster-video` are chosen the video feature's navapp drop-in lists
  both libraries in one `LD_PRELOAD`. That ordering is covered by the host
  apply test, not by a boot on the unit.

## Contributing

The most useful next steps are all car-side checks:

1. Try the feature on a NAC Wave 2 with an iPhone and collect
   `journalctl -u oip-pi-dipo | grep nwr-carplay` and
   `journalctl -u nwr-carplay-cluster`; the log lines in `install/README.md`
   say which step failed.
2. If the runtime key-capture scanner does not find the stock function, add
   the observed library shape and adjust the scanner in
   `src/session/key_capture.c`.
3. If frames arrive at the decoder but the cluster stays stock, settle the
   EGLDisplay discriminator in `src/cluster_output/egl_hook.c` and record the
   confirmed rule in `docs/DESIGN_NOTES.md`.

Keep `docs/DESIGN_NOTES.md` in sync with any protocol or hardware fact that
changes, and keep the public text focused on behaviour and public protocol
facts.

## Provenance

A phone-driven cluster map is not a new idea. This component is written from the
intended behaviour and from open protocol documentation, not by reusing anyone's
binaries. The root `README.md` says where this project stands in relation to the
ones it follows.
