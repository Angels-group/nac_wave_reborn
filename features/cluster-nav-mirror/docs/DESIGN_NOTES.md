# Design notes: cluster-nav-mirror

This records what's already implemented in `src/cluster_nav_mirror.cpp`,
what's deliberately different from the project that inspired it, and
what's still open. Read this before extending, porting, or trusting any
specific constant in the code.

## The idea behind this

This component is inspired by [NAC UNCHAINED](https://github.com/Omelnyk55/nac_unchained)
(feature 06, "AA Proxy Cluster Map") — the idea of mirroring navigation
data from the main screen onto the instrument cluster belongs to that
project's author. The implementation here is written independently,
without reusing any of NAC UNCHAINED's own files: its own code structure,
its own naming, its own design choices wherever the task allows more than
one reasonable approach.

The mechanism everything is built on is intercepting the methods of a
proprietary class, `CNavExportDisplayProxy`, via `LD_PRELOAD`: this
component provides its own versions of the same-named methods, which the
dynamic linker finds before the stock ones; each version looks up the real
implementation once via `dlsym` and always calls through to it — so the
native cluster picture and the main-screen navigation keep working exactly
as before, while we gain access to the same data the cluster sees.

## What's implemented

- **The observer core**: the proxy class, its constructor with a guard
  against double construction, a 20-slot table of pending changes, and a
  filtered diagnostics channel (stderr + opt-in localhost UDP socket, never
  a file — see "NAND safety" below).
- **The flush timer**: a repeating 300 ms GLib timer that flushes observed
  changes to the sink and picks up any maneuver submitted in memory via
  `cluster_nav_mirror_submit_maneuver()`.
- **8 trampolines** for methods of the `INavExportDisplay` interface —
  `setNavigationStatus`, `setNavigationCalculatingStatus`,
  `setLocationIsMapped`, `setInstructionPictogram`, `setInstructionDistance`,
  `setDetailedInstructionVisibility`, `setDetailedInstructionPictogram`,
  `setDetailedInstructionDistance`, `setDetailedInstructionBargraphSegments`.
  Each was confirmed present under the same name in both firmware builds
  checked so far — NAC Wave 2 (21.08.87.32) and NAC Wave 4 (44.07.33.32).

## Deliberate differences from the project that inspired this

- **Linking GLib directly instead of resolving it lazily at runtime.** The
  NAC's navigation process always pulls in GLib through Qt/DBus, so the
  defensive "what if GLib isn't there" path isn't needed here — a direct
  link is simpler to read and to verify.
- **Sizing the table for all 20 methods from the start**, rather than only
  the ones currently implemented — this makes it easier to add more
  trampolines later without changing the data structure again.

## What's left to do

- **Applying a submitted maneuver to the widget.** `cluster_nav_mirror_submit_maneuver()`
  now stores a maneuver in memory and the 300 ms timer sees it, but the
  step that calls the real `CNavExportDisplayProxy` setters with those
  values (to light up the native widget from a second source) is the next
  piece — currently the timer only diagnoses the submitted maneuver.
- **12 of the 20 `INavExportDisplay` methods aren't intercepted yet** —
  `setSpeedLimit`, `setLaneGuidance`, `setArrivalTime`, `setStreetName`,
  `setDistanceToDestination`, `setArrivalFlagIcon`, `setArrivalTimeIcon`,
  `setLaneGuidanceVisibility`, `setDetailedInstructionStreetName`,
  `setDetailedInstructionDynamicPictogram`, `send`, and others. Until
  they're added, the navigation app may call any of them and the observer
  simply won't see it — no crash, just missing data. Before relying on any
  of these in a new feature, confirm the symbol actually exists in your
  target firmware first (see `../../BUILDING.md`) rather than assuming it.
- **Startup behaviour when mirroring isn't active yet.** The logic that
  should reset every value to "show nothing" on first start isn't fully
  implemented — only flagged as a TODO in the code.
- **Exit-name localisation for roundabouts** — an optional piece (reading
  translation files from `/usr/share/ovip/Nav/adr/values-<lang>/strings.xml`,
  with its own lightweight XML parsing). Not part of the current scope.
- **The actual transport to a physical cluster screen.** This file only
  observes the navigation app and caches the data; `Flush()` calls an
  external callback (`g_sink`), but what to actually do with that data —
  encode video, send it over USB, draw it on screen — is a separate, much
  larger task not touched here.
- **Testing on real hardware.** Nothing above has run on an actual NAC yet
  — everything is written from the intended behaviour and checked only for
  compiling and linking against the real target (see `../../BUILDING.md`).

## NAND safety and diagnostics (hardware-critical)

Wave 2's NAND chip is fragile and must not take frequent runtime writes, so
this component writes NOTHING to disk at runtime:

- **No control file.** The project that inspired this uses a control file
  (`/tmp/nacu06-turns`) to feed maneuvers in. We deliberately do NOT: a
  maneuver source (e.g. a CarPlay iAP2 route-guidance parser) calls
  `cluster_nav_mirror_submit_maneuver(...)` instead, which writes straight
  into an in-memory `ManeuverState` and bumps a generation counter the
  300 ms timer reads. Nothing is persisted.
- **No log file.** Diagnostics go to `stderr` always, and additionally to a
  localhost UDP socket when `CLUSTER_NAV_MIRROR_DIAG_PORT` is set in the
  environment — attach over SSH with `nc -lu <port>`. Off by default (no
  socket opened), so there is no cost and no writes when you aren't
  listening.
- **A deliberate diagnostics filter**, so there's no haystack to grep:
  three levels `ERR` / `STATE` / `DATA`, with `CLUSTER_NAV_MIRROR_DIAG_LEVEL`
  selecting the threshold (default `ERR`+`STATE`; `DATA` — the hot per-field
  path — is suppressed). Every line is tagged `[CLM] <LEVEL>`. The normal
  stream is therefore just errors and state changes (maneuver updates,
  timer attach), one line each. The submit path logs one `STATE` line per
  maneuver generation, not per field and not per tick.

## The in-memory second-source API

```c
void cluster_nav_mirror_submit_maneuver(
    uint32_t instruction_pictogram, uint32_t instruction_distance,
    uint32_t detailed_pictogram,    uint32_t detailed_distance,
    uint32_t lane_guidance,         uint32_t arrival_time,
    uint32_t distance_to_destination, const char *street_name);
```
Thread-safe (publishes via a release/acquire generation counter), so a
parser thread can call it while the nav event loop reads it. The field set
mirrors the widget setters we forward; it will grow as more setters and the
apply step land.

## Checking compatibility before porting to another firmware

Before relying on a trampoline for a given method on a new firmware,
confirm the same-named symbol actually exists in it:

```sh
python3 -c "
from elftools.elf.elffile import ELFFile
with open('libNavigationAppLogicLib.so.1.0.0', 'rb') as f:
    elf = ELFFile(f)
    names = {s.name for s in elf.get_section_by_name('.dynsym').iter_symbols() if s.name}
    print('_ZN22CNavExportDisplayProxy19setNavigationStatusEN17INavExportDisplay7EStatusE' in names)
"
```
(Needs `pyelftools`: `pip install pyelftools`.) If the symbol isn't there,
adding a trampoline for it on that firmware won't do anything — the linker
will simply never find it.
