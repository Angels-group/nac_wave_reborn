# nacwavereborn-core

The tool's **own page**, and the **service behind it**: the state every feature
of the tool is switched with.

The page is a settings-style screen with one row per installed feature that
has something to switch -- the switches for the CarPlay status bar, Auto disable
Start-Stop and Comfort warm-up -- and a version row whose information mark opens
a **versions view**. It opens from the **Connected Apps** screen of the head
unit, in the place the MirrorLink entry used to have ("NacWave Reborn"). This is
the entry point every feature of the tool is switched and configured from.

The Start-Stop row is the switch for
[`startstop-disable`](../startstop-disable/); that feature owns the watcher and
the car-side logic, while this one owns the setting, its row and its state.

![The Connected Apps screen with the tool's entry](docs/connected-apps-entry.png)

*Where it is reached from: the Connected Apps screen of the head unit, with the
tool's entry in the slot MirrorLink's button has, so the row keeps its four
slots and the neighbouring buttons do not move.*

## Status

The page and the service are written. Neither has **been put in place on a
car**, and nothing here has **run on hardware**.

| | |
|---|---|
| `src/qml/NwrSettingsPage.qml` | the page: a secondary screen with the system's own chrome, the rows and their switches, and the versions view |
| `src/qml/NwrSettingsRow.qml` | one row: the name on the left, the entry's control on the right |
| `src/qml/NwrOffOnSwitch.qml` | the system's own two-state switch |
| `src/qml/NwrInfoButton.qml` | the "i in a circle" the version row carries, the same mark the system's own list rows end with |
| `src/qml/NwrVersionList.qml` | the versions view: the core and every installed feature with the version recorded for it, scrolling with the system's own arrows when it is long |
| `src/qml/NwrEntryButton.qml` | the entry in the Connected Apps row |
| `src/qml/NwrState.qml` | the state as the screens see it: it reads the state files and calls the service |
| `src/service/nwr_state.{h,c}` | the state's own rules and its files; plain C, unit-tested on the host |
| `src/service/nwr_core_service.c` | the service itself: owns the state, writes it, answers on the bus |
| `src/service/NacWaveRebornService.xml` | the descriptor that lets the unit's own service client find the service |
| `src/assets/nwr*.png` | the entry's icon, 120 x 90, in the three states the theme resolves from the base name |
| `tests/nwr_state_test.c` | the host-side test of the state's rules |
| `VERSION` | the core's own version, shown in the versions view |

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
- **The state** is two plain text files per feature: a session one in memory
  and a configured default left by the installer. Each feature has its own key
  under `/var/volatile/nwr/<key>` and `/opt/nac_wave/config/<key>`. The core
  service is the only writer at runtime; every feature and screen reads the
  same files itself, so the state is readable without the service. Installed
  features start switched on because the installer leaves `=1` as the
  configured default; a unit with neither file present is off.
- **The service answers on the system bus** under the tool's own bus name and
  interface, which is how the page -- a QML screen -- can change the state at
  all: QML reads files but does not write them, and the only way to reach
  something that does is the same service client the unit's own screens use.
  It carries `getStatusBarEnabled` / `sltSetStatusBarEnabled` for the status bar
  and `getStartStopDisableEnabled` / `sltSetStartStopDisableEnabled` for Auto
  disable Start-Stop and `getComfortWarmupEnabled` /
  `sltSetComfortWarmupEnabled` for Comfort warm-up, each with its changed signal
  and read-only property.
- **The version** row carries no number of its own: every feature has its own
  `VERSION` file, the installation records the ones it installs in
  `/opt/nac_wave/config/versions`, and the last row's information mark opens the
  **versions view** that reads it. The core and every installed feature are
  listed with the version they were built as, so a core and a feature that were
  updated separately can be told apart -- which a single number on the page
  could not show. A feature with no switch of its own (the music library, the
  cluster navigation observer) is listed there too, and when the list is longer
  than the view it scrolls the way the system's own lists do, with the up/down
  arrows and a scroll indicator.

![The tool's page](docs/settings-page.png)

*The page itself: the system's own back arrow and title, a row per installed
feature that has something to switch (CarPlay new statusbar, Auto disable
Start-Stop), and the version row, which carries the information mark. The
preview shows the switches as installed features start, ON. A feature that is
not installed contributes no row -- a switch for something that is not there
would have nothing to switch.*

![The versions view](docs/versions-page.png)

*The versions view the information mark opens: the same page frame, with one row
per entry -- the core first, then each installed feature, the version on the
right. A feature that is not installed is not listed. When the list is longer
than the view it scrolls with the up/down arrows at the right and the thin scroll
indicator on the far right, both of them the system's own. The numbers come from
the features' own `VERSION` files; the preview reads them from the repository.*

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
- **The Auto disable Start-Stop watcher.** The second switch on the page is
  backed by [`startstop-disable`](../startstop-disable/), a separate feature
  and service. Its logic is host-tested but it has never been run on a head
  unit or a car.
- **Any hardware test.** Nothing here has been seen on a NAC.
