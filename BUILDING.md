# Building (cross-compiling for the NAC) — toolchain notes

These notes are shared across every feature in `features/`. Most of this
page is about getting the *target* right — the C/C++ code itself is the
easy part once the toolchain is set up correctly.

## The target

The NAC runs ARM EABI5, a Cortex-A9-class CPU, with an old glibc.
Confirmed so far:

| NAC version | CPU | glibc version (`libc.so.6`) |
|---|---|---|
| Wave 2 (21.08.87.32) | Cortex-A9 | `GLIBC_2.11.1` (check with the command below on your own root filesystem — don't assume) |
| Wave 4 (44.07.33.32) | Cortex-A9 | newer than Wave 2; not pinned down exactly yet |

**Always check this on your own target firmware before building anything.**
A binary built for a newer glibc than the target ships with won't fail at
build time — it will fail to load on the NAC with an unresolved-symbol-
version error, and you'll only find out when you try to run it.

```sh
# On a root filesystem extracted with the firmware toolkit:
strings path/to/rootfs/lib/libc.so.6 | grep '^GLIBC_' | sort -V | tail -1
```

## Toolchain: zig cc / zig c++

We use [Zig](https://ziglang.org/)'s bundled Clang/LLD as a cross
compiler, mainly because it makes targeting an exact minimum glibc version
trivial through the target triple's version suffix, with no sysroot
assembly needed for the standard library itself:

```sh
brew install zig   # one-time, ~250 MB with its llvm/lld dependencies
```

The installer does this for you: `install.sh` checks for `zig`, `pkg-config` and
the glib development headers before it builds anything, and installs what is
missing (Homebrew on macOS, the distribution's package manager on Linux). See
`install/README.md`.

```sh
zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared \
  -O2 -s \
  <include and lib flags, see below> \
  -o output.so input.cpp
```

- `arm-linux-gnueabi.2.11` — ARM, the target firmware's own float ABI, max
  **GLIBC_2.11**. The suffix is the glibc version; `gnueabi` (not
  `gnueabihf`) is the float ABI. Wave 2 is soft-float/base ABI
  (`/lib/ld-linux.so.3`, `libc-2.11.1.so`); Wave 4 is hard-float
  (`/lib/ld-linux-armhf.so.3`, `libc-2.18.so`). A build for the wrong float
  ABI still links against the target's own libraries — the linker checks
  symbol versions, not the float ABI — so check it (below).
  Adjust the version suffix to match what you found on your own target
  root filesystem above. Getting it wrong in either direction either
  breaks on-device loading (too new) or needlessly avoids APIs the target
  actually has (too old).
- `-mcpu=cortex_a9` — matches the NAC's own CPU.
- `-fPIC -shared` — every feature here builds as a `.so` for
  `LD_PRELOAD`.
- `-O2 -s` — optimized and stripped; drop `-s` (and add `-g`) while
  debugging a build locally.

This is the only toolchain verified so far. A traditional
`arm-linux-gnueabi-gcc` cross toolchain (e.g. from `crosstool-ng` or a
Linux distro package) should also work — Zig was just the simplest option
to set up on macOS.

## Linking against the NAC's own shared libraries (glib, Qt, ovip's own .so files)

Any feature that calls into the NAC's own libraries at build time (not
just resolving them lazily via `dlsym` at runtime) needs the *target*'s
actual `.so` file for the linker to resolve symbol versions against — the
host machine's own build of that library (for example, Homebrew's `glib`
on macOS) has the wrong architecture and ABI, and will either silently
produce a binary with the wrong library version requirements, or pick up
symbols that don't even exist on the target.

Get the real library from an extracted root filesystem (see the firmware
toolkit in a sibling workspace, or your own), then make a linker-friendly
symlink, since on-device `.so` files are usually named with a full version
suffix (`libfoo.so.0.1.2`) rather than the plain `libfoo.so` the linker's
`-lfoo` flag looks for:

```sh
mkdir -p arm_libs
ln -sf /path/to/rootfs/usr/lib/libglib-2.0.so.0.3000.3 arm_libs/libglib-2.0.so
```

```sh
zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
  -I/opt/homebrew/opt/glib/include/glib-2.0 \
  -I/opt/homebrew/opt/glib/lib/glib-2.0/include \
  -Larm_libs -lglib-2.0 \
  -o cluster_nav_mirror.so features/cluster-nav-mirror/src/cluster_nav_mirror.cpp
```

The `-I` paths above are the host's own glib headers (installed via
`brew install glib`) — using host headers together with a target `.so`
works because glib's public API has stayed stable across the versions
involved here; it's a practical shortcut, not a guarantee, and should be
revisited if a function's signature ever seems not to match at runtime.

