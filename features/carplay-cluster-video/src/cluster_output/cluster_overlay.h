/*
 * cluster_overlay.h — the external control surface of the cluster output
 * component.
 *
 * The component is an LD_PRELOAD library loaded into the navigation process.
 * It wraps eglSwapBuffers: when a CarPlay frame is available and the swap
 * being made is the instrument-cluster swap, it draws that frame over the
 * cluster back-buffer just before the real swap, so the phone's map replaces
 * whatever the stock navigation drew — on the cluster only, leaving the main
 * screen and the stock navigation otherwise untouched.
 *
 * This header is what the CarPlay side (the decoder/stream side) calls to
 * hand frames in and to turn the override on and off. It exposes nothing
 * about EGL or the hook.
 *
 * Status: written from analysis of the stock render path, NOT run on
 * hardware. See docs/DESIGN_NOTES.md — in particular the still-open question
 * of how the cluster EGLDisplay is told apart from the main-screen one.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_CLUSTER_OVERLAY_H
#define CARPLAY_CLUSTER_VIDEO_CLUSTER_OVERLAY_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Turn the cluster override on or off. While off (the default), the
 * eglSwapBuffers wrapper is a pure pass-through and the cluster behaves
 * exactly as stock. Turn on only while a CarPlay session is actually
 * presenting a navigation stream to the cluster.
 */
void cluster_overlay_set_active(int active);

/* Whether the override is currently on. */
int cluster_overlay_is_active(void);

/*
 * Hand in the latest CarPlay frame as NV12 (Y plane then interleaved CbCr),
 * matching the decoder's output (see ../decoder/vpu_decoder.h). The buffer is
 * copied into an internal staging area, so the caller may reuse or free
 * `y`/`uv` immediately. Thread-safe with respect to the swap hook.
 *
 * width/height are the visible size; stride is the row stride of both planes
 * (>= width). Returns 0 on success, non-zero if the frame was dropped (e.g.
 * override inactive, or staging allocation failed).
 */
int cluster_overlay_submit_nv12(const unsigned char *y,
                                const unsigned char *uv,
                                int width, int height, int stride);

#ifdef __cplusplus
}
#endif

#endif /* CARPLAY_CLUSTER_VIDEO_CLUSTER_OVERLAY_H */
