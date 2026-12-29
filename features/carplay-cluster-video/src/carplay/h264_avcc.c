/*
 * h264_avcc.c - AVCDecoderConfigurationRecord + AVCC/Annex-B helpers.
 */

#include "h264_avcc.h"

#include <stdlib.h>
#include <string.h>

void nwr_avc_config_init(NwrAvcConfig *cfg)
{
    if (cfg) {
        memset(cfg, 0, sizeof(*cfg));
        cfg->nal_length_size = 4;
    }
}

void nwr_avc_config_free(NwrAvcConfig *cfg)
{
    if (!cfg) {
        return;
    }
    free(cfg->sps);
    for (int i = 0; i < NWR_AVC_MAX_PPS; i++) {
        free(cfg->pps[i]);
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->nal_length_size = 4;
}

/* ------------------------------------------------------------------------- */
/* SPS parsing (ITU-T H.264 7.3.2.1.1)                                       */
/* ------------------------------------------------------------------------- */

typedef struct {
    const uint8_t *data;
    size_t bits;
    size_t pos;
    int failed;
} BitReader;

static unsigned br_bit(BitReader *br)
{
    if (br->pos >= br->bits) {
        br->failed = 1;
        return 0;
    }
    unsigned v = (br->data[br->pos >> 3] >> (7 - (br->pos & 7))) & 1u;
    br->pos++;
    return v;
}

static unsigned br_bits(BitReader *br, int count)
{
    unsigned v = 0;
    while (count-- > 0) {
        v = (v << 1) | br_bit(br);
    }
    return v;
}

static unsigned br_ue(BitReader *br)
{
    unsigned zeros = 0;
    while (!br->failed && br_bit(br) == 0) {
        if (++zeros > 31) {
            br->failed = 1;
            return 0;
        }
    }
    return ((1u << zeros) - 1u) + br_bits(br, (int)zeros);
}

static int br_se(BitReader *br)
{
    unsigned v = br_ue(br);
    return (v & 1u) ? (int)((v + 1u) >> 1) : -(int)(v >> 1);
}

static int sps_dimensions(const uint8_t *sps, size_t sps_len,
                          int *width, int *height)
{
    uint8_t rbsp[256];
    size_t rn = 0;
    BitReader br;

    *width = 0;
    *height = 0;
    if (!sps || sps_len < 4) {
        return -1;
    }
    /* Remove the NAL header and emulation-prevention bytes. */
    for (size_t i = 1; i < sps_len; i++) {
        if (i + 2 < sps_len && sps[i] == 0 && sps[i + 1] == 0 &&
            sps[i + 2] == 3) {
            if (rn + 2 > sizeof(rbsp)) {
                return -1;
            }
            rbsp[rn++] = 0;
            rbsp[rn++] = 0;
            i += 2;
            continue;
        }
        if (rn >= sizeof(rbsp)) {
            return -1;
        }
        rbsp[rn++] = sps[i];
    }

    br.data = rbsp;
    br.bits = rn * 8;
    br.pos = 0;
    br.failed = 0;

    unsigned profile_idc = br_bits(&br, 8);
    br_bits(&br, 16); /* constraint flags + level_idc */
    br_ue(&br);       /* seq_parameter_set_id */

    unsigned chroma_format_idc = 1;
    unsigned separate_colour_plane = 0;
    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 ||
        profile_idc == 244 || profile_idc == 44 || profile_idc == 83 ||
        profile_idc == 86 || profile_idc == 118 || profile_idc == 128 ||
        profile_idc == 138 || profile_idc == 139 || profile_idc == 134 ||
        profile_idc == 135) {
        chroma_format_idc = br_ue(&br);
        if (chroma_format_idc == 3) {
            separate_colour_plane = br_bit(&br);
        }
        br_ue(&br); /* bit_depth_luma_minus8 */
        br_ue(&br); /* bit_depth_chroma_minus8 */
        br_bit(&br); /* qpprime_y_zero_transform_bypass_flag */
        if (br_bit(&br)) { /* seq_scaling_matrix_present_flag */
            int count = chroma_format_idc != 3 ? 8 : 12;
            for (int i = 0; i < count && !br.failed; i++) {
                if (!br_bit(&br)) {
                    continue;
                }
                int size = i < 6 ? 16 : 64;
                int last = 8, next = 8;
                for (int j = 0; j < size && !br.failed; j++) {
                    if (next != 0) {
                        int delta = br_se(&br);
                        next = (last + delta + 256) % 256;
                    }
                    last = next == 0 ? last : next;
                }
            }
        }
    }

    br_ue(&br); /* log2_max_frame_num_minus4 */
    unsigned poc_type = br_ue(&br);
    if (poc_type == 0) {
        br_ue(&br);
    } else if (poc_type == 1) {
        br_bit(&br);
        br_se(&br);
        br_se(&br);
        unsigned nref = br_ue(&br);
        if (nref > 128) {
            return -1;
        }
        for (unsigned i = 0; i < nref && !br.failed; i++) {
            br_se(&br);
        }
    }
    br_ue(&br); /* max_num_ref_frames */
    br_bit(&br); /* gaps_in_frame_num_value_allowed_flag */
    unsigned width_mbs = br_ue(&br) + 1;
    unsigned height_map_units = br_ue(&br) + 1;
    unsigned frame_mbs_only = br_bit(&br);
    if (!frame_mbs_only) {
        br_bit(&br); /* mb_adaptive_frame_field_flag */
    }
    br_bit(&br); /* direct_8x8_inference_flag */

    unsigned crop_left = 0, crop_right = 0, crop_top = 0, crop_bottom = 0;
    if (br_bit(&br)) {
        crop_left = br_ue(&br);
        crop_right = br_ue(&br);
        crop_top = br_ue(&br);
        crop_bottom = br_ue(&br);
    }
    if (br.failed || width_mbs == 0 || height_map_units == 0) {
        return -1;
    }

    int crop_unit_x = 1;
    int crop_unit_y = 2 - (int)frame_mbs_only;
    if (!separate_colour_plane) {
        if (chroma_format_idc == 1) {
            crop_unit_x = 2;
            crop_unit_y = 2 * (2 - (int)frame_mbs_only);
        } else if (chroma_format_idc == 2) {
            crop_unit_x = 2;
        }
    }
    int w = (int)(width_mbs * 16u) - (int)(crop_left + crop_right) * crop_unit_x;
    int h = (2 - (int)frame_mbs_only) * (int)(height_map_units * 16u) -
            (int)(crop_top + crop_bottom) * crop_unit_y;
    if (w <= 0 || h <= 0) {
        return -1;
    }
    *width = w;
    *height = h;
    return 0;
}

