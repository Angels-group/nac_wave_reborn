/*
 * airplay_keys.c - SHA-512 / HKDF-SHA-512 stream key derivation.
 */

#include "airplay_keys.h"
#include "crypto.h"

#include <stdio.h>
#include <string.h>

static void derive_aes_one(const char *prefix, uint64_t cid,
                           const uint8_t session_key[16], uint8_t out[16])
{
    char cid_text[24];
    uint8_t digest[64];
    int n = snprintf(cid_text, sizeof(cid_text), "%llu",
                     (unsigned long long)cid);
    const uint8_t *parts[3];
    size_t lens[3];

    if (n < 0) {
        n = 0;
    }
    parts[0] = (const uint8_t *)prefix;
    lens[0] = strlen(prefix);
    parts[1] = (const uint8_t *)cid_text;
    lens[1] = (size_t)n;
    parts[2] = session_key;
    lens[2] = 16;
    nwr_sha512_parts(parts, lens, 3, digest);
    memcpy(out, digest, 16);
    nwr_secure_zero(digest, sizeof(digest));
}

void nwr_airplay_derive_aes_stream_keys(const uint8_t session_key[16],
                                        uint64_t stream_connection_id,
                                        uint8_t key[16], uint8_t iv[16])
{
    derive_aes_one("AirPlayStreamKey", stream_connection_id, session_key, key);
    derive_aes_one("AirPlayStreamIV", stream_connection_id, session_key, iv);
}

int nwr_airplay_derive_chacha_data_key(const uint8_t shared_secret[32],
                                       uint64_t stream_connection_id,
                                       uint8_t rx_key[32], uint8_t tx_key[32])
{
    char salt[48];
    static const char info_out[] = "DataStream-Output-Encryption-Key";
    static const char info_in[] = "DataStream-Input-Encryption-Key";

    if (!shared_secret || !rx_key || !tx_key) {
        return -1;
    }
    snprintf(salt, sizeof(salt), "DataStream-Salt%llu",
             (unsigned long long)stream_connection_id);
    if (nwr_hkdf_sha512(shared_secret, 32,
                        (const uint8_t *)salt, strlen(salt),
                        (const uint8_t *)info_out, strlen(info_out),
                        rx_key, 32) != 0) {
        return -1;
    }
    if (nwr_hkdf_sha512(shared_secret, 32,
                        (const uint8_t *)salt, strlen(salt),
                        (const uint8_t *)info_in, strlen(info_in),
                        tx_key, 32) != 0) {
        nwr_secure_zero(rx_key, 32);
        return -1;
    }
    return 0;
}
