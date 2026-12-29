/*
 * screen_stream.h - CarPlay secondary-screen (stream 111) frame decoder.
 *
 * This is the receiving half of the CarPlay session side.  It consumes the
 * bytes the iPhone sends on the stream-111 TCP connection:
 *
 *   128-byte ScreenHeader (body size, opcode, parameters), then body
 *   opcode 0 VIDEO_FRAME  - encrypted H.264 access unit, AVCC length-prefixed
 *   opcode 1 VIDEO_CONFIG - clear avcC configuration record
 *   opcode 2..5 keepalive / keyframe / ignore - clear, no payload to decode
 *
 * VIDEO_FRAME bodies of an AES-CTR session (MFi-SAP / FairPlay) are
 * decrypted with the continuous stream cipher and carry no tag.  Bodies of
 * a HomeKit-paired session are ChaCha20-Poly1305: the header is AAD, the
 * last 16 bytes are the tag, and the nonce is the 64-bit little-endian
 * frame counter (advanced only after a successful verify).
 *
 * Decrypted access units are turned into H.264 Annex-B and handed to the
 * frame callback; the caller feeds that to the VPU decoder.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_SCREEN_STREAM_H
#define CARPLAY_CLUSTER_VIDEO_SCREEN_STREAM_H

#include <stddef.h>
#include <stdint.h>

#include "crypto.h"
#include "h264_avcc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NWR_SCREEN_HEADER_SIZE 128u
#define NWR_SCREEN_DEFAULT_MAX_BODY (4u * 1024u * 1024u)

typedef enum {
    NWR_SCREEN_OP_VIDEO_FRAME = 0,
    NWR_SCREEN_OP_VIDEO_CONFIG = 1,
    NWR_SCREEN_OP_KEEPALIVE = 2,
    NWR_SCREEN_OP_FORCE_KEYFRAME = 3,
    NWR_SCREEN_OP_IGNORE = 4,
    NWR_SCREEN_OP_KEEPALIVE_BODY = 5,
} NwrScreenOpcode;

typedef struct {
    uint32_t body_size;
    uint8_t opcode;
    uint8_t small[3];
    uint8_t params[120];
} NwrScreenHeader;

void nwr_screen_header_parse(const uint8_t raw[NWR_SCREEN_HEADER_SIZE],
                             NwrScreenHeader *hdr);
void nwr_screen_header_write(const NwrScreenHeader *hdr,
                             uint8_t raw[NWR_SCREEN_HEADER_SIZE]);

typedef enum {
    NWR_SCREEN_CIPHER_NONE = 0,
    NWR_SCREEN_CIPHER_AES_CTR,
    NWR_SCREEN_CIPHER_CHACHA20_POLY1305,
} NwrScreenCipher;

typedef void (*NwrScreenConfigCb)(const uint8_t *avcc, size_t len,
                                  const NwrAvcConfig *cfg, void *user);
typedef int (*NwrScreenVideoCb)(const uint8_t *annexb, size_t len,
                                int keyframe, void *user);

typedef struct {
    int cipher;                 /* NwrScreenCipher */
    NwrAes128Ctr aes;           /* continuous state for AES-CTR */
    uint8_t chacha_rx_key[32];
    uint64_t chacha_counter;    /* nonce counter for incoming frames */

    NwrAvcConfig avc;
    int have_avc;
    int first_frame_done;
    int prepend_config_each_frame;

    uint8_t *buf;
    size_t len;
    size_t cap;
    size_t max_body;

    uint64_t frames_ok;
    uint64_t frames_bad;
    uint64_t configs;
} NwrScreenStream;

void nwr_screen_stream_init(NwrScreenStream *s);
int nwr_screen_stream_init_aes(NwrScreenStream *s,
                               const uint8_t session_key[16],
                               uint64_t stream_connection_id);
int nwr_screen_stream_init_chacha(NwrScreenStream *s,
                                  const uint8_t shared_secret[32],
                                  uint64_t stream_connection_id);
void nwr_screen_stream_free(NwrScreenStream *s);

/*
 * Push received bytes.  The stream may deliver a frame in arbitrary chunks.
 * Returns 0 on success, -1 on a malformed frame, oversize body, or failed
 * ChaCha20-Poly1305 verification.  After -1 the stream should be closed and
 * the session re-established.
 */
int nwr_screen_stream_feed(NwrScreenStream *s, const uint8_t *data, size_t len,
                           NwrScreenConfigCb on_config,
                           NwrScreenVideoCb on_video, void *user);

#ifdef __cplusplus
}
#endif

#endif
