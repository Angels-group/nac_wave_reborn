/*
 * crypto.c - SHA-512, HKDF-SHA-512, AES-128-CTR and ChaCha20-Poly1305.
 *
 * Plain portable C11, no external dependencies.  The code is not written
 * for constant-time operation on the AES S-box lookup; the stream keys it
 * handles are per-session media keys, not long-term secrets.
 */

#include "crypto.h"

#include <string.h>

/* ------------------------------------------------------------------------- */
/* SHA-512 (FIPS 180-4)                                                      */
/* ------------------------------------------------------------------------- */

static const uint64_t SHA512_K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

typedef struct {
    uint64_t state[8];
    uint64_t total_lo;
    uint64_t total_hi;
    uint8_t block[128];
    size_t used;
} Sha512Ctx;

static uint64_t rotr64(uint64_t v, unsigned n)
{
    return (v >> n) | (v << (64 - n));
}

static uint64_t load64_be(const uint8_t *p)
{
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
           ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
           ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}

static void store64_be(uint8_t *p, uint64_t v)
{
    p[0] = (uint8_t)(v >> 56);
    p[1] = (uint8_t)(v >> 48);
    p[2] = (uint8_t)(v >> 40);
    p[3] = (uint8_t)(v >> 32);
    p[4] = (uint8_t)(v >> 24);
    p[5] = (uint8_t)(v >> 16);
    p[6] = (uint8_t)(v >> 8);
    p[7] = (uint8_t)v;
}

