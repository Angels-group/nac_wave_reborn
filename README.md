# NAC Wave Reborn

![NAC Wave Reborn](assets/title.png)

Open, buildable-from-source features for PSA/Continental NAC infotainment
head units, written from scratch, in readable code, and published in full.
This is an independent project, focused on **NAC Wave 2** for now.

## What this is

NAC Wave Reborn is a substantial, actively developed project: a growing set of
features for the NAC head unit, built from the platform's own behaviour and
released in full, so you can read, build and check every part of it. New
functionality keeps being added, and parts get rewritten as the platform is
understood better. Everything ships as source - there are no prebuilt binaries,
and nothing asks you to trust a file you cannot rebuild.

The current focus is **NAC Wave 2** (firmware `21.08.87.32`): the unit in my
own car, and the one I can actually reason about. Other generations,
including **NAC Wave 4**, are a direction rather than a promise - they will
be looked at once there is real hardware to work against.

The principles are simple:

- **Open source, in full.** Every feature is readable source you can build,
  inspect, and change.
- **From scratch.** The code is written from the intended behaviour, not
  copied or repackaged from anyone else's binaries.
- **Design notes, not a changelog.** Each feature carries a
  `docs/DESIGN_NOTES.md` that explains what is implemented and what is still
  open.
- **Built to be checked.** `BUILDING.md` documents how to confirm the method
  names a feature depends on exist in your own target firmware, rather than
  trusting a hash against a single build.

## Status: early, mostly untested on hardware

Every feature here is written from scratch, based on the intended
behaviour. Treat every specific constant, path, or data layout as a
hypothesis until it has been confirmed against your own target firmware and,
ideally, run on real hardware. Each feature's own README states exactly how
far it got.

