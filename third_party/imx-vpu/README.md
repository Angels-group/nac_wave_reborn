# third_party/imx-vpu

The public C API headers for the NXP/Freescale i.MX VPU library
(`libvpu`), reproduced here so the decoder component can be compiled
against the exact function and struct signatures the head unit's own
`libvpu.so.4` exports.

- `vpu_lib.h` — codec API (decoder/encoder entry points and structs).
- `vpu_io.h` — physical/virtual memory and ioctl helpers.

## Source and licence

These are the upstream i.MX VPU library headers, published by Freescale
(now NXP) under the **GNU Lesser General Public License v2.1 or later**.
They carry their original copyright and licence banners unchanged:

> Copyright 2004-2010 Freescale Semiconductor, Inc.
> Copyright (c) 2006, Chips & Media. All rights reserved.
> Licensed under the GNU Lesser General Public License v2.1 or later.

Upstream reference: the `imx-lib` project (`vpu/` directory), e.g.
<https://github.com/genesi/imx-lib>.

Only the API headers are vendored — no library source or binary. We link
at runtime against the head unit's own `libvpu.so.4`; these headers exist
purely to give the compiler the correct declarations.