static void sha512_compress(uint64_t state[8], const uint8_t block[128])
{
    uint64_t w[80];
    size_t i;

    for (i = 0; i < 16; i++) {
        w[i] = load64_be(block + i * 8);
    }
    for (i = 16; i < 80; i++) {
        uint64_t s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint64_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint64_t e = state[4], f = state[5], g = state[6], h = state[7];

    for (i = 0; i < 80; i++) {
        uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        uint64_t ch = (e & f) ^ (~e & g);
        uint64_t temp1 = h + S1 + ch + SHA512_K[i] + w[i];
        uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

static void sha512_init(Sha512Ctx *ctx)
{
    static const uint64_t iv[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
        0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
        0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
    };
    memcpy(ctx->state, iv, sizeof(iv));
    ctx->total_lo = 0;
    ctx->total_hi = 0;
    ctx->used = 0;
}

static void sha512_update(Sha512Ctx *ctx, const uint8_t *data, size_t len)
{
    ctx->total_lo += (uint64_t)len;
    if (ctx->total_lo < (uint64_t)len) {
        ctx->total_hi++;
    }
    if (ctx->used) {
        size_t take = sizeof(ctx->block) - ctx->used;
        if (take > len) {
            take = len;
        }
        memcpy(ctx->block + ctx->used, data, take);
        ctx->used += take;
        data += take;
        len -= take;
        if (ctx->used == sizeof(ctx->block)) {
            sha512_compress(ctx->state, ctx->block);
            ctx->used = 0;
        }
    }
    while (len >= sizeof(ctx->block)) {
        sha512_compress(ctx->state, data);
        data += sizeof(ctx->block);
        len -= sizeof(ctx->block);
    }
    if (len) {
        memcpy(ctx->block, data, len);
        ctx->used = len;
    }
}

static void sha512_final(Sha512Ctx *ctx, uint8_t out[64])
{
    uint64_t bits_lo = ctx->total_lo << 3;
    uint64_t bits_hi = (ctx->total_hi << 3) | (ctx->total_lo >> 61);

    ctx->block[ctx->used++] = 0x80;
    if (ctx->used > 112) {
        memset(ctx->block + ctx->used, 0, sizeof(ctx->block) - ctx->used);
        sha512_compress(ctx->state, ctx->block);
        ctx->used = 0;
    }
    memset(ctx->block + ctx->used, 0, 112 - ctx->used);
    store64_be(ctx->block + 112, bits_hi);
    store64_be(ctx->block + 120, bits_lo);
    sha512_compress(ctx->state, ctx->block);

    for (size_t i = 0; i < 8; i++) {
        store64_be(out + i * 8, ctx->state[i]);
    }
    nwr_secure_zero(ctx, sizeof(*ctx));
}

void nwr_sha512(const uint8_t *data, size_t len, uint8_t out[64])
{
    Sha512Ctx ctx;
    sha512_init(&ctx);
    if (len) {
        sha512_update(&ctx, data, len);
    }
    sha512_final(&ctx, out);
}

void nwr_sha512_parts(const uint8_t *const *parts, const size_t *lens,
                      size_t count, uint8_t out[64])
{
    Sha512Ctx ctx;
    sha512_init(&ctx);
    for (size_t i = 0; i < count; i++) {
        if (lens[i]) {
            sha512_update(&ctx, parts[i], lens[i]);
        }
    }
    sha512_final(&ctx, out);
}

void nwr_hmac_sha512(const uint8_t *key, size_t key_len,
                     const uint8_t *data, size_t data_len, uint8_t out[64])
{
    uint8_t pad[128];
    uint8_t inner[64];
    uint8_t key_hash[64];
    Sha512Ctx ctx;

    if (key_len > sizeof(pad)) {
        nwr_sha512(key, key_len, key_hash);
        key = key_hash;
        key_len = sizeof(key_hash);
    }
    memset(pad, 0x36, sizeof(pad));
    for (size_t i = 0; i < key_len; i++) {
        pad[i] ^= key[i];
    }
    sha512_init(&ctx);
    sha512_update(&ctx, pad, sizeof(pad));
    if (data_len) {
        sha512_update(&ctx, data, data_len);
    }
    sha512_final(&ctx, inner);

    for (size_t i = 0; i < sizeof(pad); i++) {
        pad[i] ^= 0x36 ^ 0x5c;
    }
    sha512_init(&ctx);
    sha512_update(&ctx, pad, sizeof(pad));
    sha512_update(&ctx, inner, sizeof(inner));
    sha512_final(&ctx, out);

    nwr_secure_zero(pad, sizeof(pad));
    nwr_secure_zero(inner, sizeof(inner));
    nwr_secure_zero(key_hash, sizeof(key_hash));
}

int nwr_hkdf_sha512(const uint8_t *ikm, size_t ikm_len,
                    const uint8_t *salt, size_t salt_len,
                    const uint8_t *info, size_t info_len,
                    uint8_t *okm, size_t okm_len)
{
    uint8_t zero_salt[64];
    uint8_t prk[64];
    uint8_t t[64];
    size_t done = 0;
    uint8_t counter = 1;

    if (!okm && okm_len) {
        return -1;
    }
    if (okm_len > 255u * 64u) {
        return -1;
    }
    if (!salt || salt_len == 0) {
        memset(zero_salt, 0, sizeof(zero_salt));
        salt = zero_salt;
        salt_len = sizeof(zero_salt);
    }
    nwr_hmac_sha512(salt, salt_len, ikm, ikm_len, prk);

    while (done < okm_len) {
        uint8_t block[64 + 128 + 1];
        size_t tlen = done ? 64 : 0;
        size_t pos = 0;
        size_t take;

        if (tlen) {
            memcpy(block + pos, t, tlen);
            pos += tlen;
        }
        if (info_len > 128) {
            nwr_secure_zero(prk, sizeof(prk));
            nwr_secure_zero(t, sizeof(t));
            return -1;
        }
        if (info_len) {
            memcpy(block + pos, info, info_len);
            pos += info_len;
        }
        block[pos++] = counter++;
        nwr_hmac_sha512(prk, sizeof(prk), block, pos, t);
        take = okm_len - done;
        if (take > 64) {
            take = 64;
        }
        memcpy(okm + done, t, take);
        done += take;
    }
    nwr_secure_zero(prk, sizeof(prk));
    nwr_secure_zero(t, sizeof(t));
    return 0;
}

/* ------------------------------------------------------------------------- */
/* AES-128 (FIPS 197), encryption direction only                             */
/* ------------------------------------------------------------------------- */

static uint8_t aes_sbox[256];
static int aes_sbox_ready;

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) {
            p ^= a;
        }
        uint8_t hi = a & 0x80;
        a <<= 1;
        if (hi) {
            a ^= 0x1b;
        }
        b >>= 1;
    }
    return p;
}

