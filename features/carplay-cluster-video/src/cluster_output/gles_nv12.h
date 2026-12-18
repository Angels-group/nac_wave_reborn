/*
 * gles_nv12.h — a tiny GLES2 helper that draws an NV12 frame as a
 * full-viewport quad, converting NV12 (Y + interleaved CbCr) to RGB in a
 * fragment shader.
 *
 * It assumes a GL context is already current (the cluster context, made
 * current by the stock navigation before its swap). It owns two textures
 * (Y and CbCr), one shader program and one vertex buffer, created lazily on
 * first draw and reused afterwards.
 *
 * Status: written from the standard GLES2 NV12 technique, NOT run on
 * hardware.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_GLES_NV12_H
#define CARPLAY_CLUSTER_VIDEO_GLES_NV12_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GlesNv12 GlesNv12;

/* Create the renderer. Returns NULL on failure. Must be called with the
 * target GL context current. */
GlesNv12 *gles_nv12_create(void);

/*
 * Upload an NV12 frame and draw it over the current viewport region
 * [0,0,vp_width,vp_height]. `stride` is the row stride of both planes.
 * Returns 0 on success, non-zero on a GL error. Must be called with the same
 * context current as gles_nv12_create.
 */
int gles_nv12_draw(GlesNv12 *r,
                   const unsigned char *y, const unsigned char *uv,
                   int width, int height, int stride,
                   int vp_width, int vp_height);

/* Destroy the renderer (GL objects freed). Must be called with the context
 * current. Safe with NULL. */
void gles_nv12_destroy(GlesNv12 *r);

#ifdef __cplusplus
}
#endif

#endif /* CARPLAY_CLUSTER_VIDEO_GLES_NV12_H */