Check what you actually built before trusting it:

```sh
python3 -c "
from elftools.elf.elffile import ELFFile
with open('cluster_nav_mirror.so', 'rb') as f:
    elf = ELFFile(f)
    dynamic = elf.get_section_by_name('.dynamic')
    print('NEEDED:', [t.needed for t in dynamic.iter_tags() if t.entry.d_tag == 'DT_NEEDED'])
    verneed = elf.get_section_by_name('.gnu.version_r')
    vers = {aux.name for need in verneed.iter_versions() for aux in need[1] if 'GLIBC' in aux.name} if verneed else set()
    print('Max GLIBC required:', sorted(vers))
"
```
(Needs `pyelftools`: `pip install pyelftools`.) Confirm every `NEEDED`
entry matches a library name that actually exists on your target, and
that the max `GLIBC_*` required doesn't exceed what you confirmed on the
target root filesystem above.

Check the **float ABI** too — a build for the wrong one links cleanly against
the target's own `.so` files:

```sh
python3 -c "
from elftools.elf.elffile import ELFFile
import glob, os
def abi(p):
    e = ELFFile(open(p, 'rb'))
    if e.header['e_machine'] != 'EM_ARM': return None
    f = e.header['e_flags']
    return 'HARD' if f & 0x400 else ('SOFT' if f & 0x200 else 'base(soft)')
print('ours:   ', abi('output.so'))
for p in sorted(glob.glob('/path/to/rootfs/usr/bin/*'))[:20] + sorted(glob.glob('/path/to/rootfs/usr/lib/*.so*')):
    a = abi(p)
    if a: print('target: ', a, os.path.basename(p))
" | sort -u | head
```

Every Wave 2 binary reports `base(soft)`; an artifact of ours that reports
`HARD` is built for the wrong ABI and must be rebuilt with the `gnueabi`
target. Two other tells on the target itself: `/lib/ld-linux.so.3` (soft,
Wave 2) versus `/lib/ld-linux-armhf.so.3` (hard, Wave 4), and a
`Tag_ABI_VFP_args` entry in the stock binaries' `.ARM.attributes`.

## Building an executable that links a firmware `.so` (the VPU decoder bench)

Not every artifact here is an `LD_PRELOAD` shared object. The
`carplay-cluster-video` decoder is a plain C library plus a small
executable bench harness, linked directly against the head unit's own
hardware video decoder (`libvpu.so.4`). The same "use the target's real
`.so`" rule applies — make the unversioned symlink the linker's `-l` flag
expects, then build:

```sh
# Stage the target library with a linker-friendly name:
mkdir -p arm_libs
ln -sf /path/to/rootfs/usr/lib/libvpu.so.4 arm_libs/libvpu.so

# Compile the decoder + bench harness for the target:
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 \
  -std=c11 -O2 -Wall -Wextra \
  -Ithird_party/imx-vpu \
  features/carplay-cluster-video/src/decoder/vpu_decoder.c \
  features/carplay-cluster-video/src/decoder/main.c \
  -Larm_libs -lvpu \
  -o vpu_decode_test
```

