/*
 * vpu_decoder.c — H.264 Annex-B decode via the i.MX6 VPU (libvpu.so.4).
 *
 * The call sequence (vpu_Init -> vpu_DecOpen -> fill bitstream ->
 * vpu_DecGetInitialInfo -> allocate and register frame buffers -> loop of
 * vpu_DecStartOneFrame / vpu_WaitForInt / vpu_DecGetOutputInfo -> emit
 * frame -> vpu_DecClrDispFlag) follows the public i.MX VPU usage pattern.
 * It is written from that public API, not copied from any shipped binary,
 * and has NOT been run on hardware yet. See docs/DESIGN_NOTES.md.
 */

#include "vpu_decoder.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vpu_io.h"
#include "vpu_lib.h"

/* Bitstream ring buffer the VPU reads the encoded stream from. 4 MB is the
 * conventional size in the i.MX VPU examples and comfortably holds any
 * single CarPlay screen frame. */
#define BITSTREAM_BUFFER_SIZE (4 * 1024 * 1024)

/* Extra display buffers beyond the codec's reported minimum, so the display
 * side can hold a frame while the decoder works on the next one. */
#define EXTRA_FRAME_BUFFERS 2
#define MAX_FRAME_BUFFERS 32

/* PS (SPS/PPS) save buffer for AVC file-play mode. */
#define PS_SAVE_BUFFER_SIZE (128 * 1024)

/* NV12: VPU decodes to this when chromaInterleave is set. */

/* Bound every vpu_WaitForInt() loop and let the service restart a decoder
 * that never finishes.  A hung VPU call in this process would otherwise
 * freeze the whole cluster-video daemon forever. */
#define VPU_WAIT_TIMEOUT_MS 2000
#define VPU_WAIT_STEP_MS 100

static int wait_not_busy(void)
{
    int waited = 0;
    while (vpu_IsBusy()) {
        if (waited >= VPU_WAIT_TIMEOUT_MS) {
            return -1;
        }
        vpu_WaitForInt(VPU_WAIT_STEP_MS);
        waited += VPU_WAIT_STEP_MS;
    }
    return 0;
}

struct VpuDecoder {
    int vpu_inited;              /* vpu_Init succeeded */
    DecHandle handle;            /* NULL until vpu_DecOpen succeeds */
    int opened;

    vpu_mem_desc bitstream_mem;  /* the 4 MB bitstream ring buffer */
    vpu_mem_desc ps_mem;         /* SPS/PPS save buffer */

    unsigned char *bitstream_virt; /* userspace view of bitstream_mem */

    FrameBuffer fb[MAX_FRAME_BUFFERS];
    vpu_mem_desc fb_mem[MAX_FRAME_BUFFERS];
    int fb_count;

    int stride;                  /* frame buffer row stride */
    int fb_height;               /* frame buffer height (16-aligned) */

    /* Pending Annex-B input for the streaming push API.  Bytes already
     * copied into the VPU ring buffer are dropped from here. */
    unsigned char *pending;
    size_t pending_len;
    size_t pending_off;
    size_t pending_cap;
    int seq_done;                /* initial info read, frame buffers set */
};

static void set_status(VpuDecStatus *out, VpuDecStatus v)
{
    if (out) {
        *out = v;
    }
}

const char *vpu_decoder_strstatus(VpuDecStatus status)
{
    switch (status) {
    case VPU_DEC_OK:        return "ok";
    case VPU_DEC_ERR_INIT:  return "VPU init failed";
    case VPU_DEC_ERR_OPEN:  return "decoder open failed";
    case VPU_DEC_ERR_ALLOC: return "physical memory allocation failed";
    case VPU_DEC_ERR_SEQ:   return "could not read stream header";
    case VPU_DEC_ERR_DECODE:return "decode step failed";
    case VPU_DEC_ERR_PARAM: return "bad argument";
    case VPU_DEC_ERR_STATE: return "called out of order";
    default:                return "unknown error";
    }
}

