# comfort-warmup

**Comfort warm-up.** The switch on the tool's core page
([`nacwavereborn-core`](../nacwavereborn-core/)) turns a small background watcher
on and off. When it is on, and the engine is cold and the cabin is asking for
heat, the watcher presses the climate panel's own **OFF** and switches the air
inlet to **recirculation**; when the engine has warmed up it puts the climate
back into **AUTO**.

It automates a winter habit: instead of the driver turning the blower off by hand
until the gauge moves, the watcher does it, through the same controls the driver
would touch, and gives the climate back once there is warm air to give.

The setting is owned by the core feature: its row, switch, state files and D-Bus
action belong there. This feature owns only the watcher and the car-side logic.
Installing it alone changes nothing on the car while the switch is off.

> **As Is — not tested on hardware.** The logic is host-tested and the service
> builds for the target, but this has never run on a head unit or a vehicle. The
> signal ids, the coolant encoding and the climate commands are hypotheses for
> the firmware it was written for (`21.08.87.32`, NAC Wave 2). Read
> [`docs/DESIGN_NOTES.md`](docs/DESIGN_NOTES.md) before using it on a car.

## What is here

| path | what it does |
|---|---|
| `src/service/nwr_warmup_logic.{h,c}` | the thresholds, the encodings and the state machine in plain C: no D-Bus, no target |
| `src/service/nwr_warmup_service.c` | the watcher: reads the core setting and the vehicle signals through SensorFramework, presses the climate buttons, reads the climate state best effort |
| `install/nwr-warmup.service` | the systemd boot unit the installation writes for the watcher |
| `tests/nwr_warmup_logic_test.c` | host-side unit tests for the logic |
| `docs/DESIGN_NOTES.md` | the state machine, the signals, the encodings, safety choices and the checks still needed on a vehicle |
| `VERSION` | the feature's own version, shown in the core page's versions view |

The core feature's [`nwr_state`](../nacwavereborn-core/src/service/nwr_state.h)
module supplies the state-file format. The watcher reads the same files as the
page; nothing writes to the car's own storage at runtime.

## How it behaves

1. While the setting is off, the watcher does nothing and does not connect to
   the vehicle signals. It polls the setting (`/var/volatile/nwr/warmup`,
   falling back to `/opt/nac_wave/config/warmup`) once a second.
2. With the setting on it connects to SensorFramework and reads the engine
   coolant temperature, the outside temperature and the engine speed.
3. When the engine runs, the coolant is below **45 °C** and the cabin asks for
   heat (the setpoint at least **8 °C** above the outside, or, when the setpoint
   is not readable, simply a cold outside), it presses the climate **OFF** and,
   after a moment, switches the air inlet to **recirculation**.
4. Once the coolant reaches 45 °C it presses **AUTO** and goes back to watching.
   It acts **once per engine run**: a driver who turns the blower back on is not
   fought, and stopping the engine arms it again.
5. Safety: an unknown or implausible temperature means "do nothing"; if it stays
   engaged too long it hands the climate back to AUTO; and turning the setting
   off while it is engaged also hands the climate back.

## Build and host tests

The logic has no GLib or target dependency, so it is tested on a computer:

```sh
cc -std=c11 -Wall -Wextra -Werror -O2 \
  features/comfort-warmup/src/service/nwr_warmup_logic.c \
  features/comfort-warmup/tests/nwr_warmup_logic_test.c \
  -o /tmp/nwr_warmup_logic_test && /tmp/nwr_warmup_logic_test
```

The service itself builds on the host with GLib/GIO and the core state module:

```sh
cc -std=c11 -Wall -Wextra -Werror -O2 $(pkg-config --cflags --libs gio-2.0) \
  features/comfort-warmup/src/service/nwr_warmup_service.c \
  features/comfort-warmup/src/service/nwr_warmup_logic.c \
  features/nacwavereborn-core/src/service/nwr_state.c \
  -o /tmp/nwr_warmup_service
```

`--print` reports the setting the watcher would read, without touching the
signals:

```sh
/tmp/nwr_warmup_service --session-dir /tmp/nwr-session \
  --default-dir /tmp/nwr-config --print
```

`--probe` is the first-hardware-session aid: it reads and prints the **raw**
coolant, outside and engine-speed values and the climate reads, and presses
nothing, so the coolant offset and the climate service's object path can be
pinned down without a rebuild.

Cross-build commands and the installer's build step are in
[`../../BUILDING.md`](../../BUILDING.md).

## Installing

Choose `comfort-warmup` in `./install.sh` (it is on by default) or pass it with
`--features`. The unit side copies the binary to
`/opt/nac_wave/bin/nwr_warmup_service`, writes the systemd unit to the root
filesystem's own partition, links it into `basic.target.wants`, writes
`warmup=1` as the configured default and starts the watcher. Deselecting the
feature removes the unit and binary and writes `warmup=0`; `--uninstall` also
removes the configured defaults, installed-features list, session state, version
and library. See [`install/README.md`](../../install/README.md).

## What is not done

- **Hardware and vehicle testing.** Nothing here has been observed on a head
  unit, on a car or in a moving car.
- **The coolant encoding and the climate commands.** The ids (~`0x148` coolant,
  ~`0x127` engine speed, ~`0x51`/`0x41`/`0x45` climate presses) and the `- 40`
  coolant offset are hypotheses for this firmware; `--probe` settles them on the
  first unit.
- **The climate service's object path** for the state reads, and the cabin
  setpoint encoding.
- **Coexistence with the car's own behaviour.** The air-quality (AQS) automatic
  recirculation and the anti-fogging strategy can override the inlet choice; how
  they coexist with this watcher has not been seen.