The VPU API declarations come from the vendored upstream headers in
`third_party/imx-vpu/` (the i.MX VPU library's public API, LGPL — see that
directory's README), not from the host. That directory holds only headers;
the implementation is the head unit's own `libvpu.so.4`, resolved at link
time through the symlink above and at run time on the device.

A clean build here requires every `vpu_*` / `IO*` symbol the decoder uses
to resolve against the staged `libvpu.so.4` — a successful link is the
confirmation that the API names in the vendored headers match the ones the
device's library actually exports. Verify the result with the same
`NEEDED` / `Max GLIBC required` check shown above; for the decoder it
should report only `libvpu.so.4` and `libc.so.6`, well within the target's
glibc.

## Building and testing the CarPlay cluster protocol core

The session-side protocol pieces are plain C11 with no external
dependencies, so they build and run on the host. From the repository root:

```sh
cc -std=c11 -Wall -Wextra -O2 \
  -Ifeatures/carplay-cluster-video/src/carplay \
  features/carplay-cluster-video/src/carplay/*.c \
  features/carplay-cluster-video/tests/protocol_test.c \
  -o /tmp/nwr_carplay_protocol_test
/tmp/nwr_carplay_protocol_test
```

It runs 371 checks (SHA-512/HMAC/HKDF, AES-128-CTR, RFC 8439
ChaCha20-Poly1305, stream key derivation, SPS dimensions, AVCC to Annex-B,
AES and ChaCha screen-frame decryption and tamper rejection, bplist
round-trip and the `/info` and `/setup` edits). The same sources compile for
the target with:

```sh
for f in features/carplay-cluster-video/src/carplay/*.c; do
  zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 \
    -std=c11 -O2 -Wall -Wextra -c "$f" -o "/tmp/$(basename "$f").o"
done
```

The library has no dependency on libcrypto, libglib or the firmware.

## Building the CarPlay cluster video pipeline (hook, decoder daemon, overlay)

All three artifacts are built by `install.sh` when `carplay-cluster-video` is
chosen. The manual commands follow the same pattern as above; stage the
unit's `libvpu.so.4`, `libEGL.so.1` and `libGLESv2.so.2` under linker-friendly
names in `arm_libs/` first.

```sh
# 1. Session hook (LD_PRELOAD for oip-pi-dipo.service / conn_DigitalIPodOut):
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -marm \
  -std=c11 -O2 -fPIC -shared \
  -Ifeatures/carplay-cluster-video/src/carplay \
  -Ifeatures/carplay-cluster-video/src/session \
  features/carplay-cluster-video/src/carplay/*.c \
  features/carplay-cluster-video/src/session/*.c \
  -lpthread -ldl -o nwr_carplay_cluster_hook.so

# 2. Decoder daemon (H.264 Unix socket -> VPU -> NV12 Unix socket):
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -marm \
  -std=c11 -O2 -Ithird_party/imx-vpu \
  features/carplay-cluster-video/src/decoder/vpu_decoder.c \
  features/carplay-cluster-video/src/decoder/decoder_daemon.c \
  -Larm_libs -lvpu -lpthread -o nwr_carplay_cluster_decoder

# 3. Cluster output (LD_PRELOAD for navapp.service):
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -marm \
  -std=c11 -O2 -fPIC -shared \
  -Ithird_party/khronos \
  -Ifeatures/carplay-cluster-video/src/cluster_output \
  features/carplay-cluster-video/src/cluster_output/egl_hook.c \
  features/carplay-cluster-video/src/cluster_output/gles_nv12.c \
  features/carplay-cluster-video/src/cluster_output/frames_client.c \
  -Larm_libs -lEGL -lGLESv2 -lpthread -ldl -o cluster_output.so
```

The session hook links only libc, libpthread, libdl and librt. The decoder
daemon's `NEEDED` list is `libvpu.so.4` + `libc.so.6`. The overlay's list is
`libGLESv2.so.2`, `libc.so.6` and `libdl.so.2` (EGL is reached by
`dlsym(RTLD_NEXT, ...)`). The hook contains the runtime key-capture scanner
(`src/session/key_capture.c`); it is ARM-specific and intentionally has no
fixed offsets.

## Building an EGL/GLES interposer (the cluster output)

The `carplay-cluster-video` cluster output is an `LD_PRELOAD` library that
interposes `eglSwapBuffers` and draws with GLES2. It links against the head
unit's own `libEGL.so.1` / `libGLESv2.so.2`, and uses the upstream Khronos
API headers vendored in `third_party/khronos/` (MIT — see that directory's
README).

```sh
# Stage the target EGL/GLES libraries with linker-friendly names:
mkdir -p arm_libs
ln -sf /path/to/rootfs/usr/lib/libEGL.so.1   arm_libs/libEGL.so
ln -sf /path/to/rootfs/usr/lib/libGLESv2.so.2 arm_libs/libGLESv2.so

# Build the interposer for the target:
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 \
  -std=c11 -O2 -Wall -Wextra -fPIC -shared \
  -Ithird_party/khronos \
  -Ifeatures/carplay-cluster-video/src/cluster_output \
  features/carplay-cluster-video/src/cluster_output/egl_hook.c \
  features/carplay-cluster-video/src/cluster_output/gles_nv12.c \
  features/carplay-cluster-video/src/cluster_output/frames_client.c \
  -Larm_libs -lEGL -lGLESv2 -lpthread -ldl \
  -o cluster_output.so
```

Note the `NEEDED`/`GLIBC` check for this one reports only `libGLESv2.so.2`,
`libc.so.6` and `libdl.so.2` — NOT `libEGL.so.1`. That is correct: the EGL
entry points are interposed and the real ones are reached via
`dlsym(RTLD_NEXT, ...)`, so there is no hard link-time dependency on libEGL
(which is already loaded in the target process). The GLES draw calls are
direct, so `libGLESv2.so.2` does appear.

## Building `carplay-music-info`

One shared object from two sources. It links the head unit's own glib and gio
for the D-Bus call; the signal-building half needs neither:

```sh
mkdir -p arm_libs
ln -sf /path/to/rootfs/usr/lib/libglib-2.0.so.0.3000.3 arm_libs/libglib-2.0.so
ln -sf /path/to/rootfs/usr/lib/libgio-2.0.so.0.3000.3  arm_libs/libgio-2.0.so

zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
  -I/opt/homebrew/opt/glib/include/glib-2.0 \
  -I/opt/homebrew/opt/glib/lib/glib-2.0/include \
  features/carplay-music-info/src/cluster_media_export.cpp \
  features/carplay-music-info/src/export_service_client.cpp \
  -Larm_libs -lglib-2.0 -lgio-2.0 \
  -o carplay_music_info.so
```

The `NEEDED`/`GLIBC` check above should report `libglib-2.0.so.0`,
`libgio-2.0.so.0` and `libc.so.6`, with `GLIBC_2.4` as the ceiling. The `-I`
paths are the host's glib headers, for the same reason as in the section
above.

The half that needs no D-Bus is host-testable:

```sh
c++ -std=c++17 -Wall -Wextra -O2 \
  features/carplay-music-info/src/cluster_media_export.cpp \
  features/carplay-music-info/tests/cluster_media_export_test.cpp \
  -o /tmp/cmi_media && /tmp/cmi_media
```

## QML features (screens and components)

Not every feature here is a `.so`. Two of them —
[`carplay-status-bar`](features/carplay-status-bar/) and
[`nacwavereborn-core`](features/nacwavereborn-core/) — are QML: they add
screens and components to the head unit's own UI, which is data the unit loads
at start-up, not code that has to be cross-compiled. There is nothing to build
for them, and their source is in each feature's `src/qml/`.

They are put in place by the tool's installation, which:

- adds the feature's files to the head unit's UI data, so the unit's own screens
  can load them;
- inserts a **marked block** into the stock screen the feature belongs to, so
  the stock file itself is never replaced and the block can be removed again;
- keeps a backup of every stock file it touches, and reports its state.

That approach — a marked insertion with a backup and an uninstall, rather than
a replaced file — is also how a feature survives a firmware update: the stock
files come back, and the marked block is applied again on top of the new ones.

Nothing in a QML feature writes to the car's storage at runtime: what a switch
changes lives in memory (see the core feature's design notes), and the
installation's own writes happen once, when it is run.

## Building `nacwavereborn-core`'s service

One program, from two sources: the state's own rules (plain C — no D-Bus, no
target) and the service itself (GLib's GDBus, which the unit already has).

```sh
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c11 -O2 \
  $(pkg-config --cflags gio-2.0) \
  -c features/nacwavereborn-core/src/service/nwr_state.c
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c11 -O2 \
  $(pkg-config --cflags gio-2.0) \
  -c features/nacwavereborn-core/src/service/nwr_core_service.c
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -O2 -s <objects> \
  -Larm_libs -lgio-2.0 -lglib-2.0 -o nwr_core_service
```

The `-I` paths are the host's glib headers, for the same reason as in the
sections above; `-L`/`-l` are the target's own glib and gio. The `NEEDED`/`GLIBC`
check after the build should report `libgio-2.0.so.0`, `libglib-2.0.so.0` and
`libc.so.6`, with the ceiling the target's glibc has.

The state's half is host-testable on its own:

```sh
cc -std=c11 -Wall -Wextra -O2 \
  features/nacwavereborn-core/src/service/nwr_state.c \
  features/nacwavereborn-core/tests/nwr_state_test.c \
  -o /tmp/nwr_state_test && /tmp/nwr_state_test
```

The installation's own part -- the marked-block logic that changes the unit's
screens -- is host-testable as well:

```sh
sh install/tests/patch_test.sh
```

The service itself runs on a development machine too: it takes the session and
configured-default directories and the bus name as options, and `--print`
reports the state it would start with and exits without needing a bus.

```sh
cc -Wall -Wextra -O2 $(pkg-config --cflags --libs gio-2.0) \
  features/nacwavereborn-core/src/service/nwr_core_service.c \
  features/nacwavereborn-core/src/service/nwr_state.c \
  -o /tmp/nwr_core_service && /tmp/nwr_core_service --print
```

The state test and the service source compile for
`arm-linux-gnueabi.2.11`/`cortex_a9` as `ELF 32-bit LSB relocatable, ARM,
EABI5`. The service has not been put on a bus yet — see the feature's design
notes for what still has to be checked on a car.

## Building `startstop-disable`'s watcher

The Auto disable Start-Stop watcher is a second program. Its decision logic is
plain C and host-tested; the service around it uses GLib's GIO/GDBus. It links
the same target glib/gio as the core service and reuses the core state module.

```sh
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c11 -O2 \
  $(pkg-config --cflags gio-2.0) \
  -c features/nacwavereborn-core/src/service/nwr_state.c \
  -o nwr_state.o
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c11 -O2 \
  -c features/startstop-disable/src/service/nwr_startstop_logic.c
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c11 -O2 \
  $(pkg-config --cflags gio-2.0) \
  -c features/startstop-disable/src/service/nwr_startstop_service.c
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -O2 -s <objects> \
  -Larm_libs -lgio-2.0 -lgobject-2.0 -lglib-2.0 -o nwr_startstop_service
```

`install.sh` builds it only when `startstop-disable` is chosen; the core
service is built unconditionally. The pure logic and the host-buildable
service are covered in [`features/startstop-disable/README.md`](features/startstop-disable/README.md)
and its design notes. It compiles for the target but **has never been run on
hardware**; the car-side checks are listed in those design notes.

## Building `comfort-warmup`'s watcher

The Comfort warm-up watcher is a third program, built the same way: a pure-C
decision module plus a GLib/GIO service, linking the same target glib/gio and
reusing the core state module.

```sh
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c11 -O2 \
  -c features/comfort-warmup/src/service/nwr_warmup_logic.c
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c11 -O2 \
  $(pkg-config --cflags gio-2.0) \
  -c features/comfort-warmup/src/service/nwr_warmup_service.c
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -O2 -s <objects> \
  -Larm_libs -lgio-2.0 -lgobject-2.0 -lglib-2.0 -o nwr_warmup_service
```

`install.sh` builds it only when `comfort-warmup` is chosen. The pure logic and
the host-buildable service are covered in
[`features/comfort-warmup/README.md`](features/comfort-warmup/README.md) and its
design notes. It compiles for the target but **has never been run on hardware**;
the signal ids, the coolant encoding and the climate commands are hypotheses for
this firmware.

## Building `cluster-nav-mirror`'s observer

The cluster navigation observer is a shared library the navigation application
loads through `LD_PRELOAD`. It links the unit's own glib (it reports through
glib's logging), so it is built the same way as the services above:

```sh
zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
  $(pkg-config --cflags glib-2.0) \
  features/cluster-nav-mirror/src/cluster_nav_mirror.cpp \
  features/cluster-nav-mirror/src/iap2_route_guidance.cpp \
  -Larm_libs -lglib-2.0 -o cluster_nav_mirror.so
```

`install.sh` builds it only when `cluster-nav-mirror` is chosen, and the unit
side puts it in `/opt/nac_wave/lib` and loads it into the navigation app with a
drop-in for the unit's own `navapp.service` (the stock unit file is never
touched). The iAP2 decoder is plain C++ with no dependencies and is exercised
on the host by its own test:

```sh
c++ -std=c++17 -Wall -Wextra -O2 \
  features/cluster-nav-mirror/src/iap2_route_guidance.cpp \
  features/cluster-nav-mirror/tests/iap2_route_guidance_test.cpp \
  -o /tmp/iap2_rg_test && /tmp/iap2_rg_test
```

It applies nothing by default; `CLUSTER_NAV_MIRROR_APPLY=1` (and
`CLUSTER_NAV_MIRROR_APPLY_LANES=1` for the lane strip) switches the apply path
on. It compiles for the target but **has never been run on hardware**.

The feature's other half is a second library, the session tap, which the
process that owns the phone's USB link loads. It needs nothing but libc, so it
builds without the unit's libraries:

```sh
zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -fPIC -shared -O2 -s \
  features/cluster-nav-mirror/src/iap2_tap.cpp \
  features/cluster-nav-mirror/src/iap2_link.cpp \
  features/cluster-nav-mirror/src/iap2_route_guidance.cpp \
  -o nwr_iap2_tap.so
```

`install.sh` builds both when `cluster-nav-mirror` is chosen; the unit side
puts them in `/opt/nac_wave/lib` and loads the tap with a drop-in for the
multimedia service, whose children inherit the environment (see
`install/README.md`). The link layer, the identification rewrite and the
subscription have their own host test as well:

```sh
c++ -std=c++17 -Wall -Wextra -O2 \
  features/cluster-nav-mirror/src/iap2_link.cpp \
  features/cluster-nav-mirror/tests/iap2_link_test.cpp \
  -o /tmp/iap2_link_test && /tmp/iap2_link_test
```

The tap watches the link by default; `CLUSTER_NAV_MIRROR_UPSTREAM=1` also makes
it declare the route-guidance component and subscribe, and the installation
sets that in the drop-in, because the feature cannot do anything at all without
it. It compiles for the target but **has never been run on hardware** either,
and may not work — see `install/README.md`, "Trying it on a car".

## Building `carplay-wireless`'s hooks

The option hook is plain C with `dlsym`; the iAP2 hook is C++17 with only
`libdl`/`libpthread`:

```sh
zig cc -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=gnu11 -O2 -marm \
  -fPIC -shared -Ifeatures/carplay-wireless/src/dipo \
  features/carplay-wireless/src/dipo/nwr_carplay_wireless_dipo.c \
  -ldl -o nwr_carplay_wireless_dipo.so

zig c++ -target arm-linux-gnueabi.2.11 -mcpu=cortex_a9 -std=c++17 -O2 -fPIC \
  -shared -s -Ifeatures/carplay-wireless/src/cpw \
  features/carplay-wireless/src/cpw/nwr_carplay_wireless_cpw.cpp \
  features/carplay-wireless/src/cpw/iap2_wireless.cpp \
  -ldl -lpthread -o nwr_carplay_wireless_cpw.so
```

Host tests:

```sh
cc -std=c11 -Wall -Wextra -O2 \
  features/carplay-wireless/tests/cinemo_policy_test.c \
  -o /tmp/nwr_carplay_wireless_policy_test && /tmp/nwr_carplay_wireless_policy_test
c++ -std=c++17 -Wall -Wextra -O2 \
  features/carplay-wireless/src/cpw/iap2_wireless.cpp \
  features/carplay-wireless/tests/iap2_wireless_test.cpp \
  -o /tmp/nwr_iap2_wireless_test && /tmp/nwr_iap2_wireless_test
sh features/carplay-wireless/tests/watcher_test.sh
```

## Feature versions

Every feature carries its own `VERSION` file in its directory — the core
(`features/nacwavereborn-core/VERSION`), the status bar, the music feature, the
Start-Stop watcher, the Comfort warm-up watcher, the cluster navigation
observer, the CarPlay cluster video pipeline and wireless CarPlay. The installer
copies the one belonging to each feature it installs,
with the feature's display name, into `/opt/nac_wave/config/versions`; the core
page's versions view reads that file. Nothing else has to know the numbers, so a
feature can be versioned on its own without touching the core: bump its
`VERSION`, and the next installation records it. A feature that is not installed
is not in the file. A feature that has no switch of its own — the music feature
and the cluster navigation observer — still appears there: the versions view
lists what is installed, not what is switchable.

## What we have NOT verified yet

- Running anything here on real NAC hardware — neither a built artifact nor
  a QML feature. Everything in this repository so far "compiles, links, and
  exports the right method names" (or, for the QML features, "is written from
  the unit's own screens and uses only what they use") — necessary, nowhere
  near sufficient.
- A reliable way to match the NAC's C++ ABI (RTTI layout, exception
  handling tables) for classes whose layout we don't control. So far we
  sidestep this everywhere by never touching a field of a proprietary
  object directly — every intercepted method either forwards its
  arguments opaquely or operates only on our own data structures. If a
  future feature needs to read a field out of a proprietary C++ object
  instead of just forwarding calls, this will need revisiting.
