/*
 * Copyright 2004-2009 Freescale Semiconductor, Inc. All Rights Reserved.
 *
 * Copyright (c) 2006, Chips & Media.  All rights reserved.
 */

/*
 * The code contained herein is licensed under the GNU Lesser General
 * Public License.  You may obtain a copy of the GNU Lesser General
 * Public License Version 2.1 or later at the following locations:
 *
 * http://www.opensource.org/licenses/lgpl-license.html
 * http://www.gnu.org/copyleft/lgpl.html
 */

/*
 * Upstream i.MX VPU library I/O API header (imx-lib, vpu/), vendored so the
 * decoder component can allocate the physical/virtual VPU memory buffers
 * through the head unit's own libvpu.so.4. See the README in this directory.
 *
 * Only the declarations the decoder component uses are kept.
 */

#ifndef REBORN_THIRD_PARTY_VPU_IO_H
#define REBORN_THIRD_PARTY_VPU_IO_H

typedef struct vpu_mem_desc {
    int size;                 /* requested memory size */
    unsigned long phy_addr;   /* physical memory address allocated */
    unsigned long cpu_addr;   /* cpu addr for system free usage */
    unsigned long virt_uaddr; /* virtual user space address */
} vpu_mem_desc;

typedef struct iram_t {
    unsigned long start;
    unsigned long end;
} iram_t;

#ifdef __cplusplus
extern "C" {
#endif

int IOSystemInit(void *callback);
int IOSystemShutdown(void);
int IOGetPhyMem(vpu_mem_desc *buff);
int IOFreePhyMem(vpu_mem_desc *buff);
int IOGetVirtMem(vpu_mem_desc *buff);
int IOFreeVirtMem(vpu_mem_desc *buff);
int IOWaitForInt(int timeout_in_ms);
int IOGetIramBase(iram_t *iram);
int IOClkGateSet(int on);

#ifdef __cplusplus
}
#endif

#endif /* REBORN_THIRD_PARTY_VPU_IO_H */
