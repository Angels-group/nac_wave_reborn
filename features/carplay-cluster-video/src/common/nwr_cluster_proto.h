/*
 * nwr_cluster_proto.h - the tiny wire formats between the three processes of
 * carplay-cluster-video.
 *
 *   oip-pi-dipo.service (session hook) -> decoder daemon
 *       SOCK_STREAM /tmp/nwr_carplay_cluster.h264
 *       [u32 little-endian length][Annex-B H.264 access unit]
 *
 *   decoder daemon -> navigation process (cluster_output interposer)
 *       SOCK_STREAM /tmp/nwr_carplay_cluster.frames
 *       [20-byte header: "NVF1", width, height, stride, flags]
 *       followed by stride*height Y bytes and stride*(height/2) CbCr bytes
 *       only when flags has NWR_FRAME_FLAG_ACTIVE set.  An inactive message
 *       (flags == 0, no payload) tells the overlay to step aside again.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_NWR_CLUSTER_PROTO_H
#define CARPLAY_CLUSTER_VIDEO_NWR_CLUSTER_PROTO_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NWR_CARPLAY_H264_SOCKET   "/tmp/nwr_carplay_cluster.h264"
#define NWR_CARPLAY_FRAMES_SOCKET "/tmp/nwr_carplay_cluster.frames"

#define NWR_FRAME_HEADER_SIZE 20u
#define NWR_FRAME_FLAG_ACTIVE 1u

static inline void nwr_put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint32_t nwr_get_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void nwr_frame_header_encode(uint8_t out[NWR_FRAME_HEADER_SIZE],
                                           int width, int height, int stride,
                                           uint32_t flags)
{
    out[0] = 'N';
    out[1] = 'V';
    out[2] = 'F';
    out[3] = '1';
    nwr_put_u32le(out + 4, (uint32_t)width);
    nwr_put_u32le(out + 8, (uint32_t)height);
    nwr_put_u32le(out + 12, (uint32_t)stride);
    nwr_put_u32le(out + 16, flags);
}

static inline int nwr_frame_header_decode(const uint8_t in[NWR_FRAME_HEADER_SIZE],
                                          int *width, int *height, int *stride,
                                          uint32_t *flags)
{
    if (memcmp(in, "NVF1", 4) != 0) {
        return -1;
    }
    if (width) *width = (int)nwr_get_u32le(in + 4);
    if (height) *height = (int)nwr_get_u32le(in + 8);
    if (stride) *stride = (int)nwr_get_u32le(in + 12);
    if (flags) *flags = nwr_get_u32le(in + 16);
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif
