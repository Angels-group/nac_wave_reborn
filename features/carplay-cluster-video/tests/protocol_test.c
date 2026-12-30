/*
 * protocol_test.c - host tests for the CarPlay cluster protocol core.
 *
 * Build and run on a development machine:
 *   cc -std=c11 -Wall -Wextra -O2 -I src/carplay \
 *      src/carplay/crypto.c src/carplay/airplay_keys.c \
 *      src/carplay/h264_avcc.c src/carplay/screen_stream.c \
 *      src/carplay/plist.c src/carplay/cluster_session.c \
 *      tests/protocol_test.c -o /tmp/nwr_carplay_protocol_test
 */

#include "airplay_keys.h"
#include "cluster_session.h"
#include "crypto.h"
#include "h264_avcc.h"
#include "plist.h"
#include "screen_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static int checks;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

#define CHECK_EQ_MEM(a, b, n) do { \
    checks++; \
    if (memcmp((a), (b), (n)) != 0) { \
        fprintf(stderr, "FAIL %s:%d: memory differs\n", __FILE__, __LINE__); \
        failures++; \
    } \
} while (0)

static void to_hex(const uint8_t *in, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = d[in[i] >> 4];
        out[i * 2 + 1] = d[in[i] & 15];
    }
    out[n * 2] = '\0';
}

static int hex_to_bytes(const char *hex, uint8_t *out, size_t cap, size_t *len)
{
    size_t n = strlen(hex);
    if (n % 2 || n / 2 > cap) {
        return -1;
    }
    for (size_t i = 0; i < n / 2; i++) {
        unsigned v;
        if (sscanf(hex + i * 2, "%2x", &v) != 1) {
            return -1;
        }
        out[i] = (uint8_t)v;
    }
    *len = n / 2;
    return 0;
}

static void hex_check(const uint8_t *got, size_t n, const char *expect_hex)
{
    char buf[256];
    to_hex(got, n, buf);
    checks++;
    if (strcmp(buf, expect_hex) != 0) {
        fprintf(stderr, "FAIL hex\n  got    %s\n  expect %s\n", buf, expect_hex);
        failures++;
    }
}

/* ------------------------------------------------------------------------- */

static void test_crypto(void)
{
    uint8_t out[64], key[32], nonce[12], aad[12], pt[200], ct[200], tag[16], dec[200];
    size_t len;

    nwr_sha512((const uint8_t *)"abc", 3, out);
    hex_check(out, 64,
        "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
        "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");

    nwr_hmac_sha512((const uint8_t *)"key", 3, (const uint8_t *)"message", 7, out);
    hex_check(out, 64,
        "e477384d7ca229dd1426e64b63ebf2d36ebd6d7e669a6735424e72ea6c01d3f8"
        "b56eb39c36d8232f5427999b8d1a3f9cd1128fc69f4d75b434216810fa367e98");

    CHECK(nwr_hkdf_sha512((const uint8_t *)"input_key_material_123456", 25,
                          (const uint8_t *)"this_is_a_test_salt", 19,
                          (const uint8_t *)"info_string_for_hkdf", 20,
                          out, 32) == 0);
    hex_check(out, 32, "1ea4cd1362f5d5936fad9e775e27ad637f29eb30892e6cf40502aca8e74a119d");

    /* AES-128-CTR: key 2b7e..., iv f0f1..., plaintext 00..0f */
    uint8_t aes_key[16], iv[16], block[16], expect[16];
    CHECK(hex_to_bytes("2b7e151628aed2a6abf7158809cf4f3c", aes_key, 16, &len) == 0);
    CHECK(hex_to_bytes("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", iv, 16, &len) == 0);
    CHECK(hex_to_bytes("ec8ddd709c657ab7fadb1c7ee693afeb", expect, 16, &len) == 0);
    for (int i = 0; i < 16; i++) block[i] = (uint8_t)i;
    NwrAes128Ctr ctr;
    nwr_aes128ctr_init(&ctr, aes_key, iv);
    nwr_aes128ctr_xor(&ctr, block, 16);
    CHECK_EQ_MEM(block, expect, 16);

    /* AES FIPS-197 appendix B vector */
    CHECK(hex_to_bytes("2b7e151628aed2a6abf7158809cf4f3c", aes_key, 16, &len) == 0);
    uint8_t plain[16], cipher[16];
    CHECK(hex_to_bytes("3243f6a8885a308d313198a2e0370734", plain, 16, &len) == 0);
    CHECK(hex_to_bytes("3925841d02dc09fbdc118597196a0b32", cipher, 16, &len) == 0);
    nwr_aes128_encrypt_block(aes_key, plain, out);
    CHECK_EQ_MEM(out, cipher, 16);

    /* RFC 8439 ChaCha20-Poly1305 AEAD test vector */
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)(0x80 + i);
    CHECK(hex_to_bytes("070000004041424344454647", nonce, 12, &len) == 0);
    CHECK(hex_to_bytes("50515253c0c1c2c3c4c5c6c7", aad, 12, &len) == 0);
    static const char msg[] =
        "Ladies and Gentlemen of the class of '99: If I could offer you only "
        "one tip for the future, sunscreen would be it.";
    size_t mlen = strlen(msg);
    CHECK(mlen <= sizeof(pt));
    memcpy(pt, msg, mlen);
    CHECK(nwr_chacha20_poly1305_encrypt(key, nonce, aad, 12, pt, mlen, ct, tag) == 0);
    hex_check(tag, 16, "1ae10b594f09e26a7e902ecbd0600691");
    hex_check(ct, mlen,
        "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
        "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
        "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
        "3ff4def08e4b7a9de576d26586cec64b6116");
    CHECK(nwr_chacha20_poly1305_decrypt(key, nonce, aad, 12, ct, mlen, tag, dec) == 0);
    CHECK_EQ_MEM(dec, pt, mlen);
    tag[0] ^= 1;
    CHECK(nwr_chacha20_poly1305_decrypt(key, nonce, aad, 12, ct, mlen, tag, dec) != 0);
}