| Feature | What it does | Status |
|---|---|---|
| [`cluster-nav-mirror`](features/cluster-nav-mirror/) | Observes the navigation app's turn-by-turn updates (destined for the instrument cluster's native CAN display) and caches them for a second consumer, without touching the native display or the main screen; also reads the phone's iAP2 Route Guidance out of the accessory session and decodes it | **Written, installed switched on, and never run on hardware - it may not work.** An `LD_PRELOAD` observer covering the whole `INavExportDisplay` setter surface, a strict, host-unit-tested iAP2 Route Guidance decoder (0x5201/0x5202/0x5204) with a phone-maneuver->widget-pictogram mapping, roundabout exits, junction geometry and lane guidance, and the iAP2 link layer under it; a second library, the session tap, watches the USB link in the process that owns it and hands the guidance to the navigation process over a datagram socket, and adds the declaration and subscription that make the phone send it at all; the apply path drives the real widget setters. Both are on by default and both can only be judged on a car: see "Trying it on a car" in `install/README.md` for the log lines that say which step failed |
| [`carplay-cluster-video`](features/carplay-cluster-video/) | Routes the iPhone's own CarPlay map picture onto the cluster as a second CarPlay video stream (the rendered-map half of the feature `cluster-nav-mirror` complements) | Full pipeline implemented and installed by the feature: protocol core (371 host checks), RTSP `/info`+`/setup` session hook with runtime key capture, VPU decoder daemon and `eglSwapBuffers` cluster output interposer; all compile/link for ARM and drop-ins/unit are covered by the installer test; **never run on hardware** |
| [`carplay-wireless`](features/carplay-wireless/) | CarPlay without a cable over the NAC's own Wi-Fi hotspot: enables the stock AirPlay receiver over the hotspot, answers the iPhone's iAP2 Wi-Fi handover and keeps hotspot credentials and firewall rules in place | **Beta, never run on a car.** It is listed in the installation menu but off by default and is not part of `--all`; choose it explicitly or pass `--beta`. Cinemo option hook + Bluetooth iAP2 handover hook + hotspot watcher; the two protocol pieces have host tests, the watcher has a stub-based test and all three compile for ARM. See the feature README for the car test checklist |
| [`carplay-music-info`](features/carplay-music-info/) | The iPhone's CarPlay now-playing information - track title, album and artist - on the instrument cluster (standalone; unrelated to navigation) | **Built** (host-tested; compiles/links for ARM): the track text goes to the cluster's own media display through the head unit's export service (`SendSignals` over D-Bus, via GDBus). The cluster's media display on this firmware carries text only, so the feature sends no picture. Where to hook a track change is still a car-side choice; **never run on hardware** |
| [`carplay-status-bar`](features/carplay-status-bar/) | The reduced status bar shown while CarPlay is on top of the head unit's screen: the outside temperature, climate quick controls (warmer / cooler around each cabin temperature) and the clock. The cabin's own air state - recirculation, A/C, automatic mode, fan, airflow - stays the unit's own panel, shown as it is; the wide bar of the application screens is not touched | **Written**, with its part of the installation: the bar, its quick controls and the crop of the unit's own air-state panel are complete, it draws itself only once it is switched on, and the installation patches the unit's CarPlay status bar screen with a marked block. Installing the feature and enabling it are two different things, on purpose; **never run on hardware** |
| [`startstop-disable`](features/startstop-disable/) | Auto disable Start-Stop: while its switch on the core page is on, waits for the vehicle blocks to wake, disables Start-Stop through the stock button signal when it is enabled, and keeps watching so a later re-enable is disabled again | **Written** (GLib/GDBus watcher and pure-C logic; host tests pass and the service sources compile to ARM objects); the closed-loop timings are conservative initial values; **As Is - never run on hardware**, so CAN/D-Bus behaviour is unverified |
| [`comfort-warmup`](features/comfort-warmup/) | Comfort warm-up: while its switch on the core page is on, keeps the cabin from blowing cold air while the engine warms - presses the climate panel's own OFF and switches the air inlet to recirculation when the engine is cold and the cabin is asking for heat, then puts the climate back into AUTO once the coolant is warm | **Written** (GLib/GDBus watcher and pure-C logic; host tests pass and the service sources compile to ARM objects); the signal ids, the coolant encoding and the climate commands are hypotheses for this firmware (`21.08.87.32`); **As Is - never run on hardware** |
| [`nacwavereborn-core`](features/nacwavereborn-core/) | The tool's own page, opened from the Connected Apps screen in place of MirrorLink: one row per installed feature that has something to switch (the CarPlay status bar and Auto disable Start-Stop), a version row whose information mark opens a **versions view** listing the core and every installed feature with its own version, and the service that carries the state behind those switches | **Written**, with its part of the installation: the page and its rows (only for installed features), the system's own two-state switch, the entry, the version row and versions view, and the core service (GLib's GDBus; both settings, the state layer host-tested and both sources cross-compiling for ARM) are complete, and the installation patches the Connected Apps screen with marked blocks. The Start-Stop watcher that acts on the second setting is in `startstop-disable`; what still has to be settled on a car is listed in `install/README.md`; **never run on hardware** |

More features will be added over time - see `docs/` for the backlog and
`CONTRIBUTING.md` for how to pick one up.

## Installing it on a unit

`./install.sh --host root@UNIT` - run on a computer, against a unit that is
already reachable as root. It recognises the firmware before writing anything,
asks which features to install (the core is always in; stable features start
switched on, beta features are listed but off and are not in `--all`),
cross-builds what the target needs, and then does the work on the
unit: our files into `/opt/nac_wave`, marked blocks into the unit's own screens
(with a backup of every file touched), the configuration, and the core service.
`--status` reports what is there, `--uninstall` takes it all off again. Read
`install/README.md` for the whole process, what is written where, and what still
has to be checked on a car.

## Getting started

- Read `BUILDING.md` for the cross-compilation toolchain (Zig targeting
  `arm-linux-gnueabi.<glibc-version>`, `-mcpu=cortex_a9`) and how to
  link against a real target `.so` pulled from an extracted firmware root
  filesystem.
- Pick a feature under `features/`, read its README and
  `docs/DESIGN_NOTES.md`.
- See `CONTRIBUTING.md` before opening a PR.

## Credits

This project is inspired by [NAC UNCHAINED](https://github.com/Omelnyk55/nac_unchained).
Thank you for the project and the work behind it - it showed what is possible
on this platform.

- [open-my-nac](https://github.com/ludwig-v/open-my-nac) - the project that
  makes any of this installable in the first place: it turns a cheap
  ESP32-S3 into a USB gadget that roots the NAC and gives you SSH access,
  with no soldering and no prior command-line experience needed. Every
  feature here assumes a rooted NAC as a starting point; this is how you
  get one.

## Disclaimer

NAC Wave Reborn is an independent, unofficial project.

- It is **not affiliated with NAC UNCHAINED or its author** in any way.
- It is **not affiliated with, endorsed by, or connected to PSA, Stellantis,
  Peugeot, Citroën, DS, Opel, Continental, or any of their subsidiaries** -
  the companies behind the NAC hardware and its software.

All product names, logos and trademarks belong to their respective owners and
are used here for identification only. Nothing in this repository is official,
and nothing here should be read as coming from any of those companies.

## Licence

**PolyForm Noncommercial License 1.0.0** - the full text is in
[`LICENSE`](LICENSE), and it is published at
<https://polyformproject.org/licenses/noncommercial/1.0.0>.

In plain terms:

- **Use it, change it, pass it on** - free of charge, for personal and other
  noncommercial purposes: research, experiment, your own car, a friend's car.
- **Not for money.** Selling it, charging to install it, charging to help
  someone set it up, bundling it into something paid - anything aimed at
  commercial advantage or monetary compensation - is not permitted. The
  licence's own "Noncommercial Purposes" section is the definition that applies.
- **Credit the author.** The copyright and the `Required Notice:` lines travel
  with every copy and every change, and anything you distribute must name the
  original author: NacWave Reborn by Angels-group.
- **Changes stay under these terms.** A modified version may only be passed on
  under this same licence, with the notices intact.
- **No warranty.** The software is provided as it is. It has not been run on
  hardware yet - read a feature's README before using it on your own unit.

The vendored third-party files under `third_party/` keep their own licences,
as their own READMEs say.