static uint8_t gf_inv(uint8_t a)
{
    if (!a) {
        return 0;
    }
    /* a^254 in GF(2^8) by square-and-multiply. */
    uint8_t r = 1;
    uint8_t power = a;
    unsigned e = 254;
    while (e) {
        if (e & 1) {
            r = gf_mul(r, power);
        }
        power = gf_mul(power, power);
        e >>= 1;
    }
    return r;
}

static void aes_init_sbox(void)
{
    if (aes_sbox_ready) {
        return;
    }
    for (int i = 0; i < 256; i++) {
        uint8_t inv = gf_inv((uint8_t)i);
        uint8_t s = inv ^ (uint8_t)((inv << 1) | (inv >> 7)) ^
                    (uint8_t)((inv << 2) | (inv >> 6)) ^
                    (uint8_t)((inv << 3) | (inv >> 5)) ^
                    (uint8_t)((inv << 4) | (inv >> 4)) ^ 0x63;
        aes_sbox[i] = s;
    }
    aes_sbox_ready = 1;
}

static void aes_sub_word(uint8_t w[4])
{
    for (int i = 0; i < 4; i++) {
        w[i] = aes_sbox[w[i]];
    }
}

static void aes_rot_word(uint8_t w[4])
{
    uint8_t t = w[0];
    w[0] = w[1];
    w[1] = w[2];
    w[2] = w[3];
    w[3] = t;
}

static void aes_expand_key(const uint8_t key[16], uint32_t rk[44])
{
    uint8_t rcon = 0x01;
    for (int i = 0; i < 4; i++) {
        rk[i] = ((uint32_t)key[i * 4] << 24) | ((uint32_t)key[i * 4 + 1] << 16) |
                ((uint32_t)key[i * 4 + 2] << 8) | (uint32_t)key[i * 4 + 3];
    }
    for (int i = 4; i < 44; i++) {
        uint32_t temp = rk[i - 1];
        if (i % 4 == 0) {
            uint8_t b[4] = { (uint8_t)(temp >> 24), (uint8_t)(temp >> 16),
                             (uint8_t)(temp >> 8), (uint8_t)temp };
            aes_sub_word(b);
            aes_rot_word(b);
            b[0] ^= rcon;
            rcon = gf_mul(rcon, 2);
            temp = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
                   ((uint32_t)b[2] << 8) | (uint32_t)b[3];
        }
        rk[i] = rk[i - 4] ^ temp;
    }
}

