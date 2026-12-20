# carplay-status-bar — design notes

## What this is

The reduced status bar shown while CarPlay is on top: outside temperature,
climate quick controls, clock. It replaces the stock bar only in that state; the
wide bar of the application screens is a different screen and is not touched.

The feature is deliberately inert: installing it changes nothing on screen. The
bar draws itself only while it is enabled, and enabling it is the job of the
core page ([`nacwavereborn-core`](../nacwavereborn-core/)).

## What is stock here and what is ours

This matters, because it decides what the feature has to keep true.

| part of the strip | whose | why |
|---|---|---|
| the cabin's air state: recirculation, A/C or its maximum, automatic mode, fan speed, airflow position | **the unit's own**, shown as it is | the stock climate panel renders it, and the panel's logic is the unit's own. The bar loads the same panel and crops it to its pictograms, so nothing about the air state is re-drawn, re-coloured or re-decided here |
| the cabin temperatures | ours, from the stock service | the stock panel cannot be resized or re-laid out from outside, and the numbers have to sit next to the buttons that change them |
| the warmer / cooler controls | ours | the stock reduced strip has no temperature controls |
| the outside temperature and its ice warning | value and unit from the stock handlers, drawn here | the stock group's size and place cannot be changed from outside, and the reduced strip's own temperature is at the wrong size and in the wrong place |
| the clock | from the stock time handler, drawn here | the reduced strip has no clock |

So the rule for later work: **the air state is the unit's, everything around it
is ours.**

## Where the data comes from

### The outside temperature and the clock

Both come from the status line's own handlers, the ones the stock groups are fed
from:

| handler | what it gives |
|---|---|
| `temperatureHandler` | `isAvailable`, `tempValue`, `isFahrenheit`, `isIceWarning` |
| `timeHandler` | `isTimeAvalaible`, `hours`, `minutes`, `extension` |