static void test_keys(void)
{
    uint8_t sk[16], key[16], iv[16], shared[32], rx[32], tx[32];
    for (int i = 0; i < 16; i++) sk[i] = (uint8_t)i;
    nwr_airplay_derive_aes_stream_keys(sk, 123456789ULL, key, iv);
    hex_check(key, 16, "77ee6269248a9dc996fdb41a90a87abb");
    hex_check(iv, 16, "c39fbdcf6e689385dc7889bb28642910");

    for (int i = 0; i < 32; i++) shared[i] = (uint8_t)(i * 3);
    CHECK(nwr_airplay_derive_chacha_data_key(shared, 7, rx, tx) == 0);
    CHECK(memcmp(rx, tx, 32) != 0);
}

static void test_avcc(void)
{
    /* Baseline SPS generated for 800x480 (50x30 macroblocks), no crop. */
    static const uint8_t sps[] = {
        0x67, 0x42, 0x00, 0x1f, 0xf4, 0x06, 0x41, 0xec, 0x80,
    };
    static const uint8_t pps[] = { 0x68, 0xEE, 0x3C, 0xB0 };
    uint8_t avcc[64];
    size_t p = 0;
    avcc[p++] = 1;
    avcc[p++] = 0x64;
    avcc[p++] = 0x00;
    avcc[p++] = 0x28;
    avcc[p++] = 0xff; /* 4-byte NAL lengths */
    avcc[p++] = 0xe1; /* one SPS */
    avcc[p++] = 0;
    avcc[p++] = (uint8_t)sizeof(sps);
    memcpy(avcc + p, sps, sizeof(sps));
    p += sizeof(sps);
    avcc[p++] = 1; /* one PPS */
    avcc[p++] = 0;
    avcc[p++] = (uint8_t)sizeof(pps);
    memcpy(avcc + p, pps, sizeof(pps));
    p += sizeof(pps);

    NwrAvcConfig cfg;
    nwr_avc_config_init(&cfg);
    CHECK(nwr_avc_config_parse(avcc, p, &cfg) == 0);
    CHECK(cfg.nal_length_size == 4);
    CHECK(cfg.width == 800);
    CHECK(cfg.height == 480);
    CHECK(cfg.sps_len == sizeof(sps));
    CHECK(cfg.pps_count == 1);

    uint8_t au[32];
    size_t q = 0;
    uint8_t nal[] = { 0x65, 0x88, 0x84, 0x21 };
    au[q++] = 0; au[q++] = 0; au[q++] = 0; au[q++] = (uint8_t)sizeof(nal);
    memcpy(au + q, nal, sizeof(nal));
    q += sizeof(nal);

    uint8_t *annexb = NULL;
    size_t annexb_len = 0;
    int idr = 0;
    CHECK(nwr_avc_avcc_to_annexb(au, q, 4, &cfg, 1, &annexb, &annexb_len, &idr) == 0);
    CHECK(idr == 1);
    CHECK(annexb_len > sizeof(nal) + 8);
    CHECK(annexb[0] == 0 && annexb[1] == 0 && annexb[2] == 0 && annexb[3] == 1);
    CHECK(annexb[4] == 0x67);
    free(annexb);
    nwr_avc_config_free(&cfg);
}