static void aes_encrypt_block_rk(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    memcpy(s, in, 16);

    for (int i = 0; i < 4; i++) {
        s[i * 4 + 0] ^= (uint8_t)(rk[i] >> 24);
        s[i * 4 + 1] ^= (uint8_t)(rk[i] >> 16);
        s[i * 4 + 2] ^= (uint8_t)(rk[i] >> 8);
        s[i * 4 + 3] ^= (uint8_t)rk[i];
    }

    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        /* SubBytes + ShiftRows (state is column-major: index 4*col + row) */
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 4; c++) {
                t[c * 4 + r] = aes_sbox[s[((c + r) % 4) * 4 + r]];
            }
        }
        if (round != 10) {
            /* MixColumns */
            for (int c = 0; c < 4; c++) {
                uint8_t a0 = t[c * 4 + 0];
                uint8_t a1 = t[c * 4 + 1];
                uint8_t a2 = t[c * 4 + 2];
                uint8_t a3 = t[c * 4 + 3];
                s[c * 4 + 0] = gf_mul(a0, 2) ^ gf_mul(a1, 3) ^ a2 ^ a3;
                s[c * 4 + 1] = a0 ^ gf_mul(a1, 2) ^ gf_mul(a2, 3) ^ a3;
                s[c * 4 + 2] = a0 ^ a1 ^ gf_mul(a2, 2) ^ gf_mul(a3, 3);
                s[c * 4 + 3] = gf_mul(a0, 3) ^ a1 ^ a2 ^ gf_mul(a3, 2);
            }
        } else {
            memcpy(s, t, 16);
        }
        for (int i = 0; i < 4; i++) {
            s[i * 4 + 0] ^= (uint8_t)(rk[round * 4 + i] >> 24);
            s[i * 4 + 1] ^= (uint8_t)(rk[round * 4 + i] >> 16);
            s[i * 4 + 2] ^= (uint8_t)(rk[round * 4 + i] >> 8);
            s[i * 4 + 3] ^= (uint8_t)rk[round * 4 + i];
        }
    }
    memcpy(out, s, 16);
}

void nwr_aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint32_t rk[44];
    aes_init_sbox();
    aes_expand_key(key, rk);
    aes_encrypt_block_rk(rk, in, out);
    nwr_secure_zero(rk, sizeof(rk));
}

void nwr_aes128ctr_init(NwrAes128Ctr *ctx, const uint8_t key[16], const uint8_t iv[16])
{
    aes_init_sbox();
    aes_expand_key(key, ctx->rk);
    memcpy(ctx->counter, iv, 16);
    memset(ctx->stream, 0, sizeof(ctx->stream));
    ctx->pos = sizeof(ctx->stream);
}

static void aes_ctr_increment(uint8_t counter[16])
{
    for (int i = 15; i >= 0; i--) {
        if (++counter[i] != 0) {
            break;
        }
    }
}

void nwr_aes128ctr_xor(NwrAes128Ctr *ctx, uint8_t *data, size_t len)
{
    size_t i = 0;
    while (i < len) {
        if (ctx->pos == sizeof(ctx->stream)) {
            uint8_t block[16];
            aes_encrypt_block_rk(ctx->rk, ctx->counter, block);
            memcpy(ctx->stream, block, 16);
            aes_ctr_increment(ctx->counter);
            ctx->pos = 0;
        }
        data[i] ^= ctx->stream[ctx->pos++];
        i++;
    }
}

/* ------------------------------------------------------------------------- */
/* ChaCha20 (RFC 8439)                                                       */
/* ------------------------------------------------------------------------- */

static uint32_t load32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t rotl32(uint32_t v, unsigned n)
{
    return (v << n) | (v >> (32 - n));
}

#define CHACHA_QR(a, b, c, d) do { \
    (a) += (b); (d) ^= (a); (d) = rotl32((d), 16); \
    (c) += (d); (b) ^= (c); (b) = rotl32((b), 12); \
    (a) += (b); (d) ^= (a); (d) = rotl32((d), 8); \
    (c) += (d); (b) ^= (c); (b) = rotl32((b), 7); \
} while (0)

