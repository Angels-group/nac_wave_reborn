# Design notes: cluster-nav-mirror

This records what's already implemented in `src/cluster_nav_mirror.cpp`,
what's deliberately different from the project that inspired it, and
what's still open. Read this before extending, porting, or trusting any
specific constant in the code.

## The idea behind this

This component is inspired by [NAC UNCHAINED](https://github.com/Omelnyk55/nac_unchained)
— the idea of mirroring navigation data from the main screen onto the
instrument cluster belongs to that project's author. The implementation
here is written independently, without reusing any of NAC UNCHAINED's own
files: its own code structure, its own naming, its own design choices
wherever the task allows more than one reasonable approach.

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
- **The full `INavExportDisplay` surface** — a trampoline for every public
  method of `CNavExportDisplayProxy` (`setStreetName` … `setLaneGuidance`,
  `setJunctionView*`, `setSpeed*`, `init`, `send`, `settingUpdated`: 34 in
  all), so nothing the navigation logic calls is silently missed. Each name
  was confirmed present in the target library; the trampolines never touch a
  field, they record the arguments and forward the call unchanged.

## The iAP2 Route Guidance decoder (`src/iap2_route_guidance.*`)

A phone running CarPlay with a navigation app sends its turn-by-turn data
over the iAP2 "Route Guidance" control messages. The decoder turns those
messages into a small state model and then into a flat description of what
the cluster's maneuver widget should show.

- **Protocol.** Control message `0x40 0x40 | length | id | params`; each
  parameter `length | id | data`, all big-endian, each length counting its
  own header. Messages handled: `0x5201` RouteGuidanceUpdate (route-wide
  state and the current-maneuver index list), `0x5202`
  RouteGuidanceManeuverUpdate (one maneuver, keyed by index) and `0x5204`
  LaneGuidanceInformation (lanes at one junction, keyed by index).
- **Strict and atomic.** A structural error (bad framing, a length that
  overruns the buffer or underruns its header, a wrong-width field, a
  maneuver or lane group with no index) fails the whole message, and
  `FeedMessage()` then merges nothing — a malformed message can never leave
  the model half-updated. Unknown parameter ids are skipped on purpose, so
  a newer phone firmware that adds fields still works.
- **In-memory only.** The decoder allocates nothing and never writes to
  disk (see "NAND safety"); it is fed whole messages and keeps a fixed-
  size model plus fixed-size maneuver/lane stores.
- **Both directions.** `BuildStartRouteGuidanceUpdates()` builds the
  `0x5200` request that asks the phone to start streaming (byte-for-byte
  the documented subscription), and `Iap2ControlAssembler` reassembles
  complete control messages out of a raw byte stream — so a hook can feed
  either whole messages (`cluster_nav_mirror_submit_iap2()`) or raw bytes
  (`cluster_nav_mirror_feed_iap2_bytes()`).

### Maneuver → pictogram mapping

The cluster widget natively draws a small, fixed set of maneuver icons:
straight, slight/fork left & right, full turn left & right, U-turn left &
right, roundabout, and the destination flag. The stock navigation logic
already translates its own maneuver kinds into exactly these pictograms.
The decoder's `CarPlayManeuverToPictogram()` maps the phone's maneuver type
(the iAP2 `ManeuverType`, 0..53, Apple's full enumeration) onto the same
set, following that taxonomy, so the phone and the car's own navigation use
the same icons for the same maneuver. The complete mapping:

| iAP2 maneuver types | Widget pictogram |
|---|---|
| 1 Left, 20 LeftAtEnd, 47 SharpLeft | full turn left |
| 2 Right, 21 RightAtEnd, 48 SharpRight | full turn right |
| 0 NoTurn, 3 Straight, 5 FollowRoad, 11 StartRoute | straight |
| 9 OnRamp, 15/16/17 ferries, 51 ChangeHighway | straight (no dedicated icon) |
| 4 UTurn, 18 StartRouteWithUTurn, 26 UTurnWhenPossible | U-turn, side from the traffic side |
| 6/7 roundabout enter/exit, 19 UTurnAtRoundabout, 28..46 RoundaboutExit(1..19) | roundabout |
| 8 OffRamp | slight left/right by the traffic side |
| 13 KeepLeft, 22 OffRampLeft, 49 SlightLeft, 52 ChangeHighwayLeft | slight/fork left |
| 14 KeepRight, 23 OffRampRight, 50 SlightRight, 53 ChangeHighwayRight | slight/fork right |
| 10/12/24/25/27 arrive (end, plain, left, right, end-of-directions) | destination flag |
| anything unnamed | straight |

Two of these depend on the maneuver's `drivingSide` (0 traffic keeps right,
1 left): a U-turn goes over the left where traffic keeps right, and a
side-agnostic off-ramp joins the side traffic keeps to. When the phone does
not send a side, right-hand traffic is assumed.

Two further protocol behaviours are handled deliberately:

- **The current-maneuver list is authoritative.** The phone names the
  maneuvers to show now (`0x5201` parameter 13). If it has sent that list
  and it is empty, the widget shows nothing — the decoder never falls
  through to a later, prefetched maneuver. Only if the phone has never sent
  the list at all does the decoder fall back to the lowest known index.
- **Arrival is shown as the destination flag**, even if the phone still
  lists a maneuver, and "route present" excludes the phone's loading,
  locating and arrived states so a route with no maneuver to show produces
  no update.

The mapping is covered by host-side unit tests, together with the framing,
the all-or-nothing merge, the lane groups, the `0x5200` builder and the
control-message assembler.

### Lane guidance → cluster lane types

The cluster's lane strip is driven by `setLaneGuidance`, whose argument is a
`QVector` of the widget's own lane-type values, one per lane, left to right
(the widget centres them in its eight slots itself). The phone's lanes carry
a position, a status (2 = recommended) and direction angles in degrees
(0 = straight ahead, negative = left). The decoder turns each lane into one
widget lane type:

- direction from the lane's highlight angle when present, else its first
  direction angle: near 0 → straight, a significant side angle → exit to
  that side, near ±180 → U-turn;
- the lane's recommended flag from status 2.

The widget lane-type values come from composing two tables in the stock
library: the widget lane type → CAN lane code map, and the navigation
logic's lane direction → CAN lane code table. Those CAN lane codes are
independently documented by open PSA/NAC CAN work: for the lane to take,
6 straight, 7 left, 8 right, 9 U-turn right, 10 U-turn left; for the other
lanes, 11 straight, 12 left, 13 right, 14 U-turn left, 15 U-turn right; and
1 means "no lane". Composing the two gives:

| lane direction | other | recommended |
|---|---|---|
| straight | 1 | 2 |
| exit left | 3 | 4 |
| exit right | 5 | 6 |
| U-turn right | 7 | 10 |
| U-turn left | 9 | 8 |
| (none) | 0 | |

The two U-turn rows are the least certain part of the table (the same caveat
the CAN work records); every other row agrees across the two stock tables
and the stock lane image table that names the directions.

The lane logic is covered by host-side unit tests (classification, ordering
by position, capacity).

### Protocol cross-checks

The message layout, the per-parameter field widths and the full 0..53
maneuver numbering are Apple's iAP2 Route Guidance protocol. They were
checked against the public iAP2 route-guidance documentation and against
the field tables independent, openly documented CarPlay receivers publish,
which agree field for field.

The instrument-cluster side is cross-checked the same way: the cluster's
own pictogram numbers (0 straight, 1/2 fork left/right, 3/4 U-turn
left/right, 5 roundabout, 6/7 turn left/right, 24 destination flag, …), its
distance units (metres) and its lane codes (…, 6-10 for the lane to take,
11-15 for the others, 1 for no lane) agree with the values open PSA/NAC CAN
work documents for the same signals. This decoder is written from those
protocol facts, not derived from any other project's source.

## Applying a maneuver to the widget (the track 1b output half)

`cluster_nav_mirror_submit_iap2()` merges an incoming message into the
decoder; the 300 ms timer then derives a `WidgetUpdate` and, **only when
`CLUSTER_NAV_MIRROR_APPLY=1` is set**, calls the real display-proxy setters
through `dlsym(RTLD_NEXT, …)` so the phone's maneuver lights up the native
widget. With apply off (the default) the component only observes, so a
plain `LD_PRELOAD` can never change what the cluster shows.

Only setters whose meaning is fully pinned down are called, all with the
same usage status the stock guidance logic uses while guidance is active:

- `setInstructionPictogram(pictogram, 1)` and
  `setInstructionDistance(metres, 1)`;
- `setDistanceToDestination(metres)`;
- `setStreetName(&QString)` — the string is built by the target's own
  `QString::fromUtf8` and released right after, so no Qt layout assumption
  is baked into this code;
- `setArrivalTime(&QTime)` — a QTime is a single 32-bit millisecond-of-day
  word, computed here directly with no Qt call: from the phone's absolute
  ETA plus the destination's time-zone offset (`0x5201` parameter 21), or,
  when only the time remaining is known, from "now + remaining".
- `setNavigationStatus(0)` — the guidance line appears only once the widget's
  status says guidance is running; the stock EStatus→signal map turns
  EStatus 0 into the "active" value.
- `send()`, to push the batch.
- **Lane guidance** — `setLaneGuidance(&QVector<ELaneGuidanceType>)` and
  `setLaneGuidanceVisibility(0)`. The vector is built by hand from the table
  in the section above: Qt5's `QVector<T>` is a single pointer to an
  implicitly-shared header, so a header is allocated, filled and released
  around the call. Lane guidance sits behind its own switch,
  `CLUSTER_NAV_MIRROR_APPLY_LANES=1`, because its direction mapping carries
  the one inferred link described above.

Deliberately **not** applied yet, because the stock semantics aren't pinned
down well enough to trust:

- **Driving side** (`EDrivingSide`) — its value polarity versus the phone's
  is not confirmed (the maneuver *icon* already uses the side where it
  matters).
- **Detailed-instruction and junction-view** setters — not needed for the
  simple maneuver widget.

Everything above is written from the intended behaviour and the open iAP2
protocol; none of it has run on a real NAC yet, and the apply path in
particular is untested on hardware.


## Deliberate differences from the project that inspired this

- **Linking GLib directly instead of resolving it lazily at runtime.** The
  NAC's navigation process always pulls in GLib through Qt/DBus, so the
  defensive "what if GLib isn't there" path isn't needed here — a direct
  link is simpler to read and to verify.
- **Sizing the table for all 20 methods from the start**, rather than only
  the ones currently implemented — this makes it easier to add more
  trampolines later without changing the data structure again.

## What's left to do

- **Applying a maneuver to the widget is implemented but off by default**
  (see the track 1b section above). The remaining apply-path gaps are lane
  guidance (needs the stock lane-type enum), driving side and navigation
  status. The scalar setters (pictogram, instruction distance, distance to
  destination, street name, arrival time) and `send()` are wired up.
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

The iAP2 path uses a second entry point, which takes one whole control
message exactly as it came off the wire and merges it into the decoder:

```c
void cluster_nav_mirror_submit_iap2(const uint8_t *data, size_t len);
```

It is allocation-free, thread-safe (an internal mutex guards the model) and
changes nothing on malformed input. The 300 ms timer reads the model and,
when apply is enabled, pushes the update to the widget. A hook that gets
raw bytes rather than whole messages calls instead:

```c
void cluster_nav_mirror_feed_iap2_bytes(const uint8_t *data, size_t len);
```

which reassembles complete control messages from the stream and forwards
each one to `cluster_nav_mirror_submit_iap2()`.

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
