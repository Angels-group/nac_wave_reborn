# startstop-disable

**Auto disable Start-Stop.** The switch on the tool's core page
([`nacwavereborn-core`](../nacwavereborn-core/)) turns a small background
watcher on and off. When it is on, the watcher waits for the car's screens and
vehicle blocks to come up, disables Start-Stop through the car's own Start-Stop
button signal if it is currently enabled, and keeps watching so that a later
re-enable is disabled again.

The setting is owned by the core feature: its row, switch, state files and
D-Bus service belong there. This feature owns only the Start-Stop logic and the
watcher that acts on the setting. Installing it alone changes nothing on the
car while the switch is off.

> **As Is — not tested on hardware.** The design, the host tests and the
> service build are here, but this has never run on a head unit or a vehicle,
> and no CAN or Start-Stop behaviour has been verified. Read
> [`docs/DESIGN_NOTES.md`](docs/DESIGN_NOTES.md) before using it on a car.

## What is here

| path | what it does |
|---|---|
| `src/service/nwr_startstop_logic.{h,c}` | the closed-loop decisions and timings in plain C: no D-Bus, no target |
| `src/service/nwr_startstop_service.c` | the watcher: reads the core setting, talks to SensorFramework over GDBus, sends the button pulses |
| `install/nwr-startstop.service` | the systemd boot unit the installation writes for the watcher |
| `tests/nwr_startstop_logic_test.c` | host-side unit tests for the logic |
| `docs/DESIGN_NOTES.md` | the state machine, the car-side D-Bus channel, safety choices and the checks still needed on a vehicle |
| `VERSION` | the feature's own version, shown in the core page's versions view |

The core feature's [`nwr_state`](../nacwavereborn-core/src/service/nwr_state.h)
module supplies the state-file format. The watcher reads the same files as the
page; nothing writes to the car's own storage at runtime.

## How it behaves

1. The watcher starts at boot from its own systemd unit, or is started by the
   installer, and waits out a **30 second startup grace** before connecting to
   anything. This gives the vehicle's blocks and screens time to wake.
2. It polls the setting (`/var/volatile/nwr/startstop`, falling back to
   `/opt/nac_wave/config/startstop`). If the setting is off, it does nothing and
   closes any SensorFramework connection it had.
3. With the setting on and the grace over, it asks SensorFramework's system-bus
   service for a peer socket, keeps that one peer connection open, and
   subscribes to the raw Start-Stop status `SORTIE_PUSH_STT` (`0x209`).
4. Raw status `0` means Start-Stop is enabled. Each time that state is seen,
   the watcher sends a short press/release of the stock Start-Stop button:
   signal `0x27` byte `1`, then byte `0` after 200 ms. It then waits for
   feedback and leaves raw `1` (off), `2` (blinking/unavailable) and `3`
   (invalid/transitional) alone.
5. If the status stays `0`, retries are bounded: up to three pulses in a
   burst, slow pauses between them, then a long backoff before a fresh burst.
   If the status leaves `0` — or the user turns the setting off — the loop
   resets.
6. While the setting stays on, the connection stays open so a later re-enable
   by the car or through the stock control is caught again. A lost connection
   is retried with backoff; every new connection sends a release (`0`) first,
   matching the stock application's initialisation, so a button can never stay
   held down.

## Build and host tests

The logic has no GLib or target dependency, so it is tested on a computer:

```sh
cc -std=c11 -Wall -Wextra -Werror -O2 \
  features/startstop-disable/src/service/nwr_startstop_logic.c \
  features/startstop-disable/tests/nwr_startstop_logic_test.c \
  -o /tmp/nwr_startstop_logic_test && /tmp/nwr_startstop_logic_test
```

The service itself builds on the host with GLib/GIO and the core state module:

```sh
cc -std=c11 -Wall -Wextra -Werror -O2 $(pkg-config --cflags --libs gio-2.0) \
  features/startstop-disable/src/service/nwr_startstop_service.c \
  features/startstop-disable/src/service/nwr_startstop_logic.c \
  features/nacwavereborn-core/src/service/nwr_state.c \
  -o /tmp/nwr_startstop_service
```

`--print` reports the setting the watcher would read, without touching D-Bus:

```sh
/tmp/nwr_startstop_service --session-dir /tmp/nwr-session \
  --default-dir /tmp/nwr-config --print
```

Cross-build commands and the installer's build step are in
[`../../BUILDING.md`](../../BUILDING.md). The installer always builds the core
service and adds this watcher's binary and unit when `startstop-disable` is
chosen.

## Installing

Choose `startstop-disable` in `./install.sh` (it is on by default) or pass it
with `--features`. The unit side copies the binary to
`/opt/nac_wave/bin/nwr_startstop_service`, writes the systemd unit to the root
filesystem's own partition, links it into `basic.target.wants`, writes
`startstop=1` as the configured default and starts the watcher. Deselecting the
feature removes the unit and binary and writes `startstop=0`; `--uninstall`
also removes the configured defaults, installed-features list, session state,
version and library. See [`install/README.md`](../../install/README.md) for the
full uninstall.

## What is not done

- **Hardware and vehicle testing.** Nothing here has been observed on a head
  unit, on a CAN bus or in a moving car. The timings, signal IDs and feedback
  mapping are implemented as documented but remain hypotheses until checked.
- **SensorFramework client access.** `getSockAddress` has its own client check
  on the head unit; whether this service is accepted, and which bus/object
  names this firmware uses, must be verified on the car (see the design notes).
- **Interaction with the stock Drive application.** The watcher uses the same
  button signal and status as the stock app; running both at once should be
  checked on a vehicle.
