# startstop-disable — design notes

## What this is

**Auto disable Start-Stop** is a switch on the core page and a separate
watcher service. The core feature owns the switch, its state and its D-Bus
action; this feature owns the car-side loop that acts on it.

The watcher's job is deliberately narrow:

- while the setting is **off**, do nothing at all;
- while it is **on**, wait for startup, disable Start-Stop if the car currently
  has it enabled, and keep watching so a later re-enable is disabled again;
- never hold the Start-Stop button down, never toggle blindly, and never write
  to the car's own memory or storage.

**Status: As Is, not tested on hardware.** The logic is host-tested and the
service is built for the target, but no part of this has run on a car, a head
unit or a CAN bus. Everything in the "car-side checks" section below is still
open.

## Ownership and state

The setting is the core key `startstop`, stored in the same pair of plain text
files as every core switch:

| file | meaning |
|---|---|
| `/var/volatile/nwr/startstop` | session state, memory only, gone on reboot |
| `/opt/nac_wave/config/startstop` | configured default, left by the installer |

Each is `<key>=1` or `<key>=0`. The session file wins, the configured default
is the fallback, and neither present means off. The installer leaves
`startstop=1` when the feature is selected and `startstop=0` otherwise; the
core service writes changes from the page to the session file. The watcher
only reads the files and checks the setting once a second. It does not need
the core service to be running to read the current value.

The watcher is in `src/service/nwr_startstop_service.c` and its unit is
`install/nwr-startstop.service`. Its decisions are isolated in
`src/service/nwr_startstop_logic.{h,c}` so they can be tested without D-Bus,
vehicles or the target.

## SensorFramework channel

The watcher speaks to SensorFramework, the vehicle signal layer on the system
bus, over the same interfaces the stock applications use:

| | |
|---|---|
| bus | system bus |
| service | `com.contiautomotive.sensor` |
| object | `/com/contiautomotive/sensor` |
| interface | `com.contiautomotive.sensor.ISensorConnection` |
| method | `getSockAddress() -> s` |

The returned Unix socket address is opened with a **peer-to-peer**
`GDBusConnection` (authentication client, no message-bus flag). On that peer
connection:

| | |
|---|---|
| object | `/com/contiautomotive/sensorserver` |
| interface | `com.contiautomotive.sensor.ISensorServer` |
| methods | `registerFor(ai)`, `getSignals(ai)`, `setSignals(a(iiay))`, `unRegisterFor(ai)` |
| incoming signal | `newSignalNotification(a(iiay))` from that object/interface |

The watcher sends one persistent peer connection and keeps it for as long as
the setting is on. The service reports a maximum of ten connections, and
`getSockAddress` itself has a client gate to verify on a real unit; keeping one
connection avoids connection churn and reconnect hammering.

A `setSignals` entry is `(id, 0, bytes)`:

- `id = 0x27` (`39`) is the stock Start-Stop push button.
- A one-byte payload of `1` is press, `0` is release.

The status `SORTIE_PUSH_STT` is `0x209` (`521`). The watcher registers for it
and also calls `getSignals([0x209])` on each new connection, because a cached
value may be available before the next live notification. Notification entries
are scanned for `id == 0x209`; the first byte is the raw status. Missing or
empty payloads are ignored.

On each new peer connection the watcher first sends `setSignals` with
`(0x27, 0, [0])`. The stock application writes the release value during its
own initialisation; doing the same clears a press left behind if an earlier
process stopped between press and release.

## Raw status and the closed loop

Raw `SORTIE_PUSH_STT` values are taken as the stock Drive application reads
them:

| raw value | meaning | watcher response |
|---|---|---|
| `0` | Start-Stop enabled (On) | disable it with a short button pulse |
| `1` | off | success / nothing to do |
| `2` | blinking / unavailable | leave it alone; cancel retries |
| `3` | invalid / transitional | leave it alone; cancel retries |

Only `0` starts a pulse. Treating `2` and `3` as non-On avoids pressing while
the car is still reporting a transition or error. Any value outside `0..3` is
ignored.

A pulse is always a pair: `0x27 = 1`, then `0x27 = 0` after 200 ms. The logic
never emits a second press while one is held, and it still emits the release
if the status changes or the setting is turned off during those 200 ms.

After the release, the logic enters a **5 second feedback window**. If a
non-On status arrives, the loop returns to idle. If the status remains `0`
(or no status has arrived), it pauses and tries again. The burst is bounded:

