/*
 * screen_stream.c - CarPlay stream 111 screen frame parser and decryptor.
 */

#include "screen_stream.h"
#include "airplay_keys.h"

#include <stdlib.h>
#include <string.h>

void nwr_screen_header_parse(const uint8_t raw[NWR_SCREEN_HEADER_SIZE],
                             NwrScreenHeader *hdr)
{
    if (!raw || !hdr) {
        return;
    }
    hdr->body_size = (uint32_t)raw[0] | ((uint32_t)raw[1] << 8) |
                     ((uint32_t)raw[2] << 16) | ((uint32_t)raw[3] << 24);
    hdr->opcode = raw[4];
    memcpy(hdr->small, raw + 5, 3);
    memcpy(hdr->params, raw + 8, 120);
}

void nwr_screen_header_write(const NwrScreenHeader *hdr,
                             uint8_t raw[NWR_SCREEN_HEADER_SIZE])
{
    if (!hdr || !raw) {
        return;
    }
    raw[0] = (uint8_t)hdr->body_size;
    raw[1] = (uint8_t)(hdr->body_size >> 8);
    raw[2] = (uint8_t)(hdr->body_size >> 16);
    raw[3] = (uint8_t)(hdr->body_size >> 24);
    raw[4] = hdr->opcode;
    memcpy(raw + 5, hdr->small, 3);
    memcpy(raw + 8, hdr->params, 120);
}

void nwr_screen_stream_init(NwrScreenStream *s)
{
    memset(s, 0, sizeof(*s));
    s->cipher = NWR_SCREEN_CIPHER_NONE;
    s->max_body = NWR_SCREEN_DEFAULT_MAX_BODY;
    nwr_avc_config_init(&s->avc);
}

int nwr_screen_stream_init_aes(NwrScreenStream *s,
                               const uint8_t session_key[16],
                               uint64_t stream_connection_id)
{
    uint8_t key[16], iv[16];

    if (!s || !session_key) {
        return -1;
    }
    nwr_airplay_derive_aes_stream_keys(session_key, stream_connection_id,
                                       key, iv);
    nwr_aes128ctr_init(&s->aes, key, iv);
    nwr_secure_zero(key, sizeof(key));
    nwr_secure_zero(iv, sizeof(iv));
    s->cipher = NWR_SCREEN_CIPHER_AES_CTR;
    return 0;
}

int nwr_screen_stream_init_chacha(NwrScreenStream *s,
                                  const uint8_t shared_secret[32],
                                  uint64_t stream_connection_id)
{
    uint8_t tx_key[32];

    if (!s || !shared_secret) {
        return -1;
    }
    if (nwr_airplay_derive_chacha_data_key(shared_secret,
                                           stream_connection_id,
                                           s->chacha_rx_key, tx_key) != 0) {
        return -1;
    }
    nwr_secure_zero(tx_key, sizeof(tx_key));
    s->chacha_counter = 0;
    s->cipher = NWR_SCREEN_CIPHER_CHACHA20_POLY1305;
    return 0;
}

void nwr_screen_stream_free(NwrScreenStream *s)
{
    if (!s) {
        return;
    }
    free(s->buf);
    s->buf = NULL;
    s->len = s->cap = 0;
    nwr_avc_config_free(&s->avc);
    nwr_secure_zero(s->chacha_rx_key, sizeof(s->chacha_rx_key));
    nwr_secure_zero(&s->aes, sizeof(s->aes));
    s->cipher = NWR_SCREEN_CIPHER_NONE;
}

static int buffer_reserve(NwrScreenStream *s, size_t extra)
{
    if (extra > SIZE_MAX - s->len) {
        return -1;
    }
    size_t want = s->len + extra;
    if (want <= s->cap) {
        return 0;
    }
    size_t cap = s->cap ? s->cap : 4096;
    while (cap < want) {
        if (cap > SIZE_MAX / 2) {
            cap = want;
            break;
        }
        cap *= 2;
    }
    uint8_t *nb = realloc(s->buf, cap);
    if (!nb) {
        return -1;
    }
    s->buf = nb;
    s->cap = cap;
    return 0;
}

