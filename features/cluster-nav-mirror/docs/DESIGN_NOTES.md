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
  throttled logger (300 unfiltered lines, then only lines tagged "error"
  or "status" get through).
- **The flush timer**: a repeating 300 ms GLib timer that reads the
  control file and, when a new command sequence shows up, triggers a
  flush of the pending changes.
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

- **Parsing the plain-text control commands** (`ParseCommand`). Right now
  the timer callback reads the control file and splits it into lines by
  sequence header, but doesn't parse the command itself yet — that's a
  deliberate stub. This needs a command vocabulary (method name + argument
  type and range) and a parser built against it.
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
  should reset every value to "show nothing" on first start (if the mode
  file doesn't exist yet, or says mirroring is off) isn't fully implemented
  — only flagged as a TODO in the code.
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
