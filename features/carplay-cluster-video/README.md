# carplay-cluster-video

A design for putting an iPhone's own CarPlay map picture onto the NAC's
instrument cluster screen — by asking the car's existing, already-paired
CarPlay session for a *second* video stream and drawing it on the cluster
display, instead of capturing or copying whatever happens to be on the
main screen.

This is the other half of recreating the idea behind NAC UNCHAINED's
"AA Proxy Cluster Map" as open source. Its sibling component
[`cluster-nav-mirror`](../cluster-nav-mirror/) handles the car's **native**
turn-by-turn widget (the arrow, lanes, distance and ETA the cluster draws
itself over CAN). This component handles the **rendered map image** the
phone produces. Both land on the same physical screen; they are otherwise
independent.

## Status: DESIGN written; decoder tail implemented (not run on hardware)

The overall feature is still mostly a plan. One concrete piece is now
implemented: the **video decoder** under `src/decoder/`, a wrapper around
the head unit's own hardware decoder (`libvpu.so.4`) that turns an H.264
Annex-B stream into NV12 frames, plus a small bench harness that decodes a
`.h264` file to a `.nv12` file.

- The decoder **compiles and links cleanly** for the real ARM target
  against the firmware's own `libvpu.so.4`, using only `libvpu.so.4` and a
  `GLIBC_2.4`-era libc (well within Wave 2's GLIBC 2.11.1). See
  `../../BUILDING.md` for the exact command.
- It has **not run on hardware**. The call sequence is written from the
  public i.MX VPU API, not confirmed against a live VPU.
- Everything else below (the CarPlay session, stream 111, the key, the
  display path) is still design only — no code.

`docs/DESIGN_NOTES.md` has the detail and the honest unknowns. Read it
before assuming any of this will work. The single biggest open question —
whether a paired iPhone will accept a request for a second display at all —
is answered "yes" only *by inference* from the original project working on
NAC Wave 4; it has not been reproduced from source here.

## The two map paths, and why they're separate

Getting a phone's navigation onto the cluster is really two data flows that
happen to share one screen:

| Path | Carried by | Content | Component |
|---|---|---|---|
| 1. Rendered map image | CarPlay second video stream (ALT_SCREEN) | the phone's own map UI, as video | **this component** |
| 2. Native maneuver widget | the car's CAN nav display | arrow, lane guidance, distance, ETA | [`cluster-nav-mirror`](../cluster-nav-mirror/) |

The original "AA Proxy Cluster Map" feature shows both at once. You can
build either on its own; together they match the original behaviour.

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
  are documented in the open-source
  [`steelbrain/carplay`](https://github.com/rhysd/carplay) protocol work
  referenced in the design notes.
- The head unit already ships a hardware H.264/HEVC decoder (`libvpu.so.4`,
  the NXP i.MX6 VPU) with a documented C API, and a window manager
  (`libWindowManagerLib.so`) with a clean C API that already knows about
  the cluster display as a named client.
- The MFi authentication coprocessor and its driver are already present on
  NAC Wave 2 and already used by the stock CarPlay session — so there is
  nothing to crack, dump, or reimplement there. See the design notes.

## What is genuinely unsolved

- Joining the stock session vs. standing up our own. Reusing the stock
  MFi-authenticated session is the attractive path, but *how* a second
  component attaches to it (shared socket, an added stream on the existing
  link, or sitting in-process) is not settled.
- Where the second stream's decryption keys come from, given the session is
  owned by stock code.
- Whether the phone, once asked, actually sends a distinct navigation view
  on the second stream, or just a duplicate of the main screen.

These are design notes, not a working feature. See `docs/DESIGN_NOTES.md`.

## Relationship to the original project

The idea of a phone-driven cluster map belongs to
[NAC UNCHAINED](https://github.com/Omelnyk55/nac_unchained). This component
is written from the intended behaviour and from open protocol
documentation, not by reusing that project's binaries. See the root
`README.md`'s "Credits" and "Relationship to NAC UNCHAINED" sections.
