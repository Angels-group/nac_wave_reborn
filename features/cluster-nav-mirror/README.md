# cluster-nav-mirror

An `LD_PRELOAD` observer for the NAC's navigation app: it watches every
turn-by-turn update the navigation logic sends towards the instrument
cluster's native CAN display, and keeps a live copy of that data for a
second consumer — without touching the cluster's own picture or the
main-screen navigation in any way.

This is one building block towards mirroring a phone's own Android Auto /
CarPlay map onto the instrument cluster, **as open source**, rather than a
prebuilt binary tied to one exact firmware build. Trying any of it needs a
rooted NAC.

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
  widget's own pictogram, derives a roundabout's exit number from the
  maneuver type, and carries the maneuver's junction geometry and its
  highway exit string. Its `StartRouteGuidanceUpdates` (0x5200) request asks
  the phone for everything it uses, including the destination time-zone
  offset.
- **The iAP2 link layer** (`src/iap2_link.{h,cpp}`) turns what an observer of
  the accessory session's USB HID endpoint sees — 0xFF 0x5A link packets —
  back into the control stream the decoder reads, and it builds the two
  messages the feature needs in the other direction: the identification
  declaration that makes the phone willing to send Route Guidance, and the
  subscription that starts it. Host-tested like the decoder.
- **The session tap** (`src/iap2_tap.cpp`) is the second library: an
  `LD_PRELOAD` for the process that owns the accessory session. It watches
  the USB link, hands the phone's guidance to the navigation process over a
  datagram socket, and — only with `CLUSTER_NAV_MIRROR_UPSTREAM=1` — adds
  the declaration and the subscription to the session's own outgoing
  packets.
- **Two processes, one socket.** The process that can see the phone's
  guidance cannot drive the cluster's widget, and the one that can drive it
  cannot see the USB link, so the two halves meet on an abstract (disk-free)
  datagram socket that carries whole control messages one way and nothing
  the other.
- **Applying a decoded maneuver to the widget is implemented, and the
  installation switches it on.** `CLUSTER_NAV_MIRROR_APPLY=1` lets phone
  maneuvers drive the native widget through the real display-proxy setters;
  with it removed, the library only observes and never changes what the
  cluster shows. See `docs/DESIGN_NOTES.md`.
- **NAND-safe:** no control file and no log file — maneuvers come in
  through the in-memory API, diagnostics go to stderr / an opt-in localhost
  UDP socket. Wave 2's NAND must not take runtime writes.
- **The whole `INavExportDisplay` setter surface is intercepted** — 34
  methods, so nothing the navigation logic calls is silently missed.
- **Lane guidance** is decoded and, behind its own switch
  (`CLUSTER_NAV_MIRROR_APPLY_LANES=1`), applied to the cluster's lane strip
  through `setLaneGuidance`; see `docs/DESIGN_NOTES.md` for the one
  least-certain step (the U-turn rows) in its direction mapping.
- **Additional rules:** a maneuver is not shown until its distance has
  arrived, `sourceSupportsRouteGuidance=0` shows nothing, a finished turn is
  taken off the cluster with navigation status 1, and a USB link reset clears
  the declaration/subscription state for the next session. The remaining
  gap (message acknowledgements for unknown ids) is recorded in the design
  notes.
- Nothing here has run on an actual NAC yet. Everything above is written
  from the intended behaviour, not confirmed by observed runtime
  behaviour.

Read `docs/DESIGN_NOTES.md` before trusting, extending, or porting any
specific constant or code path in `src/`.

## Why this exists

Mirroring navigation onto the instrument cluster is possible on this platform,
but the implementations that exist are pinned to one exact firmware build: they
check an MD5 of the exact library they patch into and refuse to run on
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
zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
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

