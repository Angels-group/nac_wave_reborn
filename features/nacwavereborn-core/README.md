# nacwavereborn-core

The tool's **own page**, and the **service behind it**: the state every feature
of the tool is switched with.

The page is a settings-style screen with one row per feature -- the switch for
the CarPlay status bar and the version of the tool, for now. It opens from the
**Connected Apps** screen of the head unit, in the place the MirrorLink entry
used to have ("NacWave Reborn"). This is the entry point every feature of the
tool is switched and configured from; the status bar is simply the first row in
it.

![The Connected Apps screen with the tool's entry](docs/connected-apps-entry.png)

*Where it is reached from: the Connected Apps screen of the head unit, with the
tool's entry in the slot MirrorLink's button has, so the row keeps its four
slots and the neighbouring buttons do not move.*

## Status

The page and the service are written. Neither has **been put in place on a
car**, and nothing here has **run on hardware**.

| | |
|---|---|
| `src/qml/NwrSettingsPage.qml` | the page: a secondary screen with the system's own chrome, the rows and their switches |
| `src/qml/NwrSettingsRow.qml` | one row: the name on the left, the entry's control on the right |
| `src/qml/NwrOffOnSwitch.qml` | the system's own two-state switch |
| `src/qml/NwrEntryButton.qml` | the entry in the Connected Apps row |
| `src/qml/NwrState.qml` | the state as the screens see it: it reads the state files and calls the service |
| `src/service/nwr_state.{h,c}` | the state's own rules and its files; plain C, unit-tested on the host |
| `src/service/nwr_core_service.c` | the service itself: owns the state, writes it, answers on the bus |
| `src/service/NacWaveRebornService.xml` | the descriptor that lets the unit's own service client find the service |
| `src/assets/nwr*.png` | the entry's icon, 120 x 90, in the three states the theme resolves from the base name |
| `tests/nwr_state_test.c` | the host-side test of the state's rules |
| `VERSION` | the tool's version, shown on the page |

## How it works

- **The page** is a secondary screen, so it carries the system's own way out:
  the back arrow with its dotted separator and the uppercase title next to it,
  and the same close the stock secondary screens use.
- **The rows** have the shape the system's own list rows have: the name in the
  row's own size and colour, a one pixel separator at the bottom of the row, and
  the entry's control on the right.
- **The switch** is the two-state switch the system's settings and drive screens
  use -- two labels with the active one bold, the indicator bar under the active
  side -- so the page reads as part of the system.
- **The state** is two plain text files: a session one in memory and a
  configured default left by the installer. Neither present means off, which is
  what a fresh installation does. The core service is the only writer at
  runtime; every feature reads the same files itself, so a feature never has to
  be running for its state to be readable.
- **The service answers on the system bus** under the tool's own bus name and
  interface, which is how the page -- a QML screen -- can change the state at
  all: QML reads files but does not write them, and the only way to reach
  something that does is the same service client the unit's own screens use.
- **The version** is read from a file the installation leaves behind, so the
  page and the release never drift apart.

![The tool's page](docs/settings-page.png)

*The page itself: the system's own back arrow and title, a row per installed
feature that has something to switch, and the version. A feature that is not
installed contributes no row -- a switch for something that is not there would
have nothing to switch.*

## What is not done

- **Starting the service on a car**, and where its descriptor goes. The
  installation writes the boot file for it and starts it; whether the unit's own
  start-up picks that up is the first thing to check on a car
  (`install/README.md` has the list), and the design notes have the fallbacks.
- **Putting the entry in place** is written, but has not been seen on a unit:
  the installation patches the Connected Apps screen so the entry sits in the
  slot MirrorLink's button has, with MirrorLink switched off only while the
  entry is there — a unit without the tool keeps the stock button and the stock
  behaviour.
- **Showing the page**: it is shown over the screen that opened it, with its own
  back arrow asking the host to hide it; whether that type is happy outside the
  screen framework is one of the car-side checks.
- **Any hardware test.** Nothing here has been seen on a NAC.

## Credits

- [NAC UNCHAINED](https://github.com/Omelnyk55/nac_unchained) — the idea of a
  tool-owned page in place of a stock entry, of a tool-owned service that
  carries the state, and the reversible way of putting something in place on
  this platform.
- [NAC UNCHAINED, `cluster-modules-10-12`
  branch](https://github.com/iharkh/nac_unchained/tree/cluster-modules-10-12) —
  the same project's cluster modules, which this tool's other features follow.
- [open-my-nac](https://github.com/ludwig-v/open-my-nac) — how a unit gets
  rooted in the first place, which every feature here assumes.
- The page itself is written from the head unit's own screens: their row,
  switch and secondary-screen definitions, their service descriptors, and the
  interfaces they expose to QML.