The unit and the time wording are taken from the platform's own translated
status line labels (the same keys its own temperature and time groups use, with
the status bar's translation context), so the bar follows the car's language,
its °C/°F setting and its 12/24-hour setting without a preference of its own.

### The cabin state

**The air state** is not read by this feature at all: the stock climate panel is
loaded here and renders it, so the panel's own logic reads the service and
decides what to show. The bar only crops it.

**The cabin temperatures** are read from the same service the stock panel reads,
so the two always agree:

| | |
|---|---|
| service | `ClimateHMIService` |
| interface | `continental.services.IClimateHMIService` |
| read once | `initializeStructuredata()` and the temperature getters |
| refresh | the service's own temperature change signals |

The values keep the service's meaning: `-1` off (nothing is shown), `0` minimum,
`100` maximum (both shown in the platform's own wording), otherwise the value.

### The quick controls

Pressing a chevron calls the climate screen's own API --

```
ClimateApi.frontLeftTemperature.temperatureUp(CommonTypes.PressType_Pressed)
ClimateApi.frontLeftTemperature.temperatureUp(CommonTypes.PressType_UnPressed)
```

and the same for `temperatureDown`, `frontRightTemperature` and the rest. Press
and release are separate calls on purpose: that is how the climate screen gets
press-and-hold repetition, and doing it the same way makes the bar behave like
the panel it mirrors.

Tapping a cabin temperature opens the climate screen through the same service,
which is what the stock strip's own temperature offers (its button lives inside
the climate panel, and that part of the panel is cropped away here).

## Geometry

The strip is the reduced one: 800 x 25.

The stock strip's row is 100 px of outside temperature, 110 of navigation, 60 of
source, 320 of climate, 60 of notifications and 150 of time. The climate panel is
therefore the 320 px at **270..590**, and its middle -- the pictograms -- is the
190 px in the centre of that panel, at **335..525**.

| part | geometry |
|---|---|
| the pictograms | the stock panel cropped to 190 px, at 335..525 -- i.e. exactly where the stock strip has them |
| a quick control | 32 px button, 6 px gap, 36 px temperature, 6 px gap, 32 px button (112 px), full strip height |
| the two dividers | the theme's three-dot line, natural size, 8 px clear of the crop and of the temperature cells |
| outside temperature | left inset 10, vertically centred; `font3` 22 px with the unit at 11 px, in the muted `colortime`; the ice warning 15 px, 6 px to its right |
| clock | right inset 10, vertically centred, `font3` 22 px, same muted colour |

The whole climate block is therefore **204..656**, centred on the stock panel
(430) rather than on the strip: the pictograms do not move, and the buttons and
numbers gather around them. The stock strip spreads the same information over
the full width; this bar keeps the part that is read at a glance together, next
to the controls for it.

## The chevrons

The stock climate pictograms (`picto_clim_increment` / `picto_clim_decrement`
from the theme) coloured with a colour overlay to the two dot colours of the
climate screen's own temperature control -- warm `#de0000`, cool `#15bee9` --
and drawn at 65 % opacity so they stay secondary to the number they flank.

The colour is applied at runtime rather than baked into copies of the
pictograms: the theme's artwork stays the theme's, and the bar follows it if the
theme changes. The feature's preview uses the baked variants, which is a
convenience of the preview, not something this feature ships.

## Enabling the bar

Two plain text files, each one line, holding `statusbar=1` or `statusbar=0`:

| file | what it is |
|---|---|
| `/var/volatile/nwr/statusbar` | the session state -- memory only, gone on reboot |
| `/opt/nac_wave/config/statusbar` | the configured default, left by the installer |

The session state wins, the configured default is the fallback, and neither file
present means **off** -- so a unit that has the feature in place but was never
switched on looks exactly like a stock unit.

The bar reads them with a plain file read (`XMLHttpRequest` on a `file://` URL)
every couple of seconds and at start-up. QML reads files but does not write
them, so the writer is the tool's own core service, which is part of the core
feature; see its design notes for the contract and for what serves it.

Nothing is written to the car's own storage at runtime: the session state lives
in memory, and a reboot returns every feature to its configured default.

## How it is meant to be put in place

The head unit's CarPlay status bar is a screen of its own, defined in the
firmware's UI data. The bar is added to that screen rather than replacing it:
the tool's installation inserts a marked block that

1. places this component over the strip,
2. hands it the two stock elements it stands in for (the climate slot and the
   outside-temperature slot), and
3. leaves everything else alone.

Whatever the block does not enable is untouched: while the feature is off, this
component is not shown and the stock elements are left visible exactly as the
stock screen set them up. Removing the block returns the stock screen.

The block, the backup and the apply / status / uninstall commands are part of the
tool's installation, written next. Nothing in this feature writes to the car's
storage by itself.

## What this feature does not do

- It does not reimplement, restyle or re-decide the cabin's air state: that is
  the unit's own panel, cropped.
- It does not touch the wide status bar of the application screens.
- It does not touch the CarPlay session, the video path or the iPhone side.
- It writes nothing to disk and performs no NAND write.

## Open items

1. **The crop.** The bar assumes the stock climate panel is the 320 px of its
   slot and that its pictograms are the 190 px in the middle. It reads the
   loaded panel's own width for the centring, but the 320 px fallback and the
   190 px are the stock row's numbers and are worth confirming on the car.
2. **The translation contexts.** The temperature unit, the time wording and the
   two ends of a temperature scale use the platform's own status line keys with
   the status bar's translation context. If a wording falls back to its key on
   the car, the context is the one thing to adjust.
3. **The climate API surface.** The quick controls call the climate screen's own
   temperature API through the `ClimateApi` module (which the firmware installs
   system-wide, so any application can import it) and pass the press types from
   the platform's common enum module. Both are worth confirming in the status
   bar's own context on the car.
4. **The state channel.** See the core feature's design notes: the switch needs
   the tool's own core service to change the state, and until it is running the
   bar follows the configured default only.
5. **How the bar behaves with a missing or slow climate service.** The air state
   is the stock panel's business; the two temperatures start empty and fill in
   when the service answers. What is shown in the meantime is a design decision
   not yet taken.
6. **No hardware test.** Nothing here has run on a NAC.

## Provenance

Written from the head unit's own status bar screen definitions, its climate
screen's own temperature control and the interfaces it exposes to QML (the
temperature and time handlers, the climate service and its panel source, the
climate API). The idea for the feature -- and the approach of putting something
in place reversibly, with a backup and an uninstall -- comes from NAC UNCHAINED
(https://github.com/Omelnyk55/nac_unchained), in particular its
`03_True_Fullscreen` module.
