# comfort-warmup — design notes

## What this is

**Comfort warm-up** is a switch on the core page
([`nacwavereborn-core`](../nacwavereborn-core/)) that turns on a small background
watcher. While it is on, and the engine is cold and the cabin is asking for
heat, the watcher presses the climate panel's own **OFF** and switches the air
inlet to **recirculation**; when the engine has warmed up it puts the climate
back into **AUTO**.

The point is the habit it removes: in winter the climate blows cold air until
the engine warms up, so the driver turns the blower off by hand and turns it
back on when the gauge moves. This does that by itself, through the same
controls the driver would touch.

It is deliberately narrow: it presses the unit's own buttons, it never holds one
down, and with the switch off it does nothing at all.

**Status: As Is — not tested on hardware.** The logic is host-tested and the
service is built for the target, but none of this has run on a car. The signal
ids, the encodings and the climate commands are written from the unit's own
signal registry and are hypotheses until checked on a unit (see the last
section).

## Ownership

The switch, its row, its state files and its D-Bus action belong to the core
feature, like the other two switches. This feature owns the watcher and the
car-side logic. The state key is `warmup`, stored in the core's usual pair of
files:

| file | meaning |
|---|---|
| `/var/volatile/nwr/warmup` | session state, memory only, gone on reboot |
| `/opt/nac_wave/config/warmup` | configured default, left by the installer |

## The signals it reads

All of them are on the unit's vehicle signal layer (`SensorFramework`), read
through the same peer connection the Auto disable Start-Stop watcher already
uses. The ids are the ones the unit's own climate and vehicle applications use
on this firmware (`21.08.87.32`, NAC Wave 2).

| what | id | encoding |
|---|---|---|
| engine coolant temperature | `SIG_ID_TEAU` `0x148` | `°C = raw − 40` |
| filtered outside temperature | `SIG_ID_T_EXT_FILT` `0x14a` | `°C = (raw >> 1) − 40` |
| engine speed | `SIG_ID_REGIME_MOTEUR` `0x127` | `> 0` means the engine runs |
| cabin temperature setpoint | `SIG_ID_VAL_CONS_TEMP_AVG/AVD` `0x215` / `0x217` | to confirm (see below) |

Notes:

- The coolant encoding is a plain offset. The unit's newest comfort frame
  (`0x0F6`, byte 1) is the one the previous generation used too, where the
  offset was `− 39`; the newer documentation says `− 40`, which is also the
  standard OBD-II PID `0x05` value. A one-degree difference does not matter at
  the 45 °C threshold this feature uses, so `− 40` is the default and the scale
  stays configurable.
- The setpoint is the one real uncertainty: it may be reachable as a signal
  (`SIG_ID_VAL_CONS_TEMP_AVG`, whose encoding is not confirmed) or through the
  climate service on the bus. Until it is confirmed the watcher falls back to
  "it is cold outside" (a configurable outside-temperature ceiling) instead of
  the setpoint-to-outside comparison. Both are documented in the service.

## The signals it writes

The unit's own climate panel presses buttons through the signal layer; the
watcher sends the same presses, one short pulse each (the same construction the
Start-Stop button uses: `setSignals([ (id, 0, [1]) ])` then `[0]`):

| what | id |
|---|---|
| climate **OFF** | `SIG_ID_DMD_PUSH_OFF` `0x51` |
| air inlet to **recirculation** | `SIG_ID_DMD_ENTREE_AIR` `0x41` |
| climate **AUTO** | `SIG_ID_DMD_AUTO` `0x45` |

The OFF is the panel's own OFF button, not "blower to level 0": it is a separate
command and is what the driver presses.

## The decision state machine

Pure C, no D-Bus, no target — `src/service/nwr_warmup_logic.{h,c}`, host-tested
by `tests/nwr_warmup_logic_test.c`.

Inputs each step: the setting, whether the engine runs, the coolant and outside
temperatures, the setpoint, and (best effort) the current blower and
recirculation state. Outputs: at most one of `OFF`, `RECIRC`, `AUTO`, or
nothing.

