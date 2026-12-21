# nacwavereborn-core — design notes

## What this is

The tool's own page: a row per installed feature that has something to switch,
plus the version. The CarPlay status bar
([`carplay-status-bar`](../carplay-status-bar/)) is the first row, Auto
disable Start-Stop ([`startstop-disable`](../startstop-disable/)) the second and
Comfort warm-up ([`comfort-warmup`](../comfort-warmup/)) the third; everything
the tool gains later goes here too. This core feature owns the settings, rows and
switches; `startstop-disable` and `comfort-warmup` own the watchers that act on
the second and third ones.

The page opens from the Connected Apps screen of the head unit, in the place the
MirrorLink entry used to have. The tool's entry is called **NacWave Reborn**.

## The state contract

Every feature of the tool is switched through two plain text files of its own:

| file | what it is |
|---|---|
| `/var/volatile/nwr/<key>` | the session state -- memory only, gone on reboot |
| `/opt/nac_wave/config/<key>` | the configured default, left by the installer |

Both hold one line, `<key>=1` or `<key>=0`. `statusbar` is the CarPlay status
bar and `startstop` is Auto disable Start-Stop (see
[`startstop-disable`](../startstop-disable/)). The session state wins, the
configured default is the fallback, and neither file present means **off**.

The installer leaves the configured default at `1` for a feature that is
installed, so installed features start switched on; a unit with neither file
present is off. The session state can be switched off on the page without
touching the configured default, and a reboot returns to the default.

Why it is built this way:

- **Nothing is written to the car's own storage at runtime.** The session state
  lives in memory, so a reboot returns every feature to the configured default.
  A tool that wrote a car's flash on every switch would risk the unit for no
  reason.
- **The same file is the only thing the readers need.** A feature reads it with
  a plain file read, so a feature never has to be running for the state to be
  readable, and a missing or unreadable file degrades to "off" rather than to
  something undefined.

## The core service

The state is written by the tool's own service, built from this feature's source
and started by the installation:

| | |
|---|---|
| program | `src/service/nwr_core_service.c`, on GLib's GDBus, which the unit already has |
| service name | `NacWaveRebornService` -- the name a screen passes to the platform's service client |
| bus name | `com.nacwavereborn.Service`, on the system bus |
| interface | `continental.services.INacWaveRebornService` |
| object path | `/com/nacwavereborn/Service`, and `/` for a client that uses the root |
| status-bar API | `getStatusBarEnabled() -> b`, `sltSetStatusBarEnabled(i)`, signal `SgnStatusBarEnabledChanged(b)`, property `statusBarEnabled` (read-only) |
| Start-Stop API | `getStartStopDisableEnabled() -> b`, `sltSetStartStopDisableEnabled(i)`, signal `SgnStartStopDisableEnabledChanged(b)`, property `startStopDisableEnabled` (read-only) |

**Why a service at all.** QML reads files but does not write them, and the only
channel a QML screen has to something that can write is the service client the
unit's own screens use. The names follow the unit's own services -- `get...` for
a value, `slt...` for an action, `Sgn...` for a signal -- so that client treats
this one like any other.

**The service keeps the file in step.** Every change goes to the session state
file at once. That is what makes the features independent of it: they read the
file themselves, so a feature's state is readable with the service down, and the
service is only needed to *change* the state.

**How it is found.** The platform's client resolves a service it does not know
through the unit's own service descriptors, so the installation adds
`src/service/NacWaveRebornService.xml` beside them (the unit keeps its own under
`/usr/share/ovip/AppFwk`). The descriptor declares the name, the interface and
the bus of the table above. The program itself is started by the installation,
not by the descriptor.

### What is still to check on the car

1. Whether the platform's client needs the descriptor at all, or connects by
   name on its own.
2. Whether the unit's bus policy lets this bus name be owned. The unit's own
   services are on the system bus and it may hold a policy file for them.
3. The exact casing the client passes to the bus for a method name. The
   interface here is named the way the unit's own are; one line changes it.
4. Whether a descriptor's `filepath` is used by the framework -- started, or
   loaded as a plugin. This service is a program, not a plugin, so the
   installation starts it either way.
5. **Starting it at boot.** On this firmware the root filesystem is read-only
   with a memory layer over it, so a boot hook means writing the root
   filesystem's own partition -- the same kind of write the installation
   already makes for the screens. The installation writes
   `etc/systemd/system/nwr-core.service`, links it into `basic.target.wants`
   and starts it once; whether the unit's own startup picks that unit up has not
   been seen on a car. After a reboot the configured default (or any surviving
   session file) governs until the service is running.

### If the descriptor route does not work

Two fallbacks, in order of preference: whether this Qt build can write a file
from QML at all (if it can, the page writes the session state itself and no
service is needed to switch anything), and a daemon started by the installation
with a channel of its own to the page. Both have more moving parts than the
service above, which is why the service is the design.

## The page

A **secondary screen**, so it carries the system's own chrome rather than a
control of our own. From the head unit's own secondary-screen definitions:

| part | geometry |
|---|---|
| top bar | `dpiPx(55)` high in the status-bar background colour, a row with `dpiPx(20)` spacing |
| close button | `dpiPx(80)` wide, the back arrow centred, a dotted vertical separator at its right |
| title | uppercased, `font2` at 31 px with 1.5 px letter spacing, in the title colour (`#058fe6`) |
| bar line | the usual one pixel line at the bottom of the bar |

Pressing the back arrow raises `closeRequested()` instead of closing directly.
The page therefore works both as a screen of its own -- where the installation
wires that signal to the platform's close -- and as something shown over the
screen that opened it, where the host simply hides it.