- **The last mile of the input path, which is a car-only step.** The tap is
  written, the protocol work under it is unit-tested, and the wiring is in
  the installation — but nothing in this repository has run on a NAC, and
  two things can only be settled there: whether the phone actually emits
  Route Guidance for the app in use, and whether the identification rewrite
  and the subscription (`CLUSTER_NAV_MIRROR_UPSTREAM=1`) are accepted by a
  real session. Both that step and the apply path are switched on by the
  installation, because a feature that has to be switched on by hand cannot be
  judged at all — and either can be switched off again by deleting one line
  from its drop-in. See `docs/DESIGN_NOTES.md` for what is known and what is
  assumed.
- The rendered-map half of the project - the iPhone's own second CarPlay
  stream, the hardware decoder and the cluster overlay - is the separate
  [`carplay-cluster-video`](../carplay-cluster-video/) feature. Nothing in
  this observer draws on the cluster itself.
- Lane guidance's direction semantics are cross-checked against open
  PSA/NAC CAN work except for the two U-turn rows, which that work also
  records as its least-certain part (see `docs/DESIGN_NOTES.md`); lane
  application therefore stays behind `CLUSTER_NAV_MIRROR_APPLY_LANES=1`
  until confirmed on hardware.
- Driving side and navigation status are decoded but not applied: the
  values the cluster's own enum expects are not confirmed (the maneuver
  pictogram already carries the side where it matters).
- No testing on real hardware of any kind.

## Installing

Choose `cluster-nav-mirror` in `./install.sh` (it is on by default) or pass it
with `--features`. Two libraries are installed, one per process, because the
two halves of the feature live in different ones:

- `/opt/nac_wave/lib/cluster_nav_mirror.so`, loaded into the unit's own
  navigation application through a drop-in for its systemd unit
  (`navapp.service.d/10-nwr-cluster-nav-mirror.conf`). This is the half that
  owns the cluster's maneuver widget and receives the phone's guidance.
- `/opt/nac_wave/lib/nwr_iap2_tap.so`, loaded into the process that owns the
  accessory session — the one that talks USB to the phone. That process is
  started by the multimedia service, so the tap is loaded through a drop-in
  for *that* unit (`mms.service.d/10-nwr-iap2-tap.conf`), whose environment
  its children inherit. This is the half that can see the phone.

The stock unit files and the units' own drop-ins are never touched, and
deselecting the feature removes only our two libraries and our two drop-ins.

**The installation switches the feature on, and it may not work.** Nothing in
this repository has run on a NAC: the two drop-ins set

| variable | on which drop-in | what it does |
|---|---|---|
| `CLUSTER_NAV_MIRROR_UPSTREAM=1` | `mms.service.d` | the tap declares the route-guidance component and sends the subscription — without it the phone never sends anything |
| `CLUSTER_NAV_MIRROR_APPLY=1` | `navapp.service.d` | a decoded phone maneuver drives the cluster's maneuver widget — without it nothing is shown |

because a feature that has to be switched on by hand cannot be judged at all.
`CLUSTER_NAV_MIRROR_APPLY_LANES=1` would drive the lane strip as well; it is
left out, because two of its rows (the U-turns) rest on one inferred step in
the stock lane tables. Removing a line, or the whole file, switches that part
back off; the stock unit files and the units' own drop-ins are never touched.

Two things can only be settled on the vehicle: whether the phone emits Route
Guidance for the navigation app in use, and whether its session accepts what
the tap adds to the car's identification. What to look at when nothing shows
up — the log lines each half writes, what each one means, and how to get back
to stock over SSH — is in `install/README.md`, under "Trying it on a car".

One risk is worth stating plainly: `CLUSTER_NAV_MIRROR_UPSTREAM` is the only
step that changes what the car tells the phone. It never adds a link packet —
the declaration grows inside the identification packet and the subscription is
appended at a message boundary — so the session's own sequence numbers are not
disturbed; what changes is the content the phone has to accept.

The multimedia service and the navigation application have to be restarted (a
reboot) for any of it to take effect.

The feature has no switch on the core page — there is nothing to switch at
runtime — but its version appears in the core page's versions view like every
other installed feature.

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