| phase | what happens |
|---|---|
| `IDLE` | waiting. With the setting on, the engine running and a cold start (`coolant < 45 °C`, `setpoint − outside ≥ 8 °C`, both known, and the feature not yet acted this run), the watcher enters `ENGAGING` and sends `OFF` |
| `ENGAGING` | after a short gap, sends `RECIRC`, then enters `ENGAGED` |
| `ENGAGED` | does nothing until the coolant reaches the warm threshold, then sends `AUTO` and returns to `IDLE` |

Rules that keep it safe:

- **One action per engine run.** Once it has pressed OFF it will not do it again
  in the same run, so a driver who turns the blower back on is not fought; the
  latch clears when the engine stops.
- **It respects the driver.** After a settle delay, if the blower has been
  turned on or the recirculation turned off by someone else, the watcher backs
  off and stays off for the rest of the run. If the state is not readable at all
  this check is skipped (fail-open) and it simply finishes when warm.
- **A cap.** If it stays `ENGAGED` longer than a generous limit, it hands the
  climate back to `AUTO` and stops — so a lost sensor cannot leave the cabin
  with the blower off.
- **Fail-safe on bad data.** `0xFF` or an implausible temperature (`−40…150 °C`)
  means "unknown": the watcher does nothing. Where the setting is turned off
  while it is engaged, it hands the climate back to `AUTO` so the driver is not
  left with a silent cabin.

Timings live in `nwr_warmup_logic.h`.

## Reading the current climate state

The core service on the system bus (`com.ovip.hmi.ClimateHMIService`,
`continental.services.IClimateHMIService`) exposes the climate state as
read-only getters (`getClimAirFlowlevel`, `getstClimairRecycling`,
`getClimTempvalueFrontleft`, `getClimActivation`, …), and the widest climate
application reads the panel's own state through it. It has no setters — the
control path is the signal layer above.

Reading that service from C needs its object path, which is not documented in
what this feature was written from; it is therefore a command-line option
(`--climate-path`, defaulting to the bus name written as a path) and the service
treats every read as best effort. If the reads never answer, the watcher still
does its job (the state is only used for the driver-respect check); the effect
is only that it cannot tell a driver's change from its own.

## Command line

```
nwr_warmup_service [--session-dir DIR] [--default-dir DIR]
                   [--climate-path PATH] [--coolant-offset N] [--session-bus]
                   [--print] [--probe]
```

`--print` reports the setting and exits. `--probe` does not control anything: it
reads the setting and, with the setting on (or forced), prints the **raw** coolant,
outside and engine-speed values and the climate reads, so the scaling and the
object path can be pinned down during the first hardware session. `--coolant-offset`
warms the raw coolant offset without a rebuild.

## As Is — the car-side checks still needed

None of the following has been observed on hardware:

1. **What `SIG_ID_TEAU` delivers.** Whether it is the raw `0x0F6` byte 1 and the
   `− 40` offset holds — `--probe` and, if available, an OBD-II PID `0x05`
   cross-read settle it in one session.
2. **The climate commands.** Whether `DMD_PUSH_OFF` / `DMD_ENTREE_AIR` /
   `DMD_AUTO` are momentary presses or levels, their payload length, and whether
   the car accepts them from our process at all (the sensor layer's client gate,
   the same open question the Start-Stop watcher has).
3. **The climate service's object path**, for the current-state reads.
4. **The cabin setpoint encoding** (`SIG_ID_VAL_CONS_TEMP_AVG`), or a working
   read through the climate service; until then the outside-temperature
   fallback is used.
5. **The car's own overrides.** The air-quality (AQS) automatic recirculation
   and the anti-fogging strategy can override the inlet choice; how they coexist
   with this watcher has not been seen.
6. **The ids are firmware-specific.** The signal registry differs between
   firmwares; these ids are for `21.08.87.32` only.

Until these are checked on a vehicle, treat the feature as experimental.