VpuDecoder *vpu_decoder_create(VpuDecStatus *status)
{
    VpuDecoder *dec = calloc(1, sizeof(*dec));
    if (!dec) {
        set_status(status, VPU_DEC_ERR_ALLOC);
        return NULL;
    }

    if (IOSystemInit(NULL) != 0) {
        set_status(status, VPU_DEC_ERR_INIT);
        free(dec);
        return NULL;
    }
    if (vpu_Init(NULL) != RETCODE_SUCCESS) {
        IOSystemShutdown();
        set_status(status, VPU_DEC_ERR_INIT);
        free(dec);
        return NULL;
    }
    dec->vpu_inited = 1;

    /* Bitstream ring buffer: physically contiguous, with a userspace view. */
    dec->bitstream_mem.size = BITSTREAM_BUFFER_SIZE;
    if (IOGetPhyMem(&dec->bitstream_mem) != 0) {
        set_status(status, VPU_DEC_ERR_ALLOC);
        vpu_decoder_destroy(dec);
        return NULL;
    }
    if (IOGetVirtMem(&dec->bitstream_mem) == -1) {
        set_status(status, VPU_DEC_ERR_ALLOC);
        vpu_decoder_destroy(dec);
        return NULL;
    }
    dec->bitstream_virt = (unsigned char *)dec->bitstream_mem.virt_uaddr;

    dec->ps_mem.size = PS_SAVE_BUFFER_SIZE;
    if (IOGetPhyMem(&dec->ps_mem) != 0) {
        set_status(status, VPU_DEC_ERR_ALLOC);
        vpu_decoder_destroy(dec);
        return NULL;
    }

    DecOpenParam oparam;
    memset(&oparam, 0, sizeof(oparam));
    oparam.bitstreamFormat = STD_AVC;
    oparam.bitstreamBuffer = dec->bitstream_mem.phy_addr;
    oparam.bitstreamBufferSize = BITSTREAM_BUFFER_SIZE;
    oparam.chromaInterleave = 1;       /* NV12 output */
    oparam.reorderEnable = 1;          /* honour H.264 frame reordering */
    oparam.filePlayEnable = 0;         /* streaming (ring buffer) mode */
    oparam.psSaveBuffer = dec->ps_mem.phy_addr;
    oparam.psSaveBufferSize = PS_SAVE_BUFFER_SIZE;

    if (vpu_DecOpen(&dec->handle, &oparam) != RETCODE_SUCCESS) {
        set_status(status, VPU_DEC_ERR_OPEN);
        vpu_decoder_destroy(dec);
        return NULL;
    }
    dec->opened = 1;

    set_status(status, VPU_DEC_OK);
    return dec;
}

/* Copy `len` bytes into the bitstream ring buffer at the VPU's current write
 * pointer and advance it. Returns 0 on success. For the file-play bench this
 * only ever fills from the front, but it respects the wrap boundary so the
 * streaming path can reuse it later. */
static int feed_bitstream(VpuDecoder *dec, const unsigned char *data, Uint32 len)
{
    PhysicalAddress rd, wr;
    Uint32 room;

    if (vpu_DecGetBitstreamBuffer(dec->handle, &rd, &wr, &room) != RETCODE_SUCCESS) {
        return -1;
    }
    if (len > room) {
        len = room; /* only as much as fits; caller loops */
    }

    Uint32 offset = wr - dec->bitstream_mem.phy_addr;
    Uint32 tail = BITSTREAM_BUFFER_SIZE - offset;
    if (len <= tail) {
        memcpy(dec->bitstream_virt + offset, data, len);
    } else {
        memcpy(dec->bitstream_virt + offset, data, tail);
        memcpy(dec->bitstream_virt, data + tail, len - tail);
    }

    if (vpu_DecUpdateBitstreamBuffer(dec->handle, len) != RETCODE_SUCCESS) {
        return -1;
    }
    return (int)len;
}

static VpuDecStatus allocate_frame_buffers(VpuDecoder *dec, const DecInitialInfo *info)
{
    int count = info->minFrameBufferCount + EXTRA_FRAME_BUFFERS;
    if (count > MAX_FRAME_BUFFERS) {
        count = MAX_FRAME_BUFFERS;
    }

    dec->stride = (info->picWidth + 15) & ~15;
    dec->fb_height = (info->picHeight + 15) & ~15;

    /* NV12 size: luma stride*height, chroma stride*height/2. */
    int luma = dec->stride * dec->fb_height;
    int chroma = dec->stride * (dec->fb_height / 2);
    int frame_size = luma + chroma;

    for (int i = 0; i < count; i++) {
        dec->fb_mem[i].size = frame_size;
        if (IOGetPhyMem(&dec->fb_mem[i]) != 0) {
            return VPU_DEC_ERR_ALLOC;
        }
        PhysicalAddress base = dec->fb_mem[i].phy_addr;
        dec->fb[i].strideY = dec->stride;
        dec->fb[i].strideC = dec->stride; /* interleaved CbCr: same stride */
        dec->fb[i].bufY = base;
        dec->fb[i].bufCb = base + luma;
        dec->fb[i].bufCr = base + luma; /* NV12: Cr shares the CbCr plane */
        dec->fb[i].bufMvCol = 0;
        dec->fb_count++;
    }

    DecBufInfo buf_info;
    memset(&buf_info, 0, sizeof(buf_info));
    if (vpu_DecRegisterFrameBuffer(dec->handle, dec->fb, count,
                                   dec->stride, &buf_info) != RETCODE_SUCCESS) {
        return VPU_DEC_ERR_ALLOC;
    }
    return VPU_DEC_OK;
}

