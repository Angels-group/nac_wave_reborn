# cluster-nav-mirror

An `LD_PRELOAD` observer for the NAC's navigation app: it watches every
turn-by-turn update the navigation logic sends towards the instrument
cluster's native CAN display, and keeps a live copy of that data for a
second consumer — without touching the cluster's own picture or the
main-screen navigation in any way.

This is one building block towards recreating the idea behind
NAC UNCHAINED's "AA Proxy Cluster Map" (mirroring a phone's own Android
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
  stores a maneuver in memory for the timer to pick up. Applying it to the
  widget's real setters is the next step. See `docs/DESIGN_NOTES.md`.
- **NAND-safe:** no control file and no log file — maneuvers come in
  through the in-memory API, diagnostics go to stderr / an opt-in localhost
  UDP socket. Wave 2's NAND must not take runtime writes.
- Only 9 of `INavExportDisplay`'s ~20 setter methods have a trampoline.
  The other ~12 are named in the notes but not wired up.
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
# GLIBC_2.10 (NAC Wave 2 ships GLIBC 2.11.1), and exports exactly the
# method names the navigation process's dynamic linker needs to find.
zig c++ -target arm-linux-gnueabihf.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
  -I<path-to-glib-headers> \
  -L<dir-with-the-libglib-2.0.so-symlink> -lglib-2.0 \
  -o cluster_nav_mirror.so src/cluster_nav_mirror.cpp
```
The full, reproducible build command (including how to make the
`libglib-2.0.so` symlink from a real NAC root filesystem, since the build
needs the target's own glib, not the host's) is in `../BUILDING.md`.

## What's not done

- No transport to an actual second screen. `g_sink` in `Flush()` is a hook
  point for a future component (video encoding plus a USB/network link to
  a cluster display), not an implementation.
- No CarPlay side — that's a separate, much larger pair of components (a
  video codec and an iAP2/Bonjour-based link), not started here.
- No install/uninstall scripts, systemd units, or `LD_PRELOAD` wiring.
  This repository holds only the library's source code so far; deploying
  it onto a NAC (the shared preload list, the systemd unit) is a separate
  piece, not written yet.
- No testing on real hardware of any kind.

## Contributing

The most useful next steps, roughly in order of value:
1. Apply a submitted maneuver to the widget's real setters (the second
   source lighting up the native widget) — see `docs/DESIGN_NOTES.md`.
2. Add trampolines for the remaining ~12 `INavExportDisplay` methods,
   after confirming each one's name exists in your target firmware.
3. Add trampolines for the remaining ~12 `INavExportDisplay` methods,
   after confirming each one's name actually exists in your target
   firmware (don't assume it — check, the same way the 8 implemented ones
   were checked).
4. Build and test on real NAC hardware; report back what broke.

Please scope one PR to one of the above, and keep `docs/DESIGN_NOTES.md`
in sync with the code — explaining *why* a particular behaviour was chosen
is more useful here than just "fixed the nav observer".
