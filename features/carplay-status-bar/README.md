# carplay-status-bar

The **reduced status bar** shown while CarPlay is on top of the head unit's
screen: the outside temperature on the left, the climate quick controls in the
middle and the clock on the right.

The bar is a rearrangement of what the stock strip already has, not a
replacement of it:

- **the cabin's air state stays the stock panel's own** — recirculation, A/C or
  its maximum, the automatic mode, the fan speed and where the air goes. The
  bar loads the same panel the stock strip loads and crops it to its
  pictograms, so those pictograms are exactly the unit's own, with the unit's
  own logic behind them. Nothing about them is reimplemented or restyled.
- **the cabin temperatures and their quick controls are ours.** The stock panel
  cannot be resized or re-laid out from outside, so its two numbers are drawn
  again — from the same climate service the stock panel reads — in narrower
  cells, and the warmer / cooler buttons the stock strip does not have are put
  around them.
- **the outside temperature and the clock are drawn from the platform's own
  handlers**, the same ones the stock groups use. The reduced strip's
  temperature is redrawn at the cabin size and moved to the left, and it
  carries no clock at all, so one is added on the right.

![The CarPlay status bar](docs/status-bar.png)

*The strip as it is meant to look: the outside temperature and its ice warning
on the left, the two cabin temperatures with their warmer / cooler controls
around the unit's own air-state pictograms, and the clock on the right.*

This is a feature of its own: installing it changes nothing, and the bar only
draws itself once it is switched on from the tool's core page
([`nacwavereborn-core`](../nacwavereborn-core/)).

The wide status bar of the application screens is **not** part of this feature
and is not touched. This bar exists only while CarPlay is on top, so it is never
combined with an application screen.

## Status

The bar itself is written. It has **not been put in place on a car** and has
**never run on hardware**.

- `src/qml/CarPlayStatusBar.qml` — the strip: the outside temperature and its
  ice warning, the clock, the cropped stock climate panel and the two quick
  controls around it. It takes the stock elements it stands in for as
  properties, so the host that places it decides what is hidden while it is on
  screen.
- `src/qml/TemperatureControl.qml` — one zone: the warmer chevron, the cabin
  temperature of that zone and the cooler chevron, with the climate screen's
  press-and-hold behaviour and its "open the climate screen" tap.
- `src/qml/DottedSeparator.qml` — the divider the stock toolbar uses between a
  group and what follows it.

## How it works

- **The cabin air state** comes from the stock climate panel itself: the same
  group source the stock strip loads, cropped to its pictograms and placed where
  the stock strip has them. The unit's own logic keeps it fed.
- **The cabin temperatures** come from the climate service — the same source
  the stock panel reads — with the service's own meaning for every value
  (`-1` off, `0` minimum, `100` maximum, otherwise the value), and the
  platform's own wording for the two ends.
- **The quick controls** run what the climate screen runs:
  `ClimateApi.frontLeftTemperature` / `frontRightTemperature` with
  `temperatureUp` / `temperatureDown` and the platform's press types, so press
  and hold repeats.
- **The outside temperature and the clock** come from the status line's own
  handlers: the outside temperature handler (available, value, unit, ice
  warning) and the time handler, with the unit and the time wording taken from
  the platform's own translated labels.
- **The enable state** is read from two plain text files (a session one in
  memory and a configured default); neither present means off, which is what a
  fresh installation does.

## What is not done

- **The way the bar is put in place** is written, but has not been seen on a
  unit: the installation (`install.sh` at the repository root, `install/`) puts
  the bar over the unit's own CarPlay status bar screen and hands it the two
  stock elements it stands in for, so it can hide them while it is on screen and
  put them back the moment it is switched off. The block is
  `install/statusbar.block.qml`; `install/README.md` lists what still has to be
  checked on a car.
- **The state channel.** QML reads files but does not write them, so the switch
  on the core page needs the tool's own core service to change the state. The
  service is written (see the core feature); how it is started on a car is part
  of the same installation step.
- **A few in-place checks**, listed in the design notes: the crop of the stock
  panel, the translation contexts and the climate API's module in the status
  bar's own context.
- **Any hardware test.** Nothing here has been seen on a NAC.

## Credits

- [NAC UNCHAINED](https://github.com/Omelnyk55/nac_unchained) — its
  `03_True_Fullscreen` module shows what can be put in place on this platform
  and how to do it reversibly, and its cluster modules are what this tool's
  other features follow.
- [NAC UNCHAINED, `cluster-modules-10-12`
  branch](https://github.com/iharkh/nac_unchained/tree/cluster-modules-10-12) —
  the same project's cluster modules, which this tool's other features follow.
- [open-my-nac](https://github.com/ludwig-v/open-my-nac) — how a unit gets
  rooted in the first place, which every feature here assumes.
- The bar itself is written from the head unit's own status bar screen
  definitions, its climate screen's own temperature control and the interfaces
  they expose to QML.
