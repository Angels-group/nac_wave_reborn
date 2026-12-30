# Design notes: cluster-nav-mirror

This records what's already implemented in `src/cluster_nav_mirror.cpp`,
what's deliberately different from the project that inspired it, and
what's still open. Read this before extending, porting, or trusting any
specific constant in the code.

## The idea behind this

This component is written from the idea of mirroring navigation data from the
main screen onto the instrument cluster, independently: no files of any existing
implementation are reused, and it has its own code structure, its own naming and
its own design choices wherever the task allows more than one reasonable
approach.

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
- **The input half** (`src/iap2_link.*`, `src/iap2_tap.cpp`,
  `src/iap2_peer.h`): the link layer, the identification declaration, the
  subscription, the outgoing rewriter and the library that watches the
  accessory session's USB link — see the link-layer section below.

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
  `0x5200` request that asks the phone to start streaming: the component
  identifier and four empty request flags, each enabling one field the phone
  then sends — 1 the source app's name, 2 whether the source supports route
  guidance, 3 that the head unit shows exit information (`0x5202`
  parameter 13), and 4 that it wants the destination time-zone offset
  (`0x5201` parameter 21), which is what the ETA is folded with. And
  `Iap2ControlAssembler` reassembles complete control messages out of a raw
  byte stream — so a hook can feed either whole messages
  (`cluster_nav_mirror_submit_iap2()`) or raw bytes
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

A few more fields are carried through to the widget update, because the stock
maneuver widget can use them:

- **Roundabout exit number.** The phone encodes "take the Nth exit" as
  maneuver type 27 + N (28..46), so the decoder derives a 1..19 exit number
  from the type and passes it on.
- **Junction geometry** (`0x5202` parameters 10 and 11): the angles of the
  roads meeting at the maneuver, and the angle of the road it exits on. The
  phone sends them only when it has something to draw; an entry element is
  implied at 180 degrees, positive angles to the right.
- **The highway exit string** (`0x5202` parameter 13), sent only when the
  head unit asks for it in `0x5200`, and **the maneuver's own description**
  (`0x5202` parameter 2).

The fields the decoder deliberately ignores — the pre-formatted distance
strings and their units, the total maneuver and lane counts, the
"visible in app" flag, the source name, and the electric-vehicle charge
parameters — are skipped by id, so they neither break parsing nor appear in
the model.

The mapping is covered by host-side unit tests, together with the framing,
the all-or-nothing merge, the lane groups, the roundabout exits, the junction
geometry, the `0x5200` builder and the control-message assembler.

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

## The iAP2 link layer, and the tap that owns it (`src/iap2_link.*`, `src/iap2_tap.cpp`)

Everything above is about what to *do* with the phone's guidance. Getting it
at all is the other half, and on this firmware it is the harder one.

### Where the phone's guidance can be seen

The accessory session — the USB link to the phone — is not owned by the
navigation application. It is owned by `ipod-player`, started by the
multimedia service (`mms.service`), which is the process that

- claims the phone's HID interface and talks to it through libusb's
  interrupt endpoint (the unit's own udev rule unbinds `usbhid` so that it
  can),
- runs the iAP2 implementation, `libiap.so` ("Conti IAP2"), including
  identification, the authentication coprocessor and the 0xFF 0x5A link
  layer, and
- is the only process in the whole root filesystem that links `libiap.so`.

Two consequences follow, and they shape everything below.

1. **Nothing in the stock firmware asks for Route Guidance.** The iAP2
   Route Guidance messages are 0x5200–0x5204; `libiap.so` contains no
   reference to 0x5201–0x5204 at all, so even if the phone sent guidance,
   the stock stack would ignore it. (The Cinemo SDK in the other CarPlay
   process, `libNmeSDK.so`, does export a route-guidance API — but nothing
   in this firmware calls it, so it is dormant here.) The feature therefore
   has to subscribe itself, from inside the session.
2. **The two halves cannot live in one process.** Only `ipod-player` can see
   the phone; only the navigation application can drive the cluster widget.

### The link layer

What an observer of that endpoint sees is not control messages but link
packets: 0xFF 0x5A frames — documented in `src/iap2_link.h` — with a header
checksum and a payload checksum, a control byte (SYN / ACK / EAK / RST), a
sequence number and a session id. One of the link's sessions carries the
control stream, and the SYN packet names it. `Iap2LinkMonitor` reassembles
the frames out of the byte stream, validates both checksums, drops a packet
that fails them, notices a sequence gap (which means the message in flight
lost bytes, so the partial message is dropped rather than spliced into the
next one), and hands the control session's payload bytes up.
`Iap2ControlAssembler`, from the decoder module, then turns those bytes into
whole messages.

The framing is not guessed: it is the same shape the open projects that
already read iAP2 Route Guidance off a real car see, and the tests drive
synthetic streams through every path above — byte by byte, split across
transfers, with junk around them, with a broken checksum, and with sequence
gaps.

### Asking the phone for guidance