static void chacha20_block(const uint8_t key[32], uint32_t counter,
                           const uint8_t nonce[12], uint8_t out[64])
{
    uint32_t state[16];
    uint32_t x[16];

    state[0] = 0x61707865u;
    state[1] = 0x3320646eu;
    state[2] = 0x79622d32u;
    state[3] = 0x6b206574u;
    for (int i = 0; i < 8; i++) {
        state[4 + i] = load32_le(key + i * 4);
    }
    state[12] = counter;
    state[13] = load32_le(nonce);
    state[14] = load32_le(nonce + 4);
    state[15] = load32_le(nonce + 8);
    memcpy(x, state, sizeof(state));

    for (int i = 0; i < 10; i++) {
        CHACHA_QR(x[0], x[4], x[8], x[12]);
        CHACHA_QR(x[1], x[5], x[9], x[13]);
        CHACHA_QR(x[2], x[6], x[10], x[14]);
        CHACHA_QR(x[3], x[7], x[11], x[15]);
        CHACHA_QR(x[0], x[5], x[10], x[15]);
        CHACHA_QR(x[1], x[6], x[11], x[12]);
        CHACHA_QR(x[2], x[7], x[8], x[13]);
        CHACHA_QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; i++) {
        store32_le(out + i * 4, x[i] + state[i]);
    }
    nwr_secure_zero(x, sizeof(x));
    nwr_secure_zero(state, sizeof(state));
}

static void chacha20_xor(const uint8_t key[32], uint32_t counter,
                         const uint8_t nonce[12], uint8_t *data, size_t len)
{
    uint8_t block[64];
    size_t off = 0;
    while (off < len) {
        chacha20_block(key, counter++, nonce, block);
        size_t take = len - off;
        if (take > 64) {
            take = 64;
        }
        for (size_t i = 0; i < take; i++) {
            data[off + i] ^= block[i];
        }
        off += take;
    }
    nwr_secure_zero(block, sizeof(block));
}

/* ------------------------------------------------------------------------- */
/* Poly1305 (RFC 8439, 26-bit limbs)                                         */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t buf[16];
    size_t leftover;
} Poly1305;

static void poly1305_init(Poly1305 *st, const uint8_t key[32])
{
    uint32_t t0 = load32_le(key + 0);
    uint32_t t1 = load32_le(key + 4);
    uint32_t t2 = load32_le(key + 8);
    uint32_t t3 = load32_le(key + 12);

    st->r[0] = t0 & 0x3ffffffu;
    st->r[1] = ((t0 >> 26) | (t1 << 6)) & 0x3ffff03u;
    st->r[2] = ((t1 >> 20) | (t2 << 12)) & 0x3ffc0ffu;
    st->r[3] = ((t2 >> 14) | (t3 << 18)) & 0x3f03fffu;
    st->r[4] = (t3 >> 8) & 0x00fffffu;
    memset(st->h, 0, sizeof(st->h));
    for (int i = 0; i < 4; i++) {
        st->pad[i] = load32_le(key + 16 + i * 4);
    }
    st->leftover = 0;
}

static void poly1305_blocks(Poly1305 *st, const uint8_t *m, size_t bytes, int final)
{
    const uint32_t mask = 0x3ffffffu;
    uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];

    while (bytes > 0) {
        uint32_t t0 = load32_le(m + 0);
        uint32_t t1 = load32_le(m + 4);
        uint32_t t2 = load32_le(m + 8);
        uint32_t t3 = load32_le(m + 12);
        uint64_t d0, d1, d2, d3, d4;
        uint32_t c;

        if (!final) {
            h0 += t0 & mask;
            h1 += ((t0 >> 26) | (t1 << 6)) & mask;
            h2 += ((t1 >> 20) | (t2 << 12)) & mask;
            h3 += ((t2 >> 14) | (t3 << 18)) & mask;
            h4 += (t3 >> 8) | (1u << 24);
        } else {
            h0 += t0 & mask;
            h1 += ((t0 >> 26) | (t1 << 6)) & mask;
            h2 += ((t1 >> 20) | (t2 << 12)) & mask;
            h3 += ((t2 >> 14) | (t3 << 18)) & mask;
            h4 += t3 >> 8;
        }

        d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * (5u * r4) + (uint64_t)h2 * (5u * r3) +
             (uint64_t)h3 * (5u * r2) + (uint64_t)h4 * (5u * r1);
        d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * (5u * r4) +
             (uint64_t)h3 * (5u * r3) + (uint64_t)h4 * (5u * r2);
        d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 +
             (uint64_t)h3 * (5u * r4) + (uint64_t)h4 * (5u * r3);
        d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 +
             (uint64_t)h3 * r0 + (uint64_t)h4 * (5u * r4);
        d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 +
             (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

        c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & mask;
        d1 += c; c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & mask;
        d2 += c; c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & mask;
        d3 += c; c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & mask;
        d4 += c; c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & mask;
        h0 += c * 5; c = h0 >> 26; h0 &= mask; h1 += c;

        m += 16;
        bytes -= 16;
    }

    st->h[0] = h0;
    st->h[1] = h1;
    st->h[2] = h2;
    st->h[3] = h3;
    st->h[4] = h4;
    (void)r0; (void)r1; (void)r2; (void)r3; (void)r4;
}