/* Map a decoded frame buffer to a userspace NV12 view for the callback.
 * The VPU buffers are physically contiguous; IOGetVirtMem gives a userspace
 * pointer to the same memory. We cache nothing — map, emit, done. */
static int emit_frame(VpuDecoder *dec, const DecOutputInfo *out,
                      VpuFrameCallback cb, void *user)
{
    int idx = out->indexFrameDisplay;
    if (idx < 0 || idx >= dec->fb_count) {
        return 0;
    }

    vpu_mem_desc *mem = &dec->fb_mem[idx];
    if (mem->virt_uaddr == 0) {
        if (IOGetVirtMem(mem) == -1) {
            return 0;
        }
    }

    int luma = dec->stride * dec->fb_height;
    unsigned char *base = (unsigned char *)mem->virt_uaddr;

    VpuFrame frame;
    frame.y = base;
    frame.uv = base + luma;
    frame.stride = dec->stride;
    frame.width = out->decPicWidth > 0 ? out->decPicWidth : dec->stride;
    frame.height = out->decPicHeight > 0 ? out->decPicHeight : dec->fb_height;

    return cb ? cb(&frame, user) : 0;
}

VpuDecStatus vpu_decoder_run(VpuDecoder *dec,
                             const unsigned char *data, size_t size,
                             VpuFrameCallback cb, void *user)
{
    if (!dec || !dec->opened || !data) {
        return VPU_DEC_ERR_PARAM;
    }

    /* Prime the ring buffer, then read the sequence header. */
    size_t fed = 0;
    while (fed < size) {
        int n = feed_bitstream(dec, data + fed, (Uint32)(size - fed));
        if (n < 0) {
            return VPU_DEC_ERR_DECODE;
        }
        if (n == 0) {
            break; /* buffer full; header should be readable now */
        }
        fed += (size_t)n;
        if (fed >= (64 * 1024)) {
            break; /* enough primed to contain SPS/PPS + first slice */
        }
    }

    DecInitialInfo info;
    memset(&info, 0, sizeof(info));
    if (vpu_DecGetInitialInfo(dec->handle, &info) != RETCODE_SUCCESS) {
        return VPU_DEC_ERR_SEQ;
    }
    if (info.picWidth == 0 || info.picHeight == 0) {
        return VPU_DEC_ERR_SEQ;
    }

    VpuDecStatus st = allocate_frame_buffers(dec, &info);
    if (st != VPU_DEC_OK) {
        return st;
    }

    /* Decode loop: keep the ring buffer topped up and pull frames out. */
    int stop = 0;
    while (!stop) {
        if (fed < size) {
            int n = feed_bitstream(dec, data + fed, (Uint32)(size - fed));
            if (n > 0) {
                fed += (size_t)n;
            }
        }

        DecParam param;
        memset(&param, 0, sizeof(param));
        if (vpu_DecStartOneFrame(dec->handle, &param) != RETCODE_SUCCESS) {
            return VPU_DEC_ERR_DECODE;
        }

        /* Wait for the hardware to finish this frame. */
        if (wait_not_busy() != 0) {
            return VPU_DEC_ERR_DECODE;
        }

        DecOutputInfo out;
        memset(&out, 0, sizeof(out));
        if (vpu_DecGetOutputInfo(dec->handle, &out) != RETCODE_SUCCESS) {
            return VPU_DEC_ERR_DECODE;
        }

        /* indexFrameDisplay == -1 with the stream drained means we're done.
         * -2/-3 are "decode ongoing, nothing to display yet". */
        if (out.indexFrameDisplay == -1) {
            break; /* end of stream */
        }
        if (out.indexFrameDisplay >= 0) {
            if (emit_frame(dec, &out, cb, user) != 0) {
                stop = 1;
            }
            vpu_DecClrDispFlag(dec->handle, out.indexFrameDisplay);
        }

        if (out.indexFrameDecoded == -1 && fed >= size) {
            break; /* nothing more to decode and stream exhausted */
        }
    }

    return VPU_DEC_OK;
}

static int pending_append(VpuDecoder *dec, const unsigned char *data, size_t size)
{
    if (size == 0) {
        return 0;
    }
    if (size > SIZE_MAX - dec->pending_len) {
        return -1;
    }
    size_t need = dec->pending_len + size;
    if (need > dec->pending_cap) {
        size_t cap = dec->pending_cap ? dec->pending_cap : 64 * 1024;
        while (cap < need) {
            if (cap > SIZE_MAX / 2) {
                cap = need;
                break;
            }
            cap *= 2;
        }
        unsigned char *np = realloc(dec->pending, cap);
        if (!np) {
            return -1;
        }
        dec->pending = np;
        dec->pending_cap = cap;
    }
    memcpy(dec->pending + dec->pending_len, data, size);
    dec->pending_len += size;
    return 0;
}

