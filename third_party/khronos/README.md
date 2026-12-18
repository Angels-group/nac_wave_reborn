# third_party/khronos

The official Khronos EGL and OpenGL ES 2.0 API headers, used to compile the
cluster output component against the head unit's own `libEGL.so.1` and
`libGLESv2.so.2`.

- `EGL/egl.h`, `EGL/eglplatform.h` — EGL 1.x API.
- `KHR/khrplatform.h` — shared Khronos platform types.
- `GLES2/gl2.h`, `GLES2/gl2platform.h` — OpenGL ES 2.0 API.

## Source and licence

These are the upstream Khronos headers, taken unchanged from the Khronos
registries, under the **MIT licence** (they carry `SPDX-License-Identifier:
MIT` and the Khronos copyright banner):

> Copyright 2013-2026 The Khronos Group Inc.
> SPDX-License-Identifier: MIT

Upstream:
- EGL: <https://github.com/KhronosGroup/EGL-Registry> (`api/`)
- OpenGL ES: <https://github.com/KhronosGroup/OpenGL-Registry> (`api/`)

Only the API headers are vendored. The implementation is the head unit's own
`libEGL.so.1` / `libGLESv2.so.2`, resolved at link and run time; these headers
only give the compiler the correct declarations.