Two outgoing messages are needed, and both are in the specification
(`IdentificationInformation` 0x1D01 and `StartRouteGuidanceUpdates` 0x5200):

- **The declaration.** A Route Guidance display component has to be declared
  before the phone will address guidance to it. Parameter 30 of the
  identification is a `RouteGuidanceDisplayComponent` group — identifier,
  name, the four text lengths, the maneuver-storage capacity, the
  lane-guidance text length and its storage capacity — and parameters 6 and
  7, the messages this accessory sends and expects, have to name 0x5200 and
  0x5203 and 0x5201, 0x5202 and 0x5204.
  `Iap2IdentificationAddRouteGuidance()` adds exactly that, keeps every
  existing parameter and message id, and refuses — returning 0 — when the
  message is not an identification, when it already declares a component
  (the caller then adopts that component's identifier instead of adding a
  second one), or when the result would not fit, in which case the caller
  sends the original message untouched.
- **The subscription.** `BuildStartRouteGuidanceUpdates()`, in the decoder
  module, builds the 0x5200 request: the component identifier and the four
  request flags. Flag 4 is the easy one to miss — without it the phone never
  sends the destination time-zone offset, and the ETA would be folded with
  nothing.

### How those two messages get out without disturbing the link

The outgoing direction belongs to the stock session: its sequence numbers,
its acknowledgements, its retransmissions. `Iap2OutStream` therefore never
adds a packet. It holds each packet until it is whole, and then makes one of
the two changes *inside* it:

- the identification packet is rewritten so that its declaration is added —
  the packet grows, and the caller sends the extra transfers itself, but the
  link's sequence number is untouched because it is still the same packet;
- the subscription is appended to a packet whose control payload *ends on a
  message boundary* — a boundary is the only place it is safe to append,
  because the device reads the control stream as a sequence of messages and
  would otherwise read our bytes as part of the message in flight.

That is the decision worth looking at closely: it is what makes the feature
possible without a second sequence space, and it is also why nothing else in
the stream changes. With both options off, the outgoing stream passes through
byte for byte — which is the default.

### The tap, and the hand-off

`iap2_tap.cpp` is the thin part that only exists on the unit. It interposes
`libusb_interrupt_transfer` — and `libusb_bulk_transfer`, for a firmware that
uses bulk — so it sees the link in both directions, feeds the inbound monitor,
sends the outbound stream through the rewriter, and hands every complete
Route Guidance message to the navigation process over an abstract Unix
datagram socket: no file, so no NAND write. A link reset is handed over too,
as `StopRouteGuidanceUpdates`, because the widget must stop showing a
maneuver whose session is gone.

Both interposed calls are exact: the same arguments, the same return value,
the same bytes. Loaded into a process that has no iAP2 session, the tap
simply never sees one.

### What is verified, and what only a car can settle

Verified here, by host unit tests: the framing and both checksums, the
control session's discovery, the sequence handling, the identification
rewrite including its refusals, the appended subscription and its boundary
rule, the subscription bytes, the session gating — and the whole decoder.

Not verified, and not verifiable without a car: whether the phone emits Route
Guidance for the navigation app in use; whether a real session accepts the
enlarged identification and the appended subscription; and whether the
capacities declared (96 characters, 16 maneuvers, 16 lane guidances) are the
ones that suit the widget.

The installation therefore switches the feature on and says so plainly: **it
may not work**. `CLUSTER_NAV_MIRROR_UPSTREAM=1` (the declaration and the
subscription) and `CLUSTER_NAV_MIRROR_APPLY=1` (driving the widget) are written
into the two drop-ins by default, because a feature that has to be switched on
by hand cannot be judged at all. Either one goes away by deleting a line, and
neither the stock unit files nor the units' own drop-ins are touched. Each half
writes what it sees to its own unit's log, so a car says which step failed: the
checkpoints, what each one means, and the way back to stock are in
`install/README.md` under "Trying it on a car".

## Applying a maneuver to the widget (the track 1b output half)

`cluster_nav_mirror_submit_iap2()` merges an incoming message into the
decoder; the 300 ms timer then derives a `WidgetUpdate` and, **only when
`CLUSTER_NAV_MIRROR_APPLY=1` is set**, calls the real display-proxy setters
through `dlsym(RTLD_NEXT, …)` so the phone's maneuver lights up the native
widget. The installation sets that switch, so a fresh install applies; with it
off the component only observes, and a plain `LD_PRELOAD` can never change what
the cluster shows.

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
- **Sizing the table for the whole `INavExportDisplay` surface from the
  start**, rather than only the methods currently used — the navigation
  logic calls many of them, and a trampoline that is missing means the
  observer simply never sees that call.

## What's left to do

- **The last mile of the input path is a car-only step.** The tap, the link
  layer, the declaration and the subscription are written and unit-tested;
  what is left — whether the phone emits Route Guidance, whether a real
  session accepts the enlarged identification and the appended subscription —
  cannot be settled off the car. The installation switches it on anyway (see
  "What is verified, and what only a car can settle" above), and says plainly
  that it may not work.
