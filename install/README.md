# Installing NacWave Reborn on a NAC

The installation is run **on the computer**, over SSH, against a unit that is
already reachable as root. Nothing is written on the unit until its firmware has
been recognised.

```sh
./install.sh --host root@192.168.1.50                 # choose features, install
./install.sh --host root@192.168.1.50 --status        # what is installed
./install.sh --host root@192.168.1.50 --uninstall     # take it all off
```

`NWR_HOST=root@192.168.1.50 ./install.sh` works too, and `--help` lists every
option (`--all`, `--none`, `--features "a b"`, `--force`, `--no-build`,
`--reboot`, `--dry-run`).

## What it needs, and what it installs by itself

On the computer: `ssh`, `tar` and `gzip` (standard everywhere), `zig` (the
cross-compiler), `pkg-config` and the glib development headers (the build reads
the glib API from them and links the unit's own glib). The installer checks all
of them before building and **installs what is missing** — `brew install zig
pkgconf glib` on macOS, `apt-get install pkg-config libglib2.0-dev zig` (or
`dnf`, or `pacman`) on Linux — asking once first. `--yes` skips the question,
`--no-toolchain` says never to touch this computer, and a dry run only reports
what is missing.

On the unit: `md5sum`, `tar`, `awk`, `sed`, `grep`, `mount`, `sync` and
`which` — all of them in the unit's own busybox, and all of them checked over
SSH before anything is written, so a missing tool is reported as itself instead
of as a firmware that does not match.

## What happens, in order

1. **Connect and recognise the firmware.** `install/firmware.conf` holds the one
   version this tool is written for, `21.08.87.32` (Wave 2), and the MD5 of four
   stock files. A version is known by its own files, not by its name: every
   marker has to match on the unit, or nothing is written — the unit is only
   reported as unrecognised, with the option to insist with `--force`.
2. **Choose the features.** The core is always installed: it is the tool's page
   and the state behind the switches, and without it nothing else works. The
   choosable features are `carplay-status-bar`, `startstop-disable` (Auto
   disable Start-Stop), `comfort-warmup` (Comfort warm-up), `carplay-music-info`
   `cluster-nav-mirror` (the cluster navigation observer) and
   `carplay-cluster-video` (the iPhone's CarPlay map picture on the cluster);
   they start from *all switched on*; toggling is by number.
3. **Build what the target needs.** First the tools above are checked and, if
   needed, installed; then the core service is always cross-compiled with the
   toolchain in `BUILDING.md` (`zig`, targeting `arm-linux-gnueabi.2.11` /
   `cortex_a9`), because the core owns the page and every setting regardless of
   which features are chosen. Choosing `startstop-disable` builds the
   Start-Stop watcher as well, `comfort-warmup` the Comfort warm-up watcher,
   `carplay-music-info` its library, `cluster-nav-mirror` both of its
   libraries — the observer and the session tap — and
   `carplay-cluster-video` its session hook, decoder daemon and cluster output
   interposer. The observer's linker needs the unit's own glib, so it is copied
   from the unit once and kept in `build/` (not committed); the video feature
   similarly pulls `libvpu.so.4`, `libEGL.so.1` and `libGLESv2.so.2` from the
   unit for linking; the tap needs nothing but libc.
4. **Send the payload** to the unit's `/tmp/nwr-install`.
5. **Run the unit side** (`install/unit/apply.sh`), which does the actual work.
6. **Report** what is installed, what is switched on, and what is left to do (a
   reboot for the unit's own screens to take the change).

## What the unit side writes

Nothing is ever replaced as a whole. Each stock screen the tool touches is
changed by **inserting a block between two marks** (`>>> NWR … / <<< NWR …`),
and only that block is ever taken out again — so a change another tool made in
the same file survives, and uninstalling gives the file back byte for byte (the
test below checks exactly that). A copy of every file touched is kept in
`/opt/nac_wave/backup` for emergencies, and is never overwritten.

| where | what |
|---|---|
| `/opt/nac_wave/` | the tool's own files: `qml/`, `bin/`, `lib/`, `config/`, `version`, `backup/` |
| the unit's UI data, beside the stock screens | our components, in a `nwr/` directory next to the screen that loads them, so the engine finds them by a sibling path |
| `StatusBar/ScreenUILogicZ4.qml` | the CarPlay strip: our bar is placed over it and handed the two stock elements it stands in for |
| `INTERNET_0006SkinLogic.qml` | the Connected Apps screen: our page over it, and our entry in the row in the place of MirrorLink's button |
| the ambiance asset sets | the entry's icon, in the three states the theme resolves from its base name |
| `/usr/share/ovip/AppFwk/NacWaveRebornService.xml` | the descriptor that lets the platform's own service client find our core service |
| the root filesystem's partition | `etc/systemd/system/nwr-core.service`, `etc/systemd/system/nwr-startstop.service` and `etc/systemd/system/nwr-warmup.service` (the last two when their features are installed) and their `basic.target.wants` links |
| `/opt/nac_wave/config/features` | what is installed (one name per line) — the page shows a row only for what is in here |
| `/opt/nac_wave/config/statusbar` | the configured default, `statusbar=1` or `statusbar=0` — what a feature falls back to before it is switched |
| `/opt/nac_wave/config/startstop` | the configured default for Auto disable Start-Stop, `startstop=1` or `startstop=0` |
| `/opt/nac_wave/config/warmup` | the configured default for Comfort warm-up, `warmup=1` or `warmup=0` |
| `/opt/nac_wave/config/versions` | the versions the page's versions view shows: the core first, then each installed feature, one `key`/`name`/`version` line each, built from the features' own `VERSION` files |
| `/opt/nac_wave/bin/nwr_startstop_service` | the Auto disable Start-Stop watcher, present only when that feature was chosen |
| `/opt/nac_wave/bin/nwr_warmup_service` | the Comfort warm-up watcher, present only when that feature was chosen |
| `/opt/nac_wave/lib/cluster_nav_mirror.so` | the cluster navigation observer, present only when that feature was chosen |
| `/opt/nac_wave/lib/nwr_iap2_tap.so` | the iAP2 session tap, present only when that feature was chosen |
| the root filesystem's partition | `etc/systemd/system/navapp.service.d/10-nwr-cluster-nav-mirror.conf` — the drop-in that loads the observer into the unit's own navigation app; the unit's own drop-ins in that directory are never touched |
| the root filesystem's partition | `etc/systemd/system/mms.service.d/10-nwr-iap2-tap.conf` — the drop-in that loads the tap into the process the multimedia service starts (the one that owns the phone's USB link); the unit's own drop-ins in that directory are never touched |
| `/opt/nac_wave/lib/nwr_carplay_cluster_hook.so` | the CarPlay cluster video session hook, present only when that feature was chosen |
| `/opt/nac_wave/lib/cluster_output.so` | the cluster output interposer, present only when that feature was chosen |
| `/opt/nac_wave/bin/nwr_carplay_cluster_decoder` | the hardware VPU decoder daemon, present only when that feature was chosen |
| the root filesystem's partition | `etc/systemd/system/nwr-carplay-cluster.service` + its `basic.target.wants` link, `etc/systemd/system/oip-pi-dipo.service.d/10-nwr-carplay-cluster-video.conf`, `etc/systemd/system/navapp.service.d/20-nwr-carplay-cluster-video.conf` — the decoder unit and the two preload drop-ins; the unit's own drop-ins are never touched |

The installation is **idempotent**: running it again refreshes the files and
leaves the marks where they are. A block is inserted when its own first line is
not in the file yet, so a file that carries two of our blocks (the Connected
Apps screen does) is handled correctly, and a file that is already patched is
left alone.

## Which rows the page shows

The page reads `/opt/nac_wave/config/features` and shows a row **only for a
feature that is installed and has something to switch**. Installing
`carplay-music-info` therefore adds no row: that feature has no switch of its
own — it is a library that feeds the cluster. The two rows that can appear are
`CarPlay new statusbar` (for `carplay-status-bar`), `Auto disable Start-Stop`
(for `startstop-disable`) and `Comfort warm-up` (for `comfort-warmup`),
followed by the version row, whose information mark opens the versions view. A
feature that is not installed adds no row either, so a unit where none of the
switch features was chosen has a page with just the version row on it instead of
switches that would do nothing. Installed features start with their switch on;
the switch changes the session state and a reboot returns to the configured
default.

Each feature carries a `VERSION` file in its source directory; the installation
copies the ones it installs, with their display names, into
`/opt/nac_wave/config/versions`. The page's versions view reads that file, and
`--status` prints the same list, so the core and every installed feature can be
told apart — useful when a feature was updated while the core was not. A feature
with nothing to switch — the music feature and the cluster navigation observer —
appears there too: the versions view lists what is installed, not what is
switchable.

Switching is session work: the write goes to the core service, which keeps the
state in memory and writes it to `/var/volatile/nwr/statusbar` or
`/var/volatile/nwr/startstop`. Nothing is written to the car's own storage at
runtime. The Start-Stop watcher waits out a 30 second startup grace and then
acts on `startstop`, disables Start-Stop through the stock button signal while
it is enabled, and keeps watching; see
[`features/startstop-disable/docs/DESIGN_NOTES.md`](../features/startstop-disable/docs/DESIGN_NOTES.md).
That watcher has **never been run on hardware**.

## What still has to be checked on a car

These are the things the installation cannot settle on its own, in the order
they matter:

1. **Starting the core service at boot.** The unit's root filesystem is
   read-only with a memory layer over it, so a boot file has to be written to
   the filesystem's own partition — which is what the installation does. Whether
   the unit's own start-up picks it up is the first thing to look at: with the
   service running, the switches work; without it, the configured default
   governs and `--status` says the service is not running.
2. **The service descriptor.** Whether the platform's client needs it at all,
   and whether this is the directory it looks in. If not, the fallback is to
   let the page write the session state itself, if this Qt build can write a
   file from QML (see the core feature's design notes).
3. **The Start-Stop watcher.** Its unit starts at boot, but its SensorFramework
   path has never run on a unit: `getSockAddress` has a client gate, and the
   bus/object names, signal IDs (`0x27` button, `0x209` status), status values
   and timings (30 s grace, 200 ms pulse, 5 s feedback, retries and backoff)
   all still have to be checked on a vehicle. The full list is in
   `features/startstop-disable/docs/DESIGN_NOTES.md`. Turning the switch off
   stops the watcher from acting; removing the feature removes its unit and
   binary.
4. **The Comfort warm-up watcher.** Same sensor path as the Start-Stop watcher,
   plus its own unknowns: what `SIG_ID_TEAU` delivers and whether the `− 40`
   coolant offset holds (`--probe` and, if available, an OBD-II PID `0x05`
   cross-read settle it), whether `SIG_ID_DMD_PUSH_OFF` / `SIG_ID_DMD_ENTREE_AIR`
   / `SIG_ID_DMD_AUTO` are momentary presses or levels and whether the car
   accepts them, the climate service's object path for the state reads, the
   cabin setpoint encoding, and how the car's own AQS / anti-fogging behaviour
   coexists with it. The full list is in
   `features/comfort-warmup/docs/DESIGN_NOTES.md`.
5. **The cluster navigation observer and the iAP2 session tap.** Two
   libraries, two drop-ins, neither ever tried on a unit: whether the drop-ins'
   `LD_PRELOAD` reaches the navigation app and the multimedia service's
   session process, whether each process loads its library at all, and whether
   the observer's view of the app's own calls matches reality all have to be
   checked. On top of that, the input path has a last mile that only a car can
   settle: whether the phone emits Route Guidance for the navigation app in
   use, and whether a real session accepts the enlarged identification and the
   appended subscription. The installation switches both that step
   (`CLUSTER_NAV_MIRROR_UPSTREAM=1`) and the apply path
   (`CLUSTER_NAV_MIRROR_APPLY=1`) on, so a fresh installation is expected to
   try rather than to stay silent; "Trying it on a car" below says what to read
   when nothing shows up. The full list is in
   `features/cluster-nav-mirror/docs/DESIGN_NOTES.md`.
6. **Our components loading from beside the stock screens.** The blocks load
   them by a sibling path (`nwr/…`), which is the safest thing the engine
   accepts, but it has not been seen on a unit.
7. **The page shown as an overlay.** It is a secondary screen shown over the
   screen that opened it, with its own back arrow asking the host to hide it.
   If that type misbehaves outside the screen framework, registering it as a
   screen of the application that opened it is the way out.
8. **The rows' geometry and the versions view.** MirrorLink is switched off
   imperatively by our block, so the row keeps four visible slots and the
   neighbouring buttons do not move; with three rows on the page, check both
   switches and that the version row's information mark is where it should be and
   opens the versions view on a unit.
9. **CarPlay cluster video.** Three pieces and two drop-ins, none ever tried
   on a unit: whether the runtime key-capture scanner finds the stock
   `libNmeCarPlay.so` pattern, whether the RTSP proxy's `/info`/`/setup`
   changes are accepted by the iPhone, whether the streaming VPU daemon
   produces NV12 frames, and whether the overlay's default-display/800x480
   discriminator matches the navigation app's cluster swap. Turning stream
   111 off is a single drop-in removal; the full list is in
   `features/carplay-cluster-video/docs/DESIGN_NOTES.md`.

## Trying it on a car

**Nothing in this repository has ever run on a NAC, and the CarPlay half may
simply not work.** The installation switches the feature on, because a feature
that has to be switched on by hand cannot be judged at all, but two things
about it can only be settled on the vehicle: whether the phone emits Route
Guidance for the navigation app in use, and whether its session accepts what
the tap adds to the car's own identification. Both are described in
`features/cluster-nav-mirror/docs/DESIGN_NOTES.md`.

The CarPlay cluster video feature likewise switches itself on through two
preload drop-ins and one decoder unit. `NWR_CARPLAY_CLUSTER_DEBUG=1` is set
on the CarPlay drop-in, so `journalctl -u oip-pi-dipo` shows the RTSP edits,
key-capture result and stream 111 connection; `journalctl -u
nwr-carplay-cluster` shows the decoder daemon. If nothing appears on the
cluster, first check that the hook was loaded at all
(`journalctl -u oip-pi-dipo | grep nwr-carplay`), then whether the session
key was captured (`session key captured`), then whether the phone connected
to our stream 111 listener (`stream 111 client connected`). To take only the
video feature out, delete the two drop-ins and
`/etc/systemd/system/nwr-carplay-cluster.service` (plus its
`basic.target.wants` link) and run `systemctl daemon-reload`; the stock unit
files are never modified.

What the installation turns on, and where:

| variable | drop-in | what it does |
|---|---|---|
| `CLUSTER_NAV_MIRROR_UPSTREAM=1` | `mms.service.d/10-nwr-iap2-tap.conf` | the tap declares the route-guidance component and sends the subscription — without it the phone never sends anything |
| `CLUSTER_NAV_MIRROR_APPLY=1` | `navapp.service.d/10-nwr-cluster-nav-mirror.conf` | a decoded phone maneuver drives the cluster's maneuver widget — without it nothing is shown |

(`CLUSTER_NAV_MIRROR_APPLY_LANES=1` would drive the lane strip as well and is
left out: two of its rows rest on one inferred step in the stock lane tables.)

### CarPlay wireless

`carplay-wireless` is switched on the same way, through preload drop-ins for
`oip-pi-dipo.service`, `mms.service`/`ovip-core-sadp-mdw.service` and the
watcher unit `nwr-carplay-wireless.service`. It has never run on a car.

Check, in order:

1. The NAC hotspot is switched on in the stock Wi-Fi menu and `unifi1` has an
   IPv4 address (`ifconfig unifi1`).
2. `/tmp/nwr_carplay_wireless.wifi` exists, is `0600`, and has four lines with
   the hotspot settings. The watcher log `/tmp/nwr_carplay_wireless.log` says
   where they came from, without printing them.
3. `iptables -S INPUT` and `-S OUTPUT` show the four `unifi1` rules for
   TCP/UDP ports 1024:65535.
4. Enable `NWR_CARPLAY_WIRELESS_DIPO_DEBUG=1` on the dipo drop-in, restart
   `oip-pi-dipo`, and check `journalctl -u oip-pi-dipo | grep nwr-carplay-wireless`:
   the hook should say that the config object was wrapped and the two options
   were overridden.
5. Enable `NWR_CARPLAY_WIRELESS_CPW_DEBUG=1` on the mms/SmartApps drop-in, reconnect
   Bluetooth, and check `journalctl -u mms` / `-u ovip-core-sadp-mdw` for
   `nwr-carplay-wireless-cpw`: link up, identification extended for wireless CarPlay,
   iPhone requested accessory Wi-Fi configuration, 0x5703 sent.
6. Watch for a connection to TCP 7000 on `unifi1`; if it appears, CarPlay has
   moved to Wi-Fi and the Bluetooth handover worked.

If step 4 says the config object was not wrapped or the option vtable does
not match, the Cinemo layout on this firmware differs; nothing on the unit is
changed by the hook in that case. If step 5 never sees `0x5702`, the Bluetooth
`ipod-player` path or the phone's acceptance of the extended identification
needs investigating. The feature README and design notes list the remaining
open questions.

### If it does not work

Both libraries say what they see, so a car tells you which step failed instead
of leaving you guessing. The tap writes to the multimedia service's log and
the observer to the navigation application's:

```sh
journalctl -u mms        | grep nwr-iap2      # the session side
journalctl -u navapp     | grep -i nwr         # the navigation side
```

| line | what it means |
|---|---|
| `watching the accessory session …` | the tap was loaded into the process that owns the USB link |
| `the accessory link is live; reassembling it` | the tap is really seeing the iAP2 stream |
| `the identification now declares the route-guidance component and the subscription has been sent` | the car has asked for guidance |
| `the identification already declares a route-guidance component …` | the car already declares one, so the tap deliberately adds nothing |
| `the phone is sending Route Guidance: forwarding it …` | **the phone answers** — the one thing that cannot be known in advance |
| `listening for the phone's Route Guidance on the iAP2 hand-off` | the navigation side is ready to receive |
| `iap2 apply pict=… dist=… street="…"` | a maneuver reached the cluster widget |

If the phone line never appears, the phone is not sending guidance (the app in
use may not support it) or the session did not accept the declaration; if the
`iap2 apply` line never appears while the phone line does, the two halves are
not meeting on the hand-off socket. `CLUSTER_NAV_MIRROR_TAP_DEBUG=1` on the
multimedia drop-in makes the tap log every link event as well.

### Getting back to stock

Everything this tool changes is either a file of its own or a backup copy
away:

- the two drop-ins and the two libraries are **our own files** — deleting them
  (or just the second `Environment=` line) puts the units back exactly as they
  were;
- the stock screens it patches are copied into `/opt/nac_wave/backup/` before
  the first change, one copy per file, never overwritten, and `--uninstall`
  puts them back byte for byte (the patch test checks that on every run).

If the HMI does not come up after an installation, the unit is still reachable
over SSH, and one command is enough:

```sh
sh /tmp/nwr-install/unit/apply.sh --uninstall      # or, if the payload is gone:
rm -f /etc/systemd/system/mms.service.d/10-nwr-iap2-tap.conf \
      /etc/systemd/system/navapp.service.d/10-nwr-cluster-nav-mirror.conf
systemctl daemon-reload && reboot
```

The second form only removes our two drop-ins, which is what takes the two
libraries out of the two processes; the stock unit files are never touched.

## Tests that run on a computer

```sh
sh install/tests/patch_test.sh          # the marked-block logic: insert, idempotence, unpatch
sh install/tests/apply_test.sh          # unit-side install, deselect, status and uninstall in a fake tree
cc -std=c11 -Wall -Wextra -O2 -Ifeatures/carplay-cluster-video/src/carplay \
   features/carplay-cluster-video/src/carplay/*.c \
   features/carplay-cluster-video/tests/protocol_test.c \
   -o /tmp/nwr_carplay_protocol_test && /tmp/nwr_carplay_protocol_test
cc -std=c11 -Wall -Wextra -O2 features/nacwavereborn-core/src/service/nwr_state.c \
   features/nacwavereborn-core/tests/nwr_state_test.c -o /tmp/nwr_state_test && /tmp/nwr_state_test
cc -std=c11 -Wall -Wextra -O2 features/startstop-disable/src/service/nwr_startstop_logic.c \
   features/startstop-disable/tests/nwr_startstop_logic_test.c \
   -o /tmp/nwr_startstop_logic_test && /tmp/nwr_startstop_logic_test
cc -std=c11 -Wall -Wextra -O2 features/comfort-warmup/src/service/nwr_warmup_logic.c \
   features/comfort-warmup/tests/nwr_warmup_logic_test.c \
   -o /tmp/nwr_warmup_logic_test && /tmp/nwr_warmup_logic_test
c++ -std=c++17 -Wall -Wextra -O2 features/cluster-nav-mirror/src/iap2_route_guidance.cpp \
   features/cluster-nav-mirror/tests/iap2_route_guidance_test.cpp \
   -o /tmp/iap2_rg_test && /tmp/iap2_rg_test
c++ -std=c++17 -Wall -Wextra -O2 features/cluster-nav-mirror/src/iap2_link.cpp \
   features/cluster-nav-mirror/tests/iap2_link_test.cpp \
   -o /tmp/iap2_link_test && /tmp/iap2_link_test
cc -std=c11 -Wall -Wextra -O2 features/carplay-wireless/tests/cinemo_policy_test.c \
   -o /tmp/nwr_carplay_wireless_policy_test && /tmp/nwr_carplay_wireless_policy_test
c++ -std=c++17 -Wall -Wextra -O2 features/carplay-wireless/src/cpw/iap2_wireless.cpp \
   features/carplay-wireless/tests/iap2_wireless_test.cpp \
   -o /tmp/nwr_iap2_wireless_test && /tmp/nwr_iap2_wireless_test
sh features/carplay-wireless/tests/watcher_test.sh
```

`patch_test.sh` builds a tree of its own (no unit, nothing from the unit), runs
the insert / unpatch helpers against it and checks that a block lands where the
anchor says, that a second run changes nothing, that a file is patched once,
that unpatching gives the file back byte for byte, that an anchor that does not
match fails without touching the file, and that the emergency copy is kept.
`apply_test.sh` runs `apply.sh` against a fake unit tree and a stub
`systemctl`, covering installation of every feature, idempotence, deselecting
each feature, `--status`, and `--uninstall` (including the watcher units and
binaries, the cluster observer's library and preload drop-in, the CarPlay
cluster video hook/decoder/overlay files and both of its drop-ins, the
wireless CarPlay hooks, watcher unit, fallback drop-ins and their combinations
with the session tap and the cluster video hook, the configured defaults and
the session state). The wireless CarPlay tests cover the Cinemo option policy,
the iAP2 identification rewrite, the 0x5703 message, the ACK-to-data packet
conversion, the appending rule and the hotspot watcher with stub commands. The
state test covers the core's state files,
the Start-Stop logic test covers startup grace, pulses, feedback, bounded
retries, backoff, unknown status and turning the setting off mid-pulse, the
Comfort warm-up logic test covers the cold-start engagement, the recirculation
gap, the warm hand-back to AUTO, the driver-override back-off and the fail-safe
on unknown data, and the iAP2 Route Guidance test covers the decoder's framing,
its all-or-nothing merge, the maneuver→pictogram mapping, roundabout exits,
junction geometry and the lane guidance, while the link test covers the link
packets and both their checksums, the control session's discovery, the sequence
handling, the identification rewrite and its refusals, the appended
subscription and its message-boundary rule. They pass on a host; none of this is
a vehicle test.

## Undoing it

```sh
./install.sh --host root@192.168.1.50 --uninstall
```

That takes our blocks out of the two stock screens, removes our components, the
entry's icon, the services (core, Start-Stop watcher and Comfort warm-up
watcher), their descriptors and boot files, the cluster navigation observer and
its preload drop-in, the iAP2 session tap and its preload drop-in, the installed
version and libraries, the installed features list, the versions file, and all
configured defaults and session-state files, and leaves the backups in place.
Uninstalling on the unit itself is the same script:
`sh /tmp/nwr-install/unit/apply.sh --uninstall`.
