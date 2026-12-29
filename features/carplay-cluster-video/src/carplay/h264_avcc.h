/*
 * h264_avcc.h - CarPlay H.264 configuration and AVCC -> Annex-B conversion.
 *
 * The screen stream carries:
 *   VIDEO_CONFIG (opcode 1): an AVCDecoderConfigurationRecord (avcC), clear
 *   VIDEO_FRAME  (opcode 0): one access unit of length-prefixed NAL units
 *                            (the length width comes from the avcC)
 *
 * The VPU decoder takes Annex-B (00 00 01 start codes), so this module parses
 * the avcC (including the SPS size/crop), and rewrites each access unit as
 * Annex-B with 4-byte start codes, optionally prepending the SPS and PPS.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_H264_AVCC_H
#define CARPLAY_CLUSTER_VIDEO_H264_AVCC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NWR_AVC_MAX_PPS 4

typedef struct {
    int nal_length_size;      /* 1..4 bytes per NAL length field */
    int profile;
    int level;
    int width;                /* cropped width in pixels, 0 if unknown */
    int height;               /* cropped height in pixels, 0 if unknown */
    uint8_t *sps;
    size_t sps_len;
    uint8_t *pps[NWR_AVC_MAX_PPS];
    size_t pps_len[NWR_AVC_MAX_PPS];
    int pps_count;
} NwrAvcConfig;

void nwr_avc_config_init(NwrAvcConfig *cfg);
void nwr_avc_config_free(NwrAvcConfig *cfg);

/*
 * Parse an AVCDecoderConfigurationRecord.  Returns 0 on success, -1 on a
 * malformed record.  Even when the SPS cannot be parsed for width/height,
 * a structurally valid record is accepted with width/height left at zero.
 */
int nwr_avc_config_parse(const uint8_t *data, size_t len, NwrAvcConfig *cfg);

/*
 * Convert one AVCC access unit into Annex-B.  On success returns 0 and
 * stores a malloc'd buffer in *out (caller frees) and its size in *out_len.
 * *has_idr is set when an IDR slice (NAL type 5) was present.  When
 * prepend_config is non-zero the captured SPS/PPS are written first, which
 * gives the decoder its parameter sets before the first slice.
 * Returns -1 on malformed input.
 */
int nwr_avc_avcc_to_annexb(const uint8_t *au, size_t len, int nal_length_size,
                           const NwrAvcConfig *cfg, int prepend_config,
                           uint8_t **out, size_t *out_len, int *has_idr);

#ifdef __cplusplus
}
#endif

#endif