int nwr_avc_config_parse(const uint8_t *data, size_t len, NwrAvcConfig *cfg)
{
    size_t pos;
    int num_sps, num_pps;

    if (!data || !cfg || len < 7 || data[0] != 1) {
        return -1;
    }
    nwr_avc_config_free(cfg);
    nwr_avc_config_init(cfg);

    cfg->profile = data[1];
    cfg->level = data[3];
    cfg->nal_length_size = (data[4] & 3) + 1;
    pos = 5;

    num_sps = data[pos++] & 0x1f;
    for (int i = 0; i < num_sps; i++) {
        if (pos + 2 > len) {
            goto bad;
        }
        size_t n = ((size_t)data[pos] << 8) | data[pos + 1];
        pos += 2;
        if (n == 0 || pos + n > len) {
            goto bad;
        }
        if (i == 0) {
            cfg->sps = malloc(n);
            if (!cfg->sps) {
                goto bad;
            }
            memcpy(cfg->sps, data + pos, n);
            cfg->sps_len = n;
            if (sps_dimensions(cfg->sps, n, &cfg->width, &cfg->height) != 0) {
                cfg->width = 0;
                cfg->height = 0;
            }
        }
        pos += n;
    }

    if (pos >= len) {
        goto bad;
    }
    num_pps = data[pos++];
    for (int i = 0; i < num_pps; i++) {
        if (pos + 2 > len) {
            goto bad;
        }
        size_t n = ((size_t)data[pos] << 8) | data[pos + 1];
        pos += 2;
        if (n == 0 || pos + n > len) {
            goto bad;
        }
        if (cfg->pps_count < NWR_AVC_MAX_PPS) {
            uint8_t *copy = malloc(n);
            if (!copy) {
                goto bad;
            }
            memcpy(copy, data + pos, n);
            cfg->pps[cfg->pps_count] = copy;
            cfg->pps_len[cfg->pps_count] = n;
            cfg->pps_count++;
        }
        pos += n;
    }
    return 0;

bad:
    nwr_avc_config_free(cfg);
    return -1;
}