typedef struct {
    int calls;
    int keyframes;
    uint8_t last[256];
    size_t last_len;
} VideoSink;

static int on_video(const uint8_t *annexb, size_t len, int keyframe, void *user)
{
    VideoSink *sink = user;
    sink->calls++;
    if (keyframe) sink->keyframes++;
    size_t n = len < sizeof(sink->last) ? len : sizeof(sink->last);
    memcpy(sink->last, annexb, n);
    sink->last_len = n;
    return 0;
}

static void append_frame(uint8_t **buf, size_t *len, const uint8_t *body, size_t body_len,
                         uint8_t opcode)
{
    uint8_t hdr[NWR_SCREEN_HEADER_SIZE];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = (uint8_t)body_len;
    hdr[1] = (uint8_t)(body_len >> 8);
    hdr[2] = (uint8_t)(body_len >> 16);
    hdr[3] = (uint8_t)(body_len >> 24);
    hdr[4] = opcode;
    size_t nl = *len + sizeof(hdr) + body_len;
    uint8_t *nb = realloc(*buf, nl);
    if (!nb) return;
    *buf = nb;
    memcpy(nb + *len, hdr, sizeof(hdr));
    if (body_len) memcpy(nb + *len + sizeof(hdr), body, body_len);
    *len = nl;
}

static void test_stream_plain(void)
{
    static const uint8_t avcc[] = { 1, 0x42, 0, 0x1e, 0xff, 0xe0, 0x00 };
    uint8_t *stream = NULL;
    size_t stream_len = 0;
    append_frame(&stream, &stream_len, avcc, sizeof(avcc), NWR_SCREEN_OP_VIDEO_CONFIG);

    uint8_t au[16];
    size_t q = 0;
    uint8_t nal[] = { 0x65, 1, 2, 3 };
    au[q++] = 0; au[q++] = 0; au[q++] = 0; au[q++] = sizeof(nal);
    memcpy(au + q, nal, sizeof(nal));
    q += sizeof(nal);
    append_frame(&stream, &stream_len, au, q, NWR_SCREEN_OP_VIDEO_FRAME);

    NwrScreenStream s;
    nwr_screen_stream_init(&s);
    s.cipher = NWR_SCREEN_CIPHER_NONE;
    VideoSink sink;
    memset(&sink, 0, sizeof(sink));
    /* Feed one byte at a time to exercise reassembly. */
    for (size_t i = 0; i < stream_len; i++) {
        CHECK(nwr_screen_stream_feed(&s, stream + i, 1, NULL, on_video, &sink) == 0);
    }
    CHECK(sink.calls == 1);
    CHECK(sink.keyframes == 1);
    CHECK(sink.last_len == 8);
    CHECK(sink.last[0] == 0 && sink.last[3] == 1 && sink.last[4] == 0x65);
    nwr_screen_stream_free(&s);
    free(stream);
}

