# cluster-nav-mirror

An `LD_PRELOAD` observer for the NAC's navigation app: it watches every
turn-by-turn update the navigation logic sends towards the instrument
cluster's native CAN display, and keeps a live copy of that data for a
second consumer — without touching the cluster's own picture or the
main-screen navigation in any way.

This is one building block towards recreating the idea behind
NAC UNCHAINED's cluster-map feature (mirroring a phone's own Android
Auto / CarPlay map onto the instrument cluster), **as open source**,
rather than a prebuilt binary tied to one exact firmware build.

Getting a rooted NAC to try any of this on in the first place is itself
thanks to [open-my-nac](https://github.com/ludwig-v/open-my-nac) — see
the root `README.md`'s "Credits" section.

## Status: core implemented, NOT YET TESTED ON HARDWARE

- The observer core (construction, lazy real-method resolution, the
  pending-change table, the 300 ms flush timer, the filtered diagnostics
  channel) is fully implemented and **compiles and links cleanly** for the
  real target (see "Verified so far" below).
- The in-memory second-source API (`cluster_nav_mirror_submit_maneuver`)
  stores a maneuver for the timer to pick up, and a second entry point
  (`cluster_nav_mirror_submit_iap2`) takes whole iAP2 Route Guidance
  control messages straight from a phone.
- **The iAP2 Route Guidance decoder** (`src/iap2_route_guidance.{h,cpp}`)
  is a strict, allocation-free parser for the phone's RouteGuidance
  messages (0x5201 / 0x5202 / 0x5204) with host-side unit tests
  (`tests/`). It also maps each phone maneuver type onto the cluster
  widget's own pictogram.
- **Applying a decoded maneuver to the widget is implemented, but OFF by
  default.** Set `CLUSTER_NAV_MIRROR_APPLY=1` to let phone maneuvers drive
  the native widget through the real display-proxy setters; without it a
  plain `LD_PRELOAD` only observes and never changes what the cluster
  shows. See `docs/DESIGN_NOTES.md`.
- **NAND-safe:** no control file and no log file — maneuvers come in
  through the in-memory API, diagnostics go to stderr / an opt-in localhost
  UDP socket. Wave 2's NAND must not take runtime writes.
- **The whole `INavExportDisplay` setter surface is intercepted** — 34
  methods, so nothing the navigation logic calls is silently missed.
- **Lane guidance** is decoded and, behind its own switch
  (`CLUSTER_NAV_MIRROR_APPLY_LANES=1`), applied to the cluster's lane strip
  through `setLaneGuidance`; see `docs/DESIGN_NOTES.md` for the one
  least-certain step (the U-turn rows) in its direction mapping.
- Nothing here has run on an actual NAC yet. Everything above is written
  from the intended behaviour, not confirmed by observed runtime
  behaviour.

Read `docs/DESIGN_NOTES.md` before trusting, extending, or porting any
specific constant or code path in `src/`.

## Why this exists

The idea of mirroring navigation onto the instrument cluster belongs to
[NAC UNCHAINED](https://github.com/Omelnyk55/nac_unchained) — it was the
first to show this is possible on this platform at all. But its
implementation is pinned to one exact firmware build: its author checks
an MD5 of the exact library it patches into and refuses to run on
anything else, a sensible safeguard for a binary nobody else can rebuild.

We compared the method names this component depends on across NAC Wave 2
(21.08.87.32) and NAC Wave 4 (44.07.33.32) firmware and found them
identical — same class, same interface, same method signatures — even
though the underlying libraries differ. That's a good sign that porting
across firmware versions is realistic in principle, but only if the code
doing the interception can be rebuilt and checked against each target
firmware's own symbols, rather than trusted blind through one binary's
MD5.

## Verified so far (on a development machine, not on a NAC)

```sh
# Confirmed: compiles clean, links against the real ARM libglib-2.0.so
# pulled from an actual NAC Wave 2 root filesystem, requires no newer than
# GLIBC_2.4 (NAC Wave 2 ships GLIBC 2.11.1), and exports exactly the
# method names the navigation process's dynamic linker needs to find.
zig c++ -target arm-linux-gnueabihf.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
  -I<path-to-glib-headers> \
  -L<dir-with-the-libglib-2.0.so-symlink> -lglib-2.0 \
  -o cluster_nav_mirror.so src/cluster_nav_mirror.cpp src/iap2_route_guidance.cpp
```

The iAP2 decoder is plain C++ with no dependencies, so it is also built and
exercised on the development machine by the host tests:

```sh
c++ -std=c++17 -Wall -Wextra -O2 \
  src/iap2_route_guidance.cpp tests/iap2_route_guidance_test.cpp \
  -o /tmp/iap2_rg_test && /tmp/iap2_rg_test
```
The full, reproducible build command (including how to make the
`libglib-2.0.so` symlink from a real NAC root filesystem, since the build
needs the target's own glib, not the host's) is in `../BUILDING.md`.

## What's not done

- No transport to an actual second screen. `g_sink` in `Flush()` is a hook
  point for a future component (video encoding plus a USB/network link to
  a cluster display), not an implementation.
- No CarPlay *transport* yet: the iAP2 Route Guidance message format is
  decoded (see above), but the hook that taps those messages out of the
  head unit's iAP2 stack, and the video side (a CarPlay stream plus a
  hardware decoder), are separate larger pieces not started here.
- Lane guidance's direction semantics are cross-checked against open
  PSA/NAC CAN work except for the two U-turn rows, which that work also
  records as its least-certain part (see `docs/DESIGN_NOTES.md`); lane
  application therefore stays behind `CLUSTER_NAV_MIRROR_APPLY_LANES=1`
  until confirmed on hardware.
- No install/uninstall scripts, systemd units, or `LD_PRELOAD` wiring.
  This repository holds only the library's source code so far; deploying
  it onto a NAC (the shared preload list, the systemd unit) is a separate
  piece, not written yet.
- No testing on real hardware of any kind.

## Contributing

The most useful next steps, roughly in order of value:
1. Wire the iAP2 Route Guidance source hook: find where the head unit's
   iAP2 stack delivers 0x5201 / 0x5202 / 0x5204, and call
   `cluster_nav_mirror_submit_iap2()` from there. The decoder itself is
   already written and unit-tested.
2. Confirm the lane-guidance direction mapping on real hardware (it rests
   on one inferred step in the stock tables), then make lane application
   part of the normal apply path.
3. Build and test on real NAC hardware — first without
   `CLUSTER_NAV_MIRROR_APPLY` (observation only), then with it set — and
   report back what broke.

Please scope one PR to one of the above, and keep `docs/DESIGN_NOTES.md`
in sync with the code — explaining *why* a particular behaviour was chosen
is more useful here than just "fixed the nav observer".