static void chacha_nonce(uint64_t counter, uint8_t nonce[12])
{
    memset(nonce, 0, 4);
    /* HomeKit nonce: four zero bytes, then the 64-bit little-endian counter. */
    for (int i = 0; i < 8; i++) {
        nonce[4 + i] = (uint8_t)(counter >> (i * 8));
    }
}

int nwr_screen_stream_feed(NwrScreenStream *s, const uint8_t *data, size_t len,
                           NwrScreenConfigCb on_config,
                           NwrScreenVideoCb on_video, void *user)
{
    if (!s || (!data && len)) {
        return -1;
    }
    if (len && buffer_reserve(s, len) != 0) {
        return -1;
    }
    if (len) {
        memcpy(s->buf + s->len, data, len);
        s->len += len;
    }

    while (s->len >= NWR_SCREEN_HEADER_SIZE) {
        NwrScreenHeader hdr;
        uint8_t header_copy[NWR_SCREEN_HEADER_SIZE];
        size_t body_size;
        size_t total;

        memcpy(header_copy, s->buf, NWR_SCREEN_HEADER_SIZE);
        nwr_screen_header_parse(header_copy, &hdr);
        body_size = hdr.body_size;
        if (body_size > s->max_body) {
            s->frames_bad++;
            return -1;
        }
        total = NWR_SCREEN_HEADER_SIZE + body_size;
        if (s->len < total) {
            break;
        }

        uint8_t *body = s->buf + NWR_SCREEN_HEADER_SIZE;

        if (hdr.opcode == NWR_SCREEN_OP_VIDEO_CONFIG) {
            if (on_config) {
                /* Parse a copy first; keep the previous config on failure. */
                NwrAvcConfig parsed;
                nwr_avc_config_init(&parsed);
                if (nwr_avc_config_parse(body, body_size, &parsed) == 0) {
                    nwr_avc_config_free(&s->avc);
                    s->avc = parsed;
                    s->have_avc = 1;
                    s->configs++;
                    on_config(body, body_size, &s->avc, user);
                } else {
                    nwr_avc_config_free(&parsed);
                    if (on_config) {
                        on_config(body, body_size, NULL, user);
                    }
                }
            }
        } else if (hdr.opcode == NWR_SCREEN_OP_VIDEO_FRAME) {
            size_t payload_len = body_size;
            int keyframe = 0;

            if (s->cipher == NWR_SCREEN_CIPHER_AES_CTR) {
                nwr_aes128ctr_xor(&s->aes, body, body_size);
            } else if (s->cipher == NWR_SCREEN_CIPHER_CHACHA20_POLY1305) {
                uint8_t nonce[12];
                if (body_size < 16) {
                    s->frames_bad++;
                    return -1;
                }
                payload_len = body_size - 16;
                chacha_nonce(s->chacha_counter, nonce);
                if (nwr_chacha20_poly1305_decrypt(
                        s->chacha_rx_key, nonce,
                        header_copy, NWR_SCREEN_HEADER_SIZE,
                        body, payload_len, body + payload_len,
                        body) != 0) {
                    s->frames_bad++;
                    return -1;
                }
                s->chacha_counter++;
            }

            if (on_video) {
                int nal_len = s->have_avc ? s->avc.nal_length_size : 4;
                uint8_t *annexb = NULL;
                size_t annexb_len = 0;
                int idr = 0;
                if (nwr_avc_avcc_to_annexb(body, payload_len, nal_len,
                                           s->have_avc ? &s->avc : NULL,
                                           s->have_avc != 0,
                                           &annexb, &annexb_len,
                                           &idr) != 0) {
                    s->frames_bad++;
                    return -1;
                }
                keyframe = idr;
                int stop = on_video(annexb, annexb_len, keyframe, user);
                free(annexb);
                s->frames_ok++;
                s->first_frame_done = 1;
                if (stop) {
                    /* Remove the frame before telling the caller we stopped. */
                    memmove(s->buf, s->buf + total, s->len - total);
                    s->len -= total;
                    return 0;
                }
            }
        }
        /* Every other opcode (keepalive, force-keyframe, ignore) is clear
         * and carries nothing to decode; drop it. */

        memmove(s->buf, s->buf + total, s->len - total);
        s->len -= total;
    }
    return 0;
}