static void test_stream_aes(void)
{
    static const uint8_t avcc[] = { 1, 0x42, 0, 0x1e, 0xff, 0xe0, 0x00 };
    uint8_t session_key[16], key[16], iv[16];
    for (int i = 0; i < 16; i++) session_key[i] = (uint8_t)(0x10 + i);
    uint64_t cid = 42;
    nwr_airplay_derive_aes_stream_keys(session_key, cid, key, iv);

    uint8_t au[16];
    size_t q = 0;
    uint8_t nal[] = { 0x65, 0xaa, 0xbb, 0xcc };
    au[q++] = 0; au[q++] = 0; au[q++] = 0; au[q++] = sizeof(nal);
    memcpy(au + q, nal, sizeof(nal));
    q += sizeof(nal);

    NwrAes128Ctr enc;
    nwr_aes128ctr_init(&enc, key, iv);
    nwr_aes128ctr_xor(&enc, au, q);

    uint8_t *stream = NULL;
    size_t stream_len = 0;
    append_frame(&stream, &stream_len, avcc, sizeof(avcc), NWR_SCREEN_OP_VIDEO_CONFIG);
    append_frame(&stream, &stream_len, au, q, NWR_SCREEN_OP_VIDEO_FRAME);

    NwrScreenStream s;
    nwr_screen_stream_init(&s);
    CHECK(nwr_screen_stream_init_aes(&s, session_key, cid) == 0);
    VideoSink sink;
    memset(&sink, 0, sizeof(sink));
    CHECK(nwr_screen_stream_feed(&s, stream, stream_len, NULL, on_video, &sink) == 0);
    CHECK(sink.calls == 1);
    CHECK(sink.keyframes == 1);
    CHECK(sink.last_len == 8);
    CHECK(sink.last[4] == 0x65 && sink.last[7] == 0xcc);
    nwr_screen_stream_free(&s);
    free(stream);
}

static void test_stream_chacha(void)
{
    static const uint8_t avcc[] = { 1, 0x42, 0, 0x1e, 0xff, 0xe0, 0x00 };
    uint8_t shared[32], rx[32], tx[32];
    for (int i = 0; i < 32; i++) shared[i] = (uint8_t)(i + 1);
    uint64_t cid = 99;
    CHECK(nwr_airplay_derive_chacha_data_key(shared, cid, rx, tx) == 0);

    uint8_t au[16];
    size_t q = 0;
    uint8_t nal[] = { 0x65, 0xde, 0xad, 0xbe, 0xef };
    au[q++] = 0; au[q++] = 0; au[q++] = 0; au[q++] = sizeof(nal);
    memcpy(au + q, nal, sizeof(nal));
    q += sizeof(nal);

    uint8_t hdr[NWR_SCREEN_HEADER_SIZE];
    memset(hdr, 0, sizeof(hdr));
    uint32_t body_size = (uint32_t)(q + 16);
    hdr[0] = (uint8_t)body_size;
    hdr[1] = (uint8_t)(body_size >> 8);
    hdr[2] = (uint8_t)(body_size >> 16);
    hdr[3] = (uint8_t)(body_size >> 24);
    hdr[4] = NWR_SCREEN_OP_VIDEO_FRAME;
    uint8_t nonce[12] = {0};
    uint8_t cipher[64], tag[16];
    CHECK(nwr_chacha20_poly1305_encrypt(rx, nonce, hdr, sizeof(hdr),
                                        au, q, cipher, tag) == 0);

    uint8_t *stream = NULL;
    size_t stream_len = 0;
    append_frame(&stream, &stream_len, avcc, sizeof(avcc), NWR_SCREEN_OP_VIDEO_CONFIG);
    /* Manually append header + ciphertext + tag for the encrypted frame. */
    stream = realloc(stream, stream_len + sizeof(hdr) + q + 16);
    memcpy(stream + stream_len, hdr, sizeof(hdr));
    memcpy(stream + stream_len + sizeof(hdr), cipher, q);
    memcpy(stream + stream_len + sizeof(hdr) + q, tag, 16);
    stream_len += sizeof(hdr) + q + 16;

    NwrScreenStream s;
    nwr_screen_stream_init(&s);
    CHECK(nwr_screen_stream_init_chacha(&s, shared, cid) == 0);
    VideoSink sink;
    memset(&sink, 0, sizeof(sink));
    CHECK(nwr_screen_stream_feed(&s, stream, stream_len, NULL, on_video, &sink) == 0);
    CHECK(sink.calls == 1);
    CHECK(sink.keyframes == 1);
    CHECK(sink.last_len == 9);
    CHECK(sink.last[4] == 0x65 && sink.last[8] == 0xef);

    /* Flip a ciphertext byte and feed a fresh stream: authentication fails. */
    nwr_screen_stream_free(&s);
    nwr_screen_stream_init(&s);
    CHECK(nwr_screen_stream_init_chacha(&s, shared, cid) == 0);
    size_t last_frame = stream_len - (sizeof(hdr) + q + 16);
    stream[last_frame + sizeof(hdr) + 1] ^= 1;
    memset(&sink, 0, sizeof(sink));
    CHECK(nwr_screen_stream_feed(&s, stream + last_frame,
                                 sizeof(hdr) + q + 16, NULL, on_video, &sink) == -1);
    nwr_screen_stream_free(&s);
    free(stream);
}