static void poly1305_update(Poly1305 *st, const uint8_t *data, size_t len)
{
    if (st->leftover) {
        size_t take = 16 - st->leftover;
        if (take > len) {
            take = len;
        }
        memcpy(st->buf + st->leftover, data, take);
        st->leftover += take;
        data += take;
        len -= take;
        if (st->leftover == 16) {
            poly1305_blocks(st, st->buf, 16, 0);
            st->leftover = 0;
        }
    }
    if (len >= 16) {
        size_t blocks = len / 16;
        poly1305_blocks(st, data, blocks * 16, 0);
        data += blocks * 16;
        len -= blocks * 16;
    }
    if (len) {
        memcpy(st->buf, data, len);
        st->leftover = len;
    }
}

static void poly1305_finish(Poly1305 *st, uint8_t mac[16])
{
    const uint32_t mask = 0x3ffffffu;
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t g0, g1, g2, g3, g4, c, nmask;
    uint64_t f0, f1, f2, f3;
    uint32_t f4;

    if (st->leftover) {
        st->buf[st->leftover++] = 1;
        while (st->leftover < 16) {
            st->buf[st->leftover++] = 0;
        }
        poly1305_blocks(st, st->buf, 16, 1);
        h0 = st->h[0]; h1 = st->h[1]; h2 = st->h[2]; h3 = st->h[3]; h4 = st->h[4];
    }

    c = h1 >> 26; h1 &= mask; h2 += c; c = h2 >> 26; h2 &= mask;
    h3 += c; c = h3 >> 26; h3 &= mask; h4 += c; c = h4 >> 26; h4 &= mask;
    h0 += c * 5; c = h0 >> 26; h0 &= mask; h1 += c;

    g0 = h0 + 5; c = g0 >> 26; g0 &= mask;
    g1 = h1 + c; c = g1 >> 26; g1 &= mask;
    g2 = h2 + c; c = g2 >> 26; g2 &= mask;
    g3 = h3 + c; c = g3 >> 26; g3 &= mask;
    g4 = h4 + c - (1u << 26);
    nmask = (g4 >> 31) - 1u; /* non-negative g4 -> 0xffffffff, borrow -> 0 */
    g0 &= nmask; g1 &= nmask; g2 &= nmask; g3 &= nmask; g4 &= nmask;
    nmask = ~nmask;
    h0 = (h0 & nmask) | g0;
    h1 = (h1 & nmask) | g1;
    h2 = (h2 & nmask) | g2;
    h3 = (h3 & nmask) | g3;
    h4 = (h4 & nmask) | g4;

    /* h += pad (4 x 32-bit little-endian words), then serialize low 128 bits. */
    f0 = (uint64_t)(uint32_t)(h0 | (h1 << 26)) + st->pad[0];
    f1 = (uint64_t)(uint32_t)((h1 >> 6) | (h2 << 20)) + st->pad[1] + (f0 >> 32);
    f2 = (uint64_t)(uint32_t)((h2 >> 12) | (h3 << 14)) + st->pad[2] + (f1 >> 32);
    f3 = (uint64_t)(uint32_t)((h3 >> 18) | (h4 << 8)) + st->pad[3] + (f2 >> 32);
    f4 = 0;
    (void)f4;

    store32_le(mac + 0, (uint32_t)f0);
    store32_le(mac + 4, (uint32_t)f1);
    store32_le(mac + 8, (uint32_t)f2);
    store32_le(mac + 12, (uint32_t)f3);
    nwr_secure_zero(st, sizeof(*st));
}