/* ------------------------------------------------------------------------- */
/* AVCC access unit -> Annex-B                                              */
/* ------------------------------------------------------------------------- */

static int annexb_append_nal(size_t *out_len, size_t out_cap, uint8_t *out,
                             const uint8_t *nal, size_t nal_len)
{
    if (*out_len + 4 + nal_len > out_cap) {
        return -1;
    }
    out[(*out_len)++] = 0;
    out[(*out_len)++] = 0;
    out[(*out_len)++] = 0;
    out[(*out_len)++] = 1;
    memcpy(out + *out_len, nal, nal_len);
    *out_len += nal_len;
    return 0;
}

int nwr_avc_avcc_to_annexb(const uint8_t *au, size_t len, int nal_length_size,
                           const NwrAvcConfig *cfg, int prepend_config,
                           uint8_t **out, size_t *out_len, int *has_idr)
{
    size_t pos = 0;
    size_t capacity;
    size_t produced = 0;
    uint8_t *buf;
    int idr = 0;
    size_t nals = 0;

    if (!out || !out_len || (!au && len)) {
        return -1;
    }
    *out = NULL;
    *out_len = 0;
    if (has_idr) {
        *has_idr = 0;
    }
    if (nal_length_size < 1 || nal_length_size > 4) {
        return -1;
    }

    /* Count the NAL units first so the output can be allocated once. */
    while (pos < len) {
        if (pos + (size_t)nal_length_size > len) {
            return -1;
        }
        size_t n = 0;
        for (int i = 0; i < nal_length_size; i++) {
            n = (n << 8) | au[pos + (size_t)i];
        }
        pos += (size_t)nal_length_size;
        if (n == 0 || n > len - pos) {
            return -1;
        }
        if (au[pos] & 0x80) {
            return -1;
        }
        if ((au[pos] & 0x1f) == 5) {
            idr = 1;
        }
        nals++;
        pos += n;
    }
    if (nals == 0) {
        return -1;
    }

    capacity = len + nals * 4 + 64;
    if (prepend_config && cfg) {
        capacity += (cfg->sps_len ? cfg->sps_len + 4 : 0);
        for (int i = 0; i < cfg->pps_count; i++) {
            capacity += cfg->pps_len[i] + 4;
        }
    }
    buf = malloc(capacity);
    if (!buf) {
        return -1;
    }

    if (prepend_config && cfg) {
        if (cfg->sps && cfg->sps_len &&
            annexb_append_nal(&produced, capacity, buf, cfg->sps, cfg->sps_len) != 0) {
            free(buf);
            return -1;
        }
        for (int i = 0; i < cfg->pps_count; i++) {
            if (annexb_append_nal(&produced, capacity, buf,
                                  cfg->pps[i], cfg->pps_len[i]) != 0) {
                free(buf);
                return -1;
            }
        }
    }

    pos = 0;
    while (pos < len) {
        size_t n = 0;
        for (int i = 0; i < nal_length_size; i++) {
            n = (n << 8) | au[pos + (size_t)i];
        }
        pos += (size_t)nal_length_size;
        if (annexb_append_nal(&produced, capacity, buf, au + pos, n) != 0) {
            free(buf);
            return -1;
        }
        pos += n;
    }

    *out = buf;
    *out_len = produced;
    if (has_idr) {
        *has_idr = idr;
    }
    return 0;
}