static const char *node_text(const NwrPlistNode *dict, const char *key)
{
    const char *v = dict ? nwr_plist_as_string(nwr_plist_dict_get(dict, key), NULL) : NULL;
    return v ? v : "";
}

static void test_plist_and_session(void)
{
    /* Build a minimal /info response. */
    NwrPlistNode *info = nwr_plist_new_dict();
    nwr_plist_dict_set(info, "deviceID", nwr_plist_new_string("00:11:22:33:44:55"));
    nwr_plist_dict_set(info, "model", nwr_plist_new_string("NAC"));
    NwrPlistNode *displays = nwr_plist_new_array();
    NwrPlistNode *main_display = nwr_plist_new_dict();
    nwr_plist_dict_set(main_display, "uuid", nwr_plist_new_string("main-uuid"));
    nwr_plist_dict_set(main_display, "widthPixels", nwr_plist_new_int(800));
    nwr_plist_array_append(displays, main_display);
    nwr_plist_dict_set(info, "displays", displays);
    NwrPlistNode *ext = nwr_plist_new_array();
    nwr_plist_array_append(ext, nwr_plist_new_string("enhancedRequestCarUI"));
    nwr_plist_dict_set(info, "extendedFeatures", ext);

    size_t in_len = 0;
    uint8_t *in = nwr_plist_serialize(info, &in_len);
    nwr_plist_free(info);
    CHECK(in && in_len > 0);

    NwrCarplayClusterDisplay disp;
    nwr_carplay_cluster_display_default(&disp);
    disp.has_safe_area = 1;
    disp.safe_x = 0; disp.safe_y = 0; disp.safe_w = 800; disp.safe_h = 354;

    uint8_t *out = NULL;
    size_t out_len = 0;
    int changed = 0;
    CHECK(nwr_carplay_patch_info(in, in_len, &disp, &out, &out_len, &changed) == 0);
    CHECK(changed == 1);
    NwrPlistNode *parsed = nwr_plist_parse(out, out_len);
    CHECK(parsed && parsed->type == NWR_PLIST_DICT);
    NwrPlistNode *pd = nwr_plist_dict_get(parsed, "displays");
    CHECK(pd && pd->type == NWR_PLIST_ARRAY && pd->u.array.count == 2);
    int64_t type = 0;
    CHECK(pd && nwr_plist_as_int(nwr_plist_dict_get(pd->u.array.items[1], "type"), &type) == 0 && type == 111);
    CHECK(pd && nwr_plist_as_int(nwr_plist_dict_get(pd->u.array.items[1], "widthPixels"), &type) == 0 && type == 800);
    /* /info advertises the modern feature list under extendedFeatures; the
     * accepted-feature list in the control SETUP response is checked below. */
    NwrPlistNode *feat = nwr_plist_dict_get(parsed, "enabledFeatures");
    CHECK(feat == NULL);
    NwrPlistNode *ef = nwr_plist_dict_get(parsed, "extendedFeatures");
    CHECK(ef && ef->type == NWR_PLIST_ARRAY && ef->u.array.count == 3);
    CHECK(ef && nwr_plist_as_string(ef->u.array.items[1], NULL) != NULL);
    NwrPlistNode *panels = nwr_plist_dict_get(parsed, "displayPanels");
    CHECK(panels && panels->type == NWR_PLIST_ARRAY && panels->u.array.count == 2);
    NwrPlistNode *mp = panels ? panels->u.array.items[0] : NULL;
    NwrPlistNode *cp = panels ? panels->u.array.items[1] : NULL;
    CHECK(mp && strcmp(node_text(mp, "uid"), "main-uuid") == 0);
    NwrPlistNode *mivs = mp ? nwr_plist_dict_get(mp, "initialVideoStreams") : NULL;
    CHECK(mivs && mivs->type == NWR_PLIST_ARRAY && mivs->u.array.count == 1);
    CHECK(mivs && strcmp(node_text(mivs->u.array.items[0], "uuid"), "main-uuid") == 0);
    CHECK(cp && strcmp(node_text(cp, "uid"), NWR_CARPLAY_CLUSTER_UUID) == 0);
    NwrPlistNode *cprops = cp ? nwr_plist_dict_get(cp, "properties") : NULL;
    CHECK(cprops && cprops->type == NWR_PLIST_ARRAY && cprops->u.array.count == 2);
    int b = -1;
    CHECK(cp && nwr_plist_as_bool(nwr_plist_dict_get(cp, "nightMode"), &b) == 0 && b == 1);
    b = 1;
    CHECK(cp && nwr_plist_as_bool(nwr_plist_dict_get(cp, "limitedUI"), &b) == 0 && b == 0);
    NwrPlistNode *lim = cp ? nwr_plist_dict_get(cp, "limitedUIElements") : NULL;
    CHECK(lim && lim->type == NWR_PLIST_ARRAY && lim->u.array.count == 0);
    NwrPlistNode *node_cluster = pd ? pd->u.array.items[1] : NULL;
    CHECK(node_cluster && strcmp(node_text(node_cluster, "initialURL"),
                                 "maps:/car/instrumentcluster/map") == 0);
    nwr_plist_free(parsed);
    free(out);

    /* A main display without its real uuid is left alone: never fabricate an
     * identity that would route the main 110 stream to a wrong receiver. */
    NwrPlistNode *bad = nwr_plist_new_dict();
    NwrPlistNode *bd = nwr_plist_new_array();
    nwr_plist_array_append(bd, nwr_plist_new_dict());
    nwr_plist_dict_set(bad, "displays", bd);
    size_t bad_len = 0;
    uint8_t *bad_bytes = nwr_plist_serialize(bad, &bad_len);
    nwr_plist_free(bad);
    CHECK(nwr_carplay_patch_info(bad_bytes, bad_len, &disp, &out, &out_len, &changed) != 0);
    free(bad_bytes);
    free(in);
}