- **Applying a maneuver to the widget is implemented and switched on by the
  installation.** `CLUSTER_NAV_MIRROR_APPLY=1`, written into the drop-in,
  lets a decoded maneuver drive the real setters; lane guidance has its own
  switch
  (`CLUSTER_NAV_MIRROR_APPLY_LANES=1`), because its two U-turn rows rest on
  one inferred step in the stock tables. Driving side and navigation status
  are decoded but not applied — the values the stock enum expects are not
  confirmed, and the maneuver pictogram already carries the side where it
  matters.
- **Clearing the widget when the guidance ends** is implemented
  (`ClearWidget()`, driven both by the decoder losing its route and by the
  session's reset arriving over the hand-off). It hides what we drove rather
  than restoring what the stock navigation logic had put there: those values
  are Qt objects the stock code builds on its own stack for the call, and
  they are gone by the time anyone could replay them. If the stock logic is
  navigating, its next update restores every field by itself — which is why
  hiding is enough.
- **Exit-name localisation for roundabouts** — optional, out of scope.
- **The rendered-map transport to a physical cluster screen.** This library
  covers the native maneuver widget only. The iPhone's own rendered map
  (second CarPlay stream, decoder and cluster overlay) is the separate
  `carplay-cluster-video` feature; `g_sink` in `Flush()` is still a hook
  point for another consumer of the decoded maneuvers, not an implementation.
- **Testing on real hardware.** Nothing here has run on an actual NAC:
  neither the observation path, nor the two systemd drop-ins that load the
  libraries, nor the tap's view of the USB link, nor the apply path.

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

The library also exports the sink setter, so a second consumer of the
observed stock values can register itself:

```c
void cluster_nav_mirror_set_sink(
    void (*sink)(int method_id, uint32_t arg0, uint32_t arg1));
```

It is called once per changed field, on the timer's thread, with the method
id and the two raw arguments the navigation logic passed. Registering one is
optional: the observer works without it.

## The hand-off between the two processes

The input half cannot be a single process (see the link-layer section above),
so the two halves meet on one abstract Unix datagram socket:

```c
constexpr char kIap2PeerSocketName[] = "nwr-iap2-route-guidance";
```

The navigation process binds it — it is the one that starts at boot and stays
— and the session process sends to it, one datagram per complete control
message, exactly as it came off the wire. A datagram whose message id is
`0x5203` (StopRouteGuidanceUpdates) means the session went away, so the
widget stops showing what it was showing. The socket is abstract on Linux:
no file, no NAND write, nothing to clean up, and nothing to unlink if a
process dies.

Sending is one-way and never waits: an observer has no business blocking the
process that owns the phone's session, and if nobody is listening the message
is simply dropped.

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


## Additional widget and session rules

These rules came out of reviewing the widget path and the iAP2 session on a
real phone:

- **Wait for the distance.** A maneuver announced before the phone sends
  `0x5201` parameter 10 is not drawn.  Arrival still shows the destination
  flag without a distance.
- **`sourceSupportsRouteGuidance == 0` means nothing to show.** Apps that
  report no route guidance (for example Waze) produce no widget update even if
  an earlier app's maneuver is still in the model.
- **Leaving the widget.** When guidance ends or the phone disconnects,
  `ClearWidget()` puts navigation status 1 as well as hiding the detailed and
  lane rows, so the last arrow and street do not stay on screen until the
  stock application sends another update.
- **Link reset.** A USB link reset or reconnect resets the session state and
  the outgoing rewriter.  Without this, a replug in the same `ipod-player`
  process left the declaration/subscription settled and the new identification
  was no longer rewritten.
- **Subscription delay.** The rewriter can hold the subscription for a
  configurable time after `0x1D02` (`CLUSTER_NAV_MIRROR_SUBSCRIPTION_DELAY_MS`,
  0..60000).  The default stays 0 because the rewriter can only append to an
  outgoing data packet.

Still open on a car:

- **Acknowledgement of unknown messages.** The stock `libiap.so` does not
  acknowledge route-guidance message ids and the phone can stop sending when
  they are unacknowledged.  Our tap is a USB transfer proxy and only appends
  the declaration and subscription to outgoing packets; it does not inject a
  message-level acknowledgement for `0x5201`/`0x5202`/`0x5204` yet.  If the
  first car test shows guidance arriving and then stopping, this is the first
  thing to add.
- **Keeping the stock widget's last values.** The trampolines still forward
  every stock call, and `ClearWidget()` hides what we drove; a stock route
  recovers on its next update.  Remembering all 34 setter arguments (including
  Qt reference lifetimes) and replaying them when handing the widget back is a
  larger change that needs the car to judge.
- **Detailed instruction line and localized roundabout exits.** The widget
  update carries the roundabout exit number, junction geometry and exit info,
  but the apply path only drives the main pictogram, distance, street,
  destination distance, ETA and status.
- **Rejected-component memory.** The tap currently retries the declaration on
  the next session.  Repeated rejection should be remembered before shipping
  it on a car.
