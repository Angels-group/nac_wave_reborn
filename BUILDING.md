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

## What we have NOT verified yet

- Running any built artifact on real NAC hardware. Everything in this
  repository so far "compiles, links, and exports the right method
  names" — necessary, nowhere near sufficient.
- A reliable way to match the NAC's C++ ABI (RTTI layout, exception
  handling tables) for classes whose layout we don't control. So far we
  sidestep this everywhere by never touching a field of a proprietary
  object directly — every intercepted method either forwards its
  arguments opaquely or operates only on our own data structures. If a
  future feature needs to read a field out of a proprietary C++ object
  instead of just forwarding calls, this will need revisiting.