### The rows

The rows have the shape the system's own list rows have:

| part | geometry |
|---|---|
| row | `dpiPx(85)` high |
| name | `dpiPx(20)` from the left, vertically centred, `font1` 26 px in the primary label colour |
| separator | one pixel, the theme's secondary line colour, at the bottom of the row |
| right side | a `dpiPx(130)` slot, `dpiPx(20)` from the right |

The right slot is exactly as wide as the system's switch, so a plain value lines
up with the switch's own labels.

### The switch

The two-state switch the system's settings and drive screens use, so the page
reads as part of the system:

| part | geometry |
|---|---|
| area | `dpiPx(130)` x `dpiPx(40)` |
| labels | `OFF` 10 px in from the left, `ON` 10 px in from the right, `font1` 20 px; the active one is bold and in the primary label colour, the other in the secondary one |
| line | one pixel, at the bottom of the labels |
| indicator | `dpiPx(10)` high, half the width, under the active side, in the theme's own switch colour |

### The rows of 0.4.0

| row | what it does |
|---|---|
| `CarPlay new statusbar` | switches the CarPlay status bar on and off. While it is off the stock bar is exactly as it was |
| `Auto disable Start-Stop` | switches the Start-Stop watcher on and off. The watcher itself lives in [`startstop-disable`](../startstop-disable/); this row only owns the setting |
| `Comfort warm-up` | switches the Comfort warm-up watcher on and off. The watcher itself lives in [`comfort-warmup`](../comfort-warmup/); this row only owns the setting |
| `NWR version` | opens the versions view. It carries no value of its own: the right side is the system's own information mark (the `i in a circle` its list rows end with), and the row's name is tappable too |

An installed feature's row appears because its name is in
`/opt/nac_wave/config/features`; installed features start with their switch on.
A feature that is not installed contributes no row, and neither file present
means off.

### The versions view

The last row opens a second view in the same page frame — the same top bar and
trame, the title changing to `NWR version`, the back arrow returning to the
rows. It lists one row per entry:

| part | where it comes from |
|---|---|
| the name | the entry's display name in `/opt/nac_wave/config/versions` |
| the version | the same file, right-aligned in the row's right slot |

That file is written by the installation from the `VERSION` file each feature
carries in its source directory. It holds the core first and then every feature
that was installed, one `key`/`name`/`version` line each; a feature that was not
installed has no line, because there is nothing of it on the unit to report. A
feature that has nothing to switch -- the music library, the cluster navigation
observer -- is listed here all the same: this view is about what is installed,
not about what is switchable. The view is therefore the honest answer to “which
versions are on this unit?” -- and, because the core and a feature can be
updated separately, the place a drifted pair is noticed.

The list can grow past the screen as the tool gains features, so it scrolls the
way the system's own lists do: the up/down arrows at the right (the same
`SpinnerButtons` the Drive app's list uses) and the thin scroll indicator on the
far right, both shown only while the entries do not all fit.

The columns, sizes and the phone-side of the tool are out of scope here; this is
the frame the later rows are added to.

## The entry

The Connected Apps screen of the head unit has a row of entries. The tool's
entry takes the place of MirrorLink's:

- it is built like the entries next to it -- the same button, the same
  `dpiPx(165)` x `dpiPx(90 + 30 + 10)` slot, the same 90 px icon area, the same
  one pixel separator and label -- so the row looks untouched and the
  neighbouring entries do not move;
- its icon is 120 x 90 with its ink centred like the others, and ships in the
  three states the theme resolves from the base name by its own suffix rules
  (`nwr`, `nwr_click`, `nwr_disable`), so the pressed state of its neighbours
  has a match;
- MirrorLink is **not** hard-hidden. It is hidden only while the tool's entry is
  there, so a unit without the tool keeps the stock entry and the stock
  behaviour.

The entry raises `activated()`; what opens the page is the same installation
step.

## The version

Every feature carries a `VERSION` file in its own directory — `VERSION` for the
core, one for each feature — and the installation copies the one belonging to
each feature it installs into `/opt/nac_wave/config/versions`, together with the
feature's display name. The versions view reads that file, so what it shows is
what is actually on the unit and cannot drift from the release: the core first,
then the features that are installed, each with its own version. A feature that
is not installed is not in the file at all.

Splitting the version per feature is the point: the core can stay behind while a
feature is updated, and the versions view is where that is seen without opening a
terminal. The earlier page showed a single number, which could not tell the two
apart.

## What this feature does not do

- It writes nothing to the car's own storage at runtime.
- It does not change anything on the Connected Apps screen except the entry it
  is placed in (see the entry above).
- It does not touch any other feature's behaviour: a feature reads the state
  itself and does what it does with it.

## Open items

1. **Starting the service on a car**, and whether the descriptor is needed at
   all. See "The core service": the checks listed there are what decides it, and
   the two fallbacks if the descriptor route does not work.
2. **Putting the entry in place**, and where the page's components are placed so
   that the screen that hosts the entry can load them. The installation writes
   those marked blocks and files and has been exercised on a host; loading them
   on a car is still to be seen.
3. **Showing the page**: as a screen of its own (in which case the platform's
   close is wired to `closeRequested()`) or over the screen that opened it (in
   which case the host hides it). Both work with the same page.
4. **The page's own translation context.** The row names are literal for now;
   if the tool is translated later, they move to the platform's translation
   mechanism.
5. **No hardware test.** Nothing here has run on a NAC.

## Provenance

Written from the head unit's own screens: their row, switch and
secondary-screen definitions, the shape of their Connected Apps row and their
button, and the interfaces they expose to QML.
