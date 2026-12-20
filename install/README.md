# Installing NacWave Reborn on a NAC

The installation is run **on the computer**, over SSH, against a unit that is
already reachable as root (a rooted NAC — see
[open-my-nac](https://github.com/ludwig-v/open-my-nac) for how a unit gets
there). Nothing is written on the unit until its firmware has been recognised.

```sh
./install.sh --host root@192.168.1.50                 # choose features, install
./install.sh --host root@192.168.1.50 --status        # what is installed
./install.sh --host root@192.168.1.50 --uninstall     # take it all off
```

`NWR_HOST=root@192.168.1.50 ./install.sh` works too, and `--help` lists every
option (`--all`, `--none`, `--features a,b`, `--force`, `--no-build`,
`--reboot`, `--dry-run`).

## What it needs, and what it installs by itself

On the computer: `ssh`, `tar` and `gzip` (standard everywhere), `zig` (the
cross-compiler), `pkg-config` and the glib development headers (the build reads
the glib API from them and links the unit's own glib). The installer checks all
of them before building and **installs what is missing** — `brew install zig
pkgconf glib` on macOS, `apt-get install pkg-config libglib2.0-dev zig` (or
`dnf`, or `pacman`) on Linux — asking once first. `--yes` skips the question,
`--no-toolchain` says never to touch this computer, and a dry run only reports
what is missing.

On the unit: `md5sum`, `tar`, `awk`, `sed`, `grep`, `mount`, `sync` and
`which` — all of them in the unit's own busybox, and all of them checked over
SSH before anything is written, so a missing tool is reported as itself instead
of as a firmware that does not match.

## What happens, in order

1. **Connect and recognise the firmware.** `install/firmware.conf` holds the one
   version this tool is written for, `21.08.87.32` (Wave 2), and the MD5 of four
   stock files. A version is known by its own files, not by its name: every
   marker has to match on the unit, or nothing is written — the unit is only
   reported as unrecognised, with the option to insist with `--force`.
2. **Choose the features.** The core is always installed: it is the tool's page
   and the state behind the switches, and without it nothing else works. The
   features start from *all switched on*; toggling is by number.
3. **Build what the target needs.** First the tools above are checked and, if
   needed, installed; then the core service is cross-compiled with the toolchain
   in `BUILDING.md` (`zig`, targeting `arm-linux-gnueabi.2.11` / `cortex_a9`). The linker needs the unit's own glib and gio, so they are
   copied from the unit once and kept in `build/` (not committed). Choosing the
   CarPlay music feature builds its library as well.
4. **Send the payload** to the unit's `/tmp/nwr-install`.
5. **Run the unit side** (`install/unit/apply.sh`), which does the actual work.
6. **Report** what is installed, what is switched on, and what is left to do (a
   reboot for the unit's own screens to take the change).

## What the unit side writes

Nothing is ever replaced as a whole. Each stock screen the tool touches is
changed by **inserting a block between two marks** (`>>> NWR … / <<< NWR …`),
and only that block is ever taken out again — so a change another tool made in
the same file survives, and uninstalling gives the file back byte for byte (the
test below checks exactly that). A copy of every file touched is kept in
`/opt/nac_wave/backup` for emergencies, and is never overwritten.

| where | what |
|---|---|
| `/opt/nac_wave/` | the tool's own files: `qml/`, `bin/`, `lib/`, `config/`, `version`, `backup/` |
| the unit's UI data, beside the stock screens | our components, in a `nwr/` directory next to the screen that loads them, so the engine finds them by a sibling path |
| `StatusBar/ScreenUILogicZ4.qml` | the CarPlay strip: our bar is placed over it and handed the two stock elements it stands in for |
| `INTERNET_0006SkinLogic.qml` | the Connected Apps screen: our page over it, and our entry in the row in the place of MirrorLink's button |
| the ambiance asset sets | the entry's icon, in the three states the theme resolves from its base name |
| `/usr/share/ovip/AppFwk/NacWaveRebornService.xml` | the descriptor that lets the platform's own service client find our core service |
| the root filesystem's partition | `etc/systemd/system/nwr-core.service` and its `basic.target.wants` link |
| `/opt/nac_wave/config/features` | what is installed (one name per line) — the page shows a row only for what is in here |
| `/opt/nac_wave/config/statusbar` | the configured default, `statusbar=1` or `statusbar=0` — what a feature falls back to before it is switched |

The installation is **idempotent**: running it again refreshes the files and
leaves the marks where they are. A block is inserted when its own first line is
not in the file yet, so a file that carries two of our blocks (the Connected
Apps screen does) is handled correctly, and a file that is already patched is
left alone.

## Which rows the page shows

The page reads `/opt/nac_wave/config/features` and shows a row **only for a
feature that is installed and has something to switch**. Installing
`carplay-music-info` therefore adds no row: that feature has no switch of its
own — it is a library that feeds the cluster. A feature that is not installed
adds no row either, so a unit where the status bar was not chosen has a page
with just the version on it instead of a switch that would do nothing.

Switching is session work: the write goes to the core service, which keeps the
state in memory and writes it to `/var/volatile/nwr/statusbar`. Nothing is
written to the car's own storage at runtime; a reboot returns every feature to
the configured default from the installation.

## What still has to be checked on a car

These are the things the installation cannot settle on its own, in the order
they matter:

1. **Starting the core service at boot.** The unit's root filesystem is
   read-only with a memory layer over it, so a boot file has to be written to
   the filesystem's own partition — which is what the installation does. Whether
   the unit's own start-up picks it up is the first thing to look at: with the
   service running, the switches work; without it, the configured default
   governs and `--status` says the service is not running.
2. **The service descriptor.** Whether the platform's client needs it at all,
   and whether this is the directory it looks in. If not, the fallback is to
   let the page write the session state itself, if this Qt build can write a
   file from QML (see the core feature's design notes).
3. **Our components loading from beside the stock screens.** The blocks load
   them by a sibling path (`nwr/…`), which is the safest thing the engine
   accepts, but it has not been seen on a unit.
4. **The page shown as an overlay.** It is a secondary screen shown over the
   screen that opened it, with its own back arrow asking the host to hide it.
   If that type misbehaves outside the screen framework, registering it as a
   screen of the application that opened it is the way out.
5. **The row's geometry.** MirrorLink is switched off imperatively by our block,
   so the row keeps four visible slots and the neighbouring buttons do not move;
   worth one look on a unit.

## Tests that run on a computer

```sh
sh install/tests/patch_test.sh          # the marked-block logic: insert, idempotence, unpatch
cc -std=c11 -Wall -Wextra -O2 features/nacwavereborn-core/src/service/nwr_state.c \
   features/nacwavereborn-core/tests/nwr_state_test.c -o /tmp/nwr_state_test && /tmp/nwr_state_test
```

The first one builds a tree of its own (no unit, nothing from the unit), runs
the insert / unpatch helpers against it and checks that a block lands where the
anchor says, that a second run changes nothing, that a file is patched once,
that unpatching gives the file back byte for byte, that an anchor that does not
match fails without touching the file, and that the emergency copy is kept.
Both were run while this was written; both pass.

## Undoing it

```sh
./install.sh --host root@192.168.1.50 --uninstall
```

That takes our blocks out of the two stock screens, removes our components, the
entry's icon, the service, its descriptor and its boot file, and leaves the
backups in place. Uninstalling on the unit itself is the same script:
`sh /tmp/nwr-install/unit/apply.sh --uninstall`.
