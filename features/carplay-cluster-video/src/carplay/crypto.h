/*
 * crypto.h - the small set of primitives the CarPlay cluster stream needs.
 *
 * All of these are implemented here from their public specifications (FIPS
 * 180-4, RFC 5869, RFC 8439, FIPS 197) so the feature has no dependency on
 * the target's OpenSSL version and can be exercised on the host.  The
 * CarPlay protocol only needs:
 *
 *   SHA-512 / HMAC-SHA-512 / HKDF-SHA-512  stream key derivation
 *   AES-128-CTR                            screen streams of MFi-SAP / FairPlay sessions
 *   ChaCha20-Poly1305                      screen streams of HomeKit-paired sessions
 */

#ifndef CARPLAY_CLUSTER_VIDEO_CRYPTO_H
#define CARPLAY_CLUSTER_VIDEO_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SHA-512 over one buffer, and over a list of parts without joining them. */
void nwr_sha512(const uint8_t *data, size_t len, uint8_t out[64]);
void nwr_sha512_parts(const uint8_t *const *parts, const size_t *lens,
                      size_t count, uint8_t out[64]);

void nwr_hmac_sha512(const uint8_t *key, size_t key_len,
                     const uint8_t *data, size_t data_len, uint8_t out[64]);

/*
 * RFC 5869 HKDF with SHA-512.  `okm_len` may be up to 255 * 64 bytes; the
 * CarPlay key derivation uses 32 bytes.
 */
int nwr_hkdf_sha512(const uint8_t *ikm, size_t ikm_len,
                    const uint8_t *salt, size_t salt_len,
                    const uint8_t *info, size_t info_len,
                    uint8_t *okm, size_t okm_len);

/* AES-128 in counter mode (big-endian 128-bit counter, as OpenSSL's AES-CTR). */
typedef struct {
    uint32_t rk[44];
    uint8_t counter[16];
    uint8_t stream[16];
    size_t pos;
} NwrAes128Ctr;

void nwr_aes128ctr_init(NwrAes128Ctr *ctx, const uint8_t key[16], const uint8_t iv[16]);
void nwr_aes128ctr_xor(NwrAes128Ctr *ctx, uint8_t *data, size_t len);

/* One AES-128 block encryption, exposed for tests. */
void nwr_aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);

/*
 * ChaCha20-Poly1305 AEAD (RFC 8439).  The nonce is 12 bytes; the caller builds
 * it from CarPlay's 64-bit little-endian frame counter (four zero bytes,
 * then the counter).
 *
 * Decrypt verifies the 16-byte tag at the end of `ciphertext` before writing
 * any plaintext.  `plaintext` may alias `ciphertext`; it is written only on
 * success.  Returns 0 on success, -1 on a bad tag or bad arguments.
 */
int nwr_chacha20_poly1305_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *plaintext, size_t plaintext_len,
                                  uint8_t *ciphertext, uint8_t tag[16]);

int nwr_chacha20_poly1305_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *ciphertext, size_t ciphertext_len,
                                  const uint8_t tag[16], uint8_t *plaintext);

void nwr_secure_zero(void *p, size_t n);

#ifdef __cplusplus
}
#endif

#endif
