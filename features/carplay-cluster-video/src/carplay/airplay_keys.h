/*
 * airplay_keys.h - per-stream key derivation for CarPlay screen streams.
 *
 * Two session generations exist:
 *
 *  - MFi-SAP / FairPlay sessions (the Wave 2 / older CarPlay stack): the
 *    phone sends a 16-byte AES session key (ekey, encrypted with MFi-SAP or
 *    FairPlay) and a 16-byte IV.  Each screen stream uses AES-128-CTR with
 *    a key and IV derived from that session key and the stream's connection
 *    ID:
 *        key = SHA-512("AirPlayStreamKey" || decimal(cid) || session_key)[0..15]
 *        iv  = SHA-512("AirPlayStreamIV"  || decimal(cid) || session_key)[0..15]
 *    Both streams of one session share the AES-CTR keystream sequence; only
 *    VIDEO_FRAME bodies advance it.
 *
 *  - HomeKit-paired sessions (modern CarPlay): the screen stream is
 *    ChaCha20-Poly1305 keyed from the pair-verify shared secret (32 bytes):
 *        salt = "DataStream-Salt<cid>"
 *        key  = HKDF-SHA-512(salt, shared_secret,
 *                            "DataStream-Output-Encryption-Key")
 *    The receiver decrypts with the Output key (the phone encrypts with it).
 */

#ifndef CARPLAY_CLUSTER_VIDEO_AIRPLAY_KEYS_H
#define CARPLAY_CLUSTER_VIDEO_AIRPLAY_KEYS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void nwr_airplay_derive_aes_stream_keys(const uint8_t session_key[16],
                                        uint64_t stream_connection_id,
                                        uint8_t key[16], uint8_t iv[16]);

int nwr_airplay_derive_chacha_data_key(const uint8_t shared_secret[32],
                                       uint64_t stream_connection_id,
                                       uint8_t rx_key[32], uint8_t tx_key[32]);

#ifdef __cplusplus
}
#endif

#endif