static int poly1305_verify(const uint8_t a[16], const uint8_t b[16])
{
    uint8_t diff = 0;
    for (int i = 0; i < 16; i++) {
        diff |= a[i] ^ b[i];
    }
    return diff == 0;
}

static void chacha_poly_tag(const uint8_t poly_key[32],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *ciphertext, size_t ct_len,
                            uint8_t tag[16])
{
    static const uint8_t zeros[16] = {0};
    Poly1305 p;
    uint8_t lens[16];

    poly1305_init(&p, poly_key);
    if (aad_len) {
        poly1305_update(&p, aad, aad_len);
    }
    if (aad_len & 15) {
        poly1305_update(&p, zeros, 16 - (aad_len & 15));
    }
    if (ct_len) {
        poly1305_update(&p, ciphertext, ct_len);
    }
    if (ct_len & 15) {
        poly1305_update(&p, zeros, 16 - (ct_len & 15));
    }
    for (int i = 0; i < 8; i++) {
        lens[i] = (uint8_t)(((uint64_t)aad_len >> (i * 8)) & 0xff);
        lens[8 + i] = (uint8_t)(((uint64_t)ct_len >> (i * 8)) & 0xff);
    }
    poly1305_update(&p, lens, 16);
    poly1305_finish(&p, tag);
}

int nwr_chacha20_poly1305_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *plaintext, size_t plaintext_len,
                                  uint8_t *ciphertext, uint8_t tag[16])
{
    uint8_t block0[64];
    uint8_t poly_key[32];

    if (!key || !nonce || !ciphertext || !tag ||
        (!plaintext && plaintext_len) || (!aad && aad_len)) {
        return -1;
    }
    chacha20_block(key, 0, nonce, block0);
    memcpy(poly_key, block0, 32);
    nwr_secure_zero(block0, sizeof(block0));

    if (plaintext_len) {
        memcpy(ciphertext, plaintext, plaintext_len);
        chacha20_xor(key, 1, nonce, ciphertext, plaintext_len);
    }
    chacha_poly_tag(poly_key, aad, aad_len, ciphertext, plaintext_len, tag);
    nwr_secure_zero(poly_key, sizeof(poly_key));
    return 0;
}

int nwr_chacha20_poly1305_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *ciphertext, size_t ciphertext_len,
                                  const uint8_t tag[16], uint8_t *plaintext)
{
    uint8_t block0[64];
    uint8_t poly_key[32];
    uint8_t expected[16];

    if (!key || !nonce || !tag || (!ciphertext && ciphertext_len) ||
        (!plaintext && ciphertext_len) || (!aad && aad_len)) {
        return -1;
    }
    chacha20_block(key, 0, nonce, block0);
    memcpy(poly_key, block0, 32);
    nwr_secure_zero(block0, sizeof(block0));

    chacha_poly_tag(poly_key, aad, aad_len, ciphertext, ciphertext_len, expected);
    int ok = poly1305_verify(expected, tag);
    nwr_secure_zero(poly_key, sizeof(poly_key));
    if (!ok) {
        return -1;
    }
    if (ciphertext_len) {
        memmove(plaintext, ciphertext, ciphertext_len);
        chacha20_xor(key, 1, nonce, plaintext, ciphertext_len);
    }
    return 0;
}

void nwr_secure_zero(void *p, size_t n)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n--) {
        *v++ = 0;
    }
}