static void pending_compact(VpuDecoder *dec)
{
    if (dec->pending_off == 0) {
        return;
    }
    if (dec->pending_off == dec->pending_len) {
        dec->pending_off = 0;
        dec->pending_len = 0;
        return;
    }
    if (dec->pending_off >= 4096 || dec->pending_len - dec->pending_off < 4096) {
        size_t left = dec->pending_len - dec->pending_off;
        memmove(dec->pending, dec->pending + dec->pending_off, left);
        dec->pending_off = 0;
        dec->pending_len = left;
    }
}

static int feed_pending(VpuDecoder *dec, size_t *fed_now)
{
    *fed_now = 0;
    pending_compact(dec);
    while (dec->pending_off < dec->pending_len) {
        size_t remain = dec->pending_len - dec->pending_off;
        int n = feed_bitstream(dec, dec->pending + dec->pending_off,
                               (Uint32)(remain > 0x7fffffffU ? 0x7fffffffU : remain));
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            break; /* ring buffer full; the decoder will free room */
        }
        dec->pending_off += (size_t)n;
        *fed_now += (size_t)n;
    }
    pending_compact(dec);
    return 0;
}

VpuDecStatus vpu_decoder_push(VpuDecoder *dec,
                              const unsigned char *data, size_t size,
                              VpuFrameCallback cb, void *user)
{
    if (!dec || !dec->opened || (!data && size)) {
        return VPU_DEC_ERR_PARAM;
    }
    if (pending_append(dec, data, size) != 0) {
        return VPU_DEC_ERR_ALLOC;
    }

    size_t fed_now = 0;
    if (feed_pending(dec, &fed_now) != 0) {
        return VPU_DEC_ERR_DECODE;
    }
    if (!dec->seq_done) {
        DecInitialInfo info;
        memset(&info, 0, sizeof(info));
        if (vpu_DecGetInitialInfo(dec->handle, &info) != RETCODE_SUCCESS) {
            return VPU_DEC_OK; /* wait for more bytes of the sequence header */
        }
        if (info.picWidth == 0 || info.picHeight == 0) {
            return VPU_DEC_ERR_SEQ;
        }
        VpuDecStatus st = allocate_frame_buffers(dec, &info);
        if (st != VPU_DEC_OK) {
            return st;
        }
        dec->seq_done = 1;
    }

    int have_new = (fed_now > 0);
    for (int iter = 0; iter < 64; iter++) {
        size_t more = 0;
        if (feed_pending(dec, &more) != 0) {
            return VPU_DEC_ERR_DECODE;
        }
        if (!have_new && more == 0) {
            break; /* nothing new has entered the VPU ring buffer */
        }
        have_new = 0;

        DecParam param;
        memset(&param, 0, sizeof(param));
        if (vpu_DecStartOneFrame(dec->handle, &param) != RETCODE_SUCCESS) {
            return VPU_DEC_ERR_DECODE;
        }
        if (wait_not_busy() != 0) {
            return VPU_DEC_ERR_DECODE;
        }
        DecOutputInfo out;
        memset(&out, 0, sizeof(out));
        if (vpu_DecGetOutputInfo(dec->handle, &out) != RETCODE_SUCCESS) {
            return VPU_DEC_ERR_DECODE;
        }
        if (out.indexFrameDisplay >= 0) {
            int stop = emit_frame(dec, &out, cb, user);
            vpu_DecClrDispFlag(dec->handle, out.indexFrameDisplay);
            if (stop) {
                break;
            }
        }
        if (out.indexFrameDecoded < 0) {
            break; /* no complete frame in the bitstream yet */
        }
        /* A complete frame was decoded.  If the caller pushed more than one
         * access unit (or the ring still has pending bytes), run another
         * iteration; otherwise wait for the next push. */
        if (dec->pending_len == 0) {
            break;
        }
    }
    return VPU_DEC_OK;
}

void vpu_decoder_destroy(VpuDecoder *dec)
{
    if (!dec) {
        return;
    }
    if (dec->opened) {
        vpu_DecClose(dec->handle);
    }
    for (int i = 0; i < dec->fb_count; i++) {
        if (dec->fb_mem[i].virt_uaddr) {
            IOFreeVirtMem(&dec->fb_mem[i]);
        }
        IOFreePhyMem(&dec->fb_mem[i]);
    }
    if (dec->bitstream_mem.virt_uaddr) {
        IOFreeVirtMem(&dec->bitstream_mem);
    }
    if (dec->bitstream_mem.phy_addr) {
        IOFreePhyMem(&dec->bitstream_mem);
    }
    if (dec->ps_mem.phy_addr) {
        IOFreePhyMem(&dec->ps_mem);
    }
    if (dec->vpu_inited) {
        vpu_UnInit();
        IOSystemShutdown();
    }
    free(dec->pending);
    free(dec);
}
