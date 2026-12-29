/*
 * vpu_decoder.h — a small wrapper around the head unit's hardware video
 * decoder (NXP i.MX6 VPU, libvpu.so.4).
 *
 * It takes an H.264 Annex-B byte stream, one chunk at a time, and calls
 * back with each decoded frame as NV12 (Y plane followed by interleaved
 * CbCr). The caller decides what to do with the frame — write it to a
 * file for a bench test, or hand it to the display path later. This header
 * deliberately exposes none of the underlying vpu_lib types, so the rest
 * of the project never depends on them.
 *
 * Status: written from the public i.MX VPU API, NOT yet run on hardware.
 * See docs/DESIGN_NOTES.md.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_VPU_DECODER_H
#define CARPLAY_CLUSTER_VIDEO_VPU_DECODER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VpuDecoder VpuDecoder;

typedef enum {
    VPU_DEC_OK = 0,
    VPU_DEC_ERR_INIT = -1,      /* vpu_Init / IOSystemInit failed */
    VPU_DEC_ERR_OPEN = -2,      /* vpu_DecOpen failed */
    VPU_DEC_ERR_ALLOC = -3,     /* a physical memory allocation failed */
    VPU_DEC_ERR_SEQ = -4,       /* could not read stream header (SPS/PPS) */
    VPU_DEC_ERR_DECODE = -5,    /* a decode step failed */
    VPU_DEC_ERR_PARAM = -6,     /* bad argument from the caller */
    VPU_DEC_ERR_STATE = -7,     /* called out of the required order */
} VpuDecStatus;

/*
 * One decoded frame, in NV12 layout. Pointers are owned by the decoder and
 * are only valid for the duration of the frame callback; copy out anything
 * you need to keep. width/height are the cropped display size; stride is
 * the buffer row stride (>= width, 16-byte aligned by the VPU).
 */
typedef struct {
    const unsigned char *y;   /* luma plane, height rows of `stride` bytes */
    const unsigned char *uv;  /* interleaved CbCr, height/2 rows of `stride` */
    int width;
    int height;
    int stride;
} VpuFrame;

/*
 * Called once per decoded frame. Return 0 to continue, non-zero to ask the
 * decode loop to stop early. `user` is the pointer passed to vpu_decoder_run.
 */
typedef int (*VpuFrameCallback)(const VpuFrame *frame, void *user);

/*
 * Create a decoder for an H.264 (AVC) Annex-B stream. Returns NULL on
 * failure; when non-NULL, `*status` is VPU_DEC_OK. Pass a non-NULL status
 * to learn why creation failed.
 */
VpuDecoder *vpu_decoder_create(VpuDecStatus *status);

/*
 * Feed the whole Annex-B stream in `data`/`size`, decoding frame by frame
 * and invoking `cb` for each. This is the simple "decode a file" entry
 * point for the bench test. Returns VPU_DEC_OK on a clean end of stream.
 */
VpuDecStatus vpu_decoder_run(VpuDecoder *dec,
                             const unsigned char *data, size_t size,
                             VpuFrameCallback cb, void *user);

/*
 * Streaming entry point: push one chunk of Annex-B (normally one access
 * unit, with SPS/PPS in front) and invoke `cb` for every frame that becomes
 * available.  The first chunk must carry the sequence header (SPS/PPS);
 * chunks may be any size and are buffered until the VPU has room.  The
 * stream is expected to be continuous until the caller destroys the decoder
 * (a new CarPlay SETUP creates a fresh decoder).
 * Returns VPU_DEC_OK on success, or a VPU_DEC_ERR_* code.  Not yet run on
 * hardware: VPU behaviour on short/partial access units is the main unknown.
 */
VpuDecStatus vpu_decoder_push(VpuDecoder *dec,
                              const unsigned char *data, size_t size,
                              VpuFrameCallback cb, void *user);

/* Release everything. Safe to call with NULL. */
void vpu_decoder_destroy(VpuDecoder *dec);

/* Human-readable text for a status code; never NULL. */
const char *vpu_decoder_strstatus(VpuDecStatus status);

#ifdef __cplusplus
}
#endif

#endif /* CARPLAY_CLUSTER_VIDEO_VPU_DECODER_H */