static void test_setup(void)
{
    /* /setup request with streams 110 and 111. */
    NwrPlistNode *req = nwr_plist_new_dict();
    NwrPlistNode *streams = nwr_plist_new_array();
    NwrPlistNode *s110 = nwr_plist_new_dict();
    nwr_plist_dict_set(s110, "type", nwr_plist_new_int(110));
    nwr_plist_dict_set(s110, "streamConnectionID", nwr_plist_new_int(1001));
    nwr_plist_array_append(streams, s110);
    NwrPlistNode *s111 = nwr_plist_new_dict();
    nwr_plist_dict_set(s111, "type", nwr_plist_new_int(111));
    nwr_plist_dict_set(s111, "streamConnectionID", nwr_plist_new_int(2002));
    nwr_plist_dict_set(s111, "uuid", nwr_plist_new_string(NWR_CARPLAY_CLUSTER_UUID));
    nwr_plist_array_append(streams, s111);
    nwr_plist_dict_set(req, "streams", streams);
    size_t req_len = 0;
    uint8_t *req_bytes = nwr_plist_serialize(req, &req_len);
    nwr_plist_free(req);

    int found = 0;
    uint64_t cid = 0;
    char uuid[64];
    uint8_t *filtered = NULL;
    size_t filtered_len = 0;
    CHECK(nwr_carplay_extract_stream111(req_bytes, req_len, &found, &cid,
                                        uuid, &filtered, &filtered_len) == 0);
    CHECK(found == 1);
    CHECK(cid == 2002);
    CHECK(strcmp(uuid, NWR_CARPLAY_CLUSTER_UUID) == 0);
    CHECK(filtered && filtered_len > 0);
    NwrPlistNode *f = nwr_plist_parse(filtered, filtered_len);
    NwrPlistNode *fs = nwr_plist_dict_get(f, "streams");
    CHECK(fs && fs->type == NWR_PLIST_ARRAY && fs->u.array.count == 1);
    int64_t type = 0;
    CHECK(fs && nwr_plist_as_int(nwr_plist_dict_get(fs->u.array.items[0], "type"), &type) == 0 && type == 110);
    nwr_plist_free(f);
    free(filtered);
    free(req_bytes);

    /* Build and patch a SETUP response. */
    NwrPlistNode *resp = nwr_plist_new_dict();
    nwr_plist_dict_set(resp, "timingPort", nwr_plist_new_int(7000));
    NwrPlistNode *rs = nwr_plist_new_array();
    NwrPlistNode *r110 = nwr_plist_new_dict();
    nwr_plist_dict_set(r110, "dataPort", nwr_plist_new_int(7001));
    nwr_plist_dict_set(r110, "type", nwr_plist_new_int(110));
    nwr_plist_array_append(rs, r110);
    nwr_plist_dict_set(resp, "streams", rs);
    size_t resp_len = 0;
    uint8_t *resp_bytes = nwr_plist_serialize(resp, &resp_len);
    nwr_plist_free(resp);

    uint8_t *out = NULL;
    size_t out_len = 0;
    int changed = 0;
    CHECK(nwr_carplay_patch_setup_response(resp_bytes, resp_len, 2002, 7100,
                                           &out, &out_len, &changed) == 0);
    CHECK(changed == 1);
    NwrPlistNode *parsed = nwr_plist_parse(out, out_len);
    NwrPlistNode *ps = nwr_plist_dict_get(parsed, "streams");
    CHECK(ps && ps->type == NWR_PLIST_ARRAY && ps->u.array.count == 2);
    int64_t port = 0;
    CHECK(ps && nwr_plist_as_int(nwr_plist_dict_get(ps->u.array.items[1], "dataPort"), &port) == 0 && port == 7100);
    CHECK(ps && nwr_plist_as_int(nwr_plist_dict_get(ps->u.array.items[1], "type"), &type) == 0 && type == 111);
    NwrPlistNode *feat = nwr_plist_dict_get(parsed, "enabledFeatures");
    CHECK(feat && feat->type == NWR_PLIST_ARRAY && feat->u.array.count == 2);
    nwr_plist_free(parsed);
    free(out);
    free(resp_bytes);

    /* Empty response (stock replied to an unknown stream with no body). */
    CHECK(nwr_carplay_patch_setup_response(NULL, 0, 77, 8000, &out, &out_len, &changed) == 0);
    CHECK(changed == 1);
    parsed = nwr_plist_parse(out, out_len);
    CHECK(parsed != NULL);
    nwr_plist_free(parsed);
    free(out);

    /* A stock response that already carries stream 111: its dataPort and
     * connection id are rewritten to ours instead of leaving the stock port. */
    NwrPlistNode *resp2 = nwr_plist_new_dict();
    NwrPlistNode *rs2 = nwr_plist_new_array();
    NwrPlistNode *r111 = nwr_plist_new_dict();
    nwr_plist_dict_set(r111, "dataPort", nwr_plist_new_int(7002));
    nwr_plist_dict_set(r111, "type", nwr_plist_new_int(111));
    nwr_plist_dict_set(r111, "streamConnectionID", nwr_plist_new_int(2002));
    nwr_plist_array_append(rs2, r111);
    NwrPlistNode *r110b = nwr_plist_new_dict();
    nwr_plist_dict_set(r110b, "dataPort", nwr_plist_new_int(7001));
    nwr_plist_dict_set(r110b, "type", nwr_plist_new_int(110));
    nwr_plist_array_append(rs2, r110b);
    nwr_plist_dict_set(resp2, "streams", rs2);
    size_t resp2_len = 0;
    uint8_t *resp2_bytes = nwr_plist_serialize(resp2, &resp2_len);
    nwr_plist_free(resp2);
    CHECK(nwr_carplay_patch_setup_response(resp2_bytes, resp2_len, 2002, 7200,
                                           &out, &out_len, &changed) == 0);
    CHECK(changed == 1);
    parsed = nwr_plist_parse(out, out_len);
    ps = parsed ? nwr_plist_dict_get(parsed, "streams") : NULL;
    CHECK(ps && ps->type == NWR_PLIST_ARRAY && ps->u.array.count == 2);
    CHECK(ps && nwr_plist_as_int(nwr_plist_dict_get(ps->u.array.items[0], "dataPort"), &port) == 0 && port == 7200);
    nwr_plist_free(parsed);
    free(out);
    free(resp2_bytes);

    /* Features-only response: no stream 111 entry is invented. */
    CHECK(nwr_carplay_patch_setup_response(NULL, 0, 0, 0, &out, &out_len, &changed) == 0);
    CHECK(changed == 1);
    parsed = nwr_plist_parse(out, out_len);
    CHECK(parsed && nwr_plist_dict_get(parsed, "streams") == NULL);
    nwr_plist_free(parsed);
    free(out);
}

int main(void)
{
    test_crypto();
    test_keys();
    test_avcc();
    test_stream_plain();
    test_stream_aes();
    test_stream_chacha();
    test_plist_and_session();
    test_setup();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