| setting | value | why |
|---|---|---|
| startup grace | 30 s | let the vehicle blocks and screens wake before touching them |
| press duration | 200 ms | short enough to look like a button push, long enough to be seen |
| feedback window | 5 s | wait for the car to publish a new status before assuming failure |
| retry pause | 10 s | slow retry inside a burst |
| maximum attempts | 3 | bound how often a rejecting car is pressed in one burst |
| backoff | 60 s | long pause after a burst before a fresh attempt |

The timings live in `nwr_startstop_logic.h`; the state machine transitions
are covered by `tests/nwr_startstop_logic_test.c`. The logic resets its
attempt count whenever the status leaves `0` or the setting is turned off, so
the next re-enable by the user or the car starts a fresh burst.

## Connection lifecycle

- The setting is polled every second. Turning it off sends no new press; if a
  pulse is in progress the release is still sent, then the peer connection is
  closed. If no pulse is in progress the connection is closed immediately.
- While the setting is on, the peer connection stays open even when Start-Stop
  is currently off, so the watcher is ready for the next re-enable.
- If the peer closes or the connection attempt fails, the status becomes
  unknown, the current phase is abandoned and the watcher retries with
  exponential backoff from 5 s up to 60 s. The next successful connection
  resets the status snapshot, sends the release `0` and registers again.
- On `SIGTERM`/`SIGINT` the watcher makes one best-effort synchronous release
  (`0x27 = 0`) before closing, mirroring the stock release-on-init behaviour.
- `--grace-ms` and the `--session-dir` / `--default-dir` options exist for
  development and diagnostics; `--print` reads the setting and exits without
  touching D-Bus. A `--session-bus` option helps exercise the service against a
  development bus.

## Safety properties and limits

- **No blind toggle.** A pulse is only sent when a live or cached status says
  Start-Stop is enabled (`0`). If the status is unavailable, the watcher does
  nothing.
- **Bounded.** Presses are always released within the same 200 ms window; a
  burst has at most three attempts, with pauses and backoff.
- **No persistent writes.** The watcher uses memory-only session state and
  never writes to vehicle storage or firmware. The installer writes only the
  ordinary unit files and configuration default.
- **No always-on effect when off.** With the switch off, the watcher does not
  even connect to SensorFramework.
- **Not a substitute for the car's own logic.** This drives the same button
  input a person would press. It cannot guarantee Start-Stop stays disabled
  against every condition the vehicle enforces; it simply re-checks and
  re-applies when the status shows enabled again.

## As Is — car-side checks still needed

None of the following has been observed on hardware:

1. **Client gate on `getSockAddress`.** The system-bus SensorFramework service
   checks the calling process before handing out a socket address (the check
   involves the process executable and a connection counter). Confirm that
   `nwr_startstop_service` is accepted on the target firmware; if not, the
   service will log `getSockAddress failed` and back off. This is the first
   thing to check on a unit.
2. **Bus names, paths and signatures.** Verify the service/object/interface
   names above and the peer `setSignals`/`registerFor`/`getSignals` calls on the
   exact firmware. A wrong name shows up as a D-Bus error in the journal or
   process output.
3. **Signal IDs and payloads.** Confirm `0x27` is the Start-Stop button press
   signal with one-byte `1`/`0`, and `0x209` is `SORTIE_PUSH_STT` with first-byte
   status values `0..3`.
4. **Real feedback timing.** Check that a pulse changes the status to `1`
   within the 5 second window, that the 200 ms release is long enough for the
   vehicle to register a press, and that the retry/backoff numbers are kind to
   the car. They are initial conservative values, not tuned measurements.
5. **Startup grace.** Check that 30 seconds after the watcher's start is after
   the vehicle blocks are awake on the target unit, and that the stock
   application is not still initialising at the same moment.
6. **Coexistence with the stock Drive application.** Running both the stock
   app and this watcher at once should be checked; both use the same button
   signal and status. The stock app has its own user-driven Start-Stop flow,
   and the interaction has not been tested.
7. **Setting off and deselection.** Confirm that turning the switch off stops
   any pulse, closes the connection and leaves Start-Stop alone, and that
   uninstall/deselecting removes the unit and binary cleanly.

Until those are checked on a vehicle, treat the feature as experimental and
do not rely on it for driving decisions.
