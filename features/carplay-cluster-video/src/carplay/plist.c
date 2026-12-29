/*
 * plist.c - small bplist00 reader/writer.
 */

#include "plist.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static uint64_t read_be(const uint8_t *p, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        v = (v << 8) | p[i];
    }
    return v;
}

static void write_be(uint8_t *p, uint64_t v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        p[n - 1 - i] = (uint8_t)(v >> (i * 8));
    }
}

static int host_le(void)
{
    uint16_t v = 1;
    return *(const uint8_t *)&v == 1;
}

static double read_f64_be(const uint8_t *p)
{
    uint8_t tmp[8];
    uint64_t v = read_be(p, 8);
    if (host_le()) {
        for (int i = 0; i < 8; i++) {
            tmp[i] = (uint8_t)(v >> (i * 8));
        }
        double d;
        memcpy(&d, tmp, 8);
        return d;
    }
    double d;
    memcpy(&d, p, 8);
    return d;
}

static float read_f32_be(const uint8_t *p)
{
    uint32_t v = (uint32_t)read_be(p, 4);
    uint8_t tmp[4];
    if (host_le()) {
        tmp[0] = (uint8_t)v;
        tmp[1] = (uint8_t)(v >> 8);
        tmp[2] = (uint8_t)(v >> 16);
        tmp[3] = (uint8_t)(v >> 24);
        float f;
        memcpy(&f, tmp, 4);
        return f;
    }
    float f;
    memcpy(&f, p, 4);
    return f;
}

static void write_f64_be(uint8_t *p, double d)
{
    uint8_t tmp[8];
    memcpy(tmp, &d, 8);
    if (host_le()) {
        for (int i = 0; i < 8; i++) {
            p[i] = tmp[7 - i];
        }
    } else {
        memcpy(p, tmp, 8);
    }
}

/* ------------------------------------------------------------------------- */
/* Node constructors, clone, free                                            */
/* ------------------------------------------------------------------------- */

static NwrPlistNode *new_node(NwrPlistType type)
{
    NwrPlistNode *n = calloc(1, sizeof(*n));
    if (n) {
        n->type = type;
    }
    return n;
}

NwrPlistNode *nwr_plist_new_null(void) { return new_node(NWR_PLIST_NULL); }

NwrPlistNode *nwr_plist_new_bool(int value)
{
    NwrPlistNode *n = new_node(NWR_PLIST_BOOL);
    if (n) {
        n->u.boolean = value ? 1 : 0;
    }
    return n;
}

NwrPlistNode *nwr_plist_new_int(int64_t value)
{
    NwrPlistNode *n = new_node(NWR_PLIST_INT);
    if (n) {
        n->u.integer = value;
    }
    return n;
}

NwrPlistNode *nwr_plist_new_real(double value)
{
    NwrPlistNode *n = new_node(NWR_PLIST_REAL);
    if (n) {
        n->u.real = value;
    }
    return n;
}

NwrPlistNode *nwr_plist_new_data(const void *data, size_t len)
{
    NwrPlistNode *n = new_node(NWR_PLIST_DATA);
    if (!n) {
        return NULL;
    }
    if (len) {
        n->u.bytes.data = malloc(len);
        if (!n->u.bytes.data) {
            free(n);
            return NULL;
        }
        memcpy(n->u.bytes.data, data, len);
        n->u.bytes.len = len;
    }
    return n;
}

NwrPlistNode *nwr_plist_new_string_len(const char *utf8, size_t len)
{
    NwrPlistNode *n = new_node(NWR_PLIST_STRING);
    if (!n) {
        return NULL;
    }
    n->u.string.utf8 = malloc(len + 1);
    if (!n->u.string.utf8) {
        free(n);
        return NULL;
    }
    if (len) {
        memcpy(n->u.string.utf8, utf8, len);
    }
    n->u.string.utf8[len] = '\0';
    n->u.string.len = len;
    return n;
}

NwrPlistNode *nwr_plist_new_string(const char *utf8)
{
    if (!utf8) {
        utf8 = "";
    }
    return nwr_plist_new_string_len(utf8, strlen(utf8));
}

NwrPlistNode *nwr_plist_new_uid(uint64_t uid)
{
    NwrPlistNode *n = new_node(NWR_PLIST_UID);
    if (n) {
        n->u.uid = uid;
    }
    return n;
}

NwrPlistNode *nwr_plist_new_array(void) { return new_node(NWR_PLIST_ARRAY); }
NwrPlistNode *nwr_plist_new_dict(void) { return new_node(NWR_PLIST_DICT); }

void nwr_plist_free(NwrPlistNode *node)
{
    if (!node) {
        return;
    }
    switch (node->type) {
    case NWR_PLIST_DATA:
        free(node->u.bytes.data);
        break;
    case NWR_PLIST_STRING:
        free(node->u.string.utf8);
        break;
    case NWR_PLIST_ARRAY:
    case NWR_PLIST_SET:
        for (size_t i = 0; i < node->u.array.count; i++) {
            nwr_plist_free(node->u.array.items[i]);
        }
        free(node->u.array.items);
        break;
    case NWR_PLIST_DICT:
        for (size_t i = 0; i < node->u.dict.count; i++) {
            nwr_plist_free(node->u.dict.keys[i]);
            nwr_plist_free(node->u.dict.values[i]);
        }
        free(node->u.dict.keys);
        free(node->u.dict.values);
        break;
    default:
        break;
    }
    free(node);
}

static NwrPlistNode *clone_scalar(const NwrPlistNode *node)
{
    switch (node->type) {
    case NWR_PLIST_NULL: return nwr_plist_new_null();
    case NWR_PLIST_BOOL: return nwr_plist_new_bool(node->u.boolean);
    case NWR_PLIST_INT:  return nwr_plist_new_int(node->u.integer);
    case NWR_PLIST_REAL: return nwr_plist_new_real(node->u.real);
    case NWR_PLIST_DATE: {
        NwrPlistNode *n = nwr_plist_new_real(node->u.date);
        if (n) {
            n->type = NWR_PLIST_DATE;
            n->u.date = node->u.date;
        }
        return n;
    }
    case NWR_PLIST_DATA: return nwr_plist_new_data(node->u.bytes.data, node->u.bytes.len);
    case NWR_PLIST_STRING: return nwr_plist_new_string_len(node->u.string.utf8, node->u.string.len);
    case NWR_PLIST_UID: return nwr_plist_new_uid(node->u.uid);
    default: return NULL;
    }
}

NwrPlistNode *nwr_plist_clone(const NwrPlistNode *node)
{
    NwrPlistNode *copy;
    if (!node) {
        return NULL;
    }
    switch (node->type) {
    case NWR_PLIST_ARRAY:
    case NWR_PLIST_SET:
        copy = new_node(node->type);
        if (!copy) {
            return NULL;
        }
        if (node->u.array.count) {
            copy->u.array.items = calloc(node->u.array.count, sizeof(*copy->u.array.items));
            if (!copy->u.array.items) {
                free(copy);
                return NULL;
            }
            for (size_t i = 0; i < node->u.array.count; i++) {
                copy->u.array.items[i] = nwr_plist_clone(node->u.array.items[i]);
                if (!copy->u.array.items[i]) {
                    copy->u.array.count = i;
                    nwr_plist_free(copy);
                    return NULL;
                }
            }
            copy->u.array.count = node->u.array.count;
        }
        return copy;
    case NWR_PLIST_DICT:
        copy = new_node(NWR_PLIST_DICT);
        if (!copy) {
            return NULL;
        }
        if (node->u.dict.count) {
            copy->u.dict.keys = calloc(node->u.dict.count, sizeof(*copy->u.dict.keys));
            copy->u.dict.values = calloc(node->u.dict.count, sizeof(*copy->u.dict.values));
            if (!copy->u.dict.keys || !copy->u.dict.values) {
                nwr_plist_free(copy);
                return NULL;
            }
            for (size_t i = 0; i < node->u.dict.count; i++) {
                copy->u.dict.keys[i] = nwr_plist_clone(node->u.dict.keys[i]);
                copy->u.dict.values[i] = nwr_plist_clone(node->u.dict.values[i]);
                if (!copy->u.dict.keys[i] || !copy->u.dict.values[i]) {
                    copy->u.dict.count = i + 1;
                    nwr_plist_free(copy);
                    return NULL;
                }
            }
            copy->u.dict.count = node->u.dict.count;
        }
        return copy;
    default:
        return clone_scalar(node);
    }
}

/* ------------------------------------------------------------------------- */
/* Accessors and editing                                                     */
/* ------------------------------------------------------------------------- */

const char *nwr_plist_as_string(const NwrPlistNode *node, size_t *len)
{
    if (!node || node->type != NWR_PLIST_STRING) {
        return NULL;
    }
    if (len) {
        *len = node->u.string.len;
    }
    return node->u.string.utf8;
}

int nwr_plist_as_int(const NwrPlistNode *node, int64_t *out)
{
    if (!node || node->type != NWR_PLIST_INT || !out) {
        return -1;
    }
    *out = node->u.integer;
    return 0;
}

int nwr_plist_as_uint(const NwrPlistNode *node, uint64_t *out)
{
    int64_t v;
    if (!node || !out || node->type != NWR_PLIST_INT) {
        return -1;
    }
    v = node->u.integer;
    if (v < 0) {
        return -1;
    }
    *out = (uint64_t)v;
    return 0;
}

int nwr_plist_as_bool(const NwrPlistNode *node, int *out)
{
    if (!node || node->type != NWR_PLIST_BOOL || !out) {
        return -1;
    }
    *out = node->u.boolean;
    return 0;
}

NwrPlistNode *nwr_plist_dict_get(const NwrPlistNode *dict, const char *key)
{
    if (!dict || dict->type != NWR_PLIST_DICT || !key) {
        return NULL;
    }
    for (size_t i = 0; i < dict->u.dict.count; i++) {
        const char *k = nwr_plist_as_string(dict->u.dict.keys[i], NULL);
        if (k && strcmp(k, key) == 0) {
            return dict->u.dict.values[i];
        }
    }
    return NULL;
}

int nwr_plist_dict_set(NwrPlistNode *dict, const char *key, NwrPlistNode *value)
{
    if (!dict || dict->type != NWR_PLIST_DICT || !key || !value) {
        return -1;
    }
    for (size_t i = 0; i < dict->u.dict.count; i++) {
        const char *k = nwr_plist_as_string(dict->u.dict.keys[i], NULL);
        if (k && strcmp(k, key) == 0) {
            nwr_plist_free(dict->u.dict.values[i]);
            dict->u.dict.values[i] = value;
            return 0;
        }
    }
    NwrPlistNode *k = nwr_plist_new_string(key);
    if (!k) {
        return -1;
    }
    size_t n = dict->u.dict.count + 1;
    NwrPlistNode **keys = realloc(dict->u.dict.keys, n * sizeof(*keys));
    if (!keys) {
        nwr_plist_free(k);
        return -1;
    }
    dict->u.dict.keys = keys;
    NwrPlistNode **vals = realloc(dict->u.dict.values, n * sizeof(*vals));
    if (!vals) {
        nwr_plist_free(k);
        return -1;
    }
    dict->u.dict.values = vals;
    dict->u.dict.keys[dict->u.dict.count] = k;
    dict->u.dict.values[dict->u.dict.count] = value;
    dict->u.dict.count = n;
    return 0;
}

int nwr_plist_dict_remove(NwrPlistNode *dict, const char *key)
{
    if (!dict || dict->type != NWR_PLIST_DICT || !key) {
        return -1;
    }
    for (size_t i = 0; i < dict->u.dict.count; i++) {
        const char *k = nwr_plist_as_string(dict->u.dict.keys[i], NULL);
        if (k && strcmp(k, key) == 0) {
            nwr_plist_free(dict->u.dict.keys[i]);
            nwr_plist_free(dict->u.dict.values[i]);
            size_t tail = dict->u.dict.count - i - 1;
            if (tail) {
                memmove(dict->u.dict.keys + i, dict->u.dict.keys + i + 1,
                        tail * sizeof(*dict->u.dict.keys));
                memmove(dict->u.dict.values + i, dict->u.dict.values + i + 1,
                        tail * sizeof(*dict->u.dict.values));
            }
            dict->u.dict.count--;
            return 0;
        }
    }
    return -1;
}

int nwr_plist_array_append(NwrPlistNode *array, NwrPlistNode *value)
{
    if (!array || (array->type != NWR_PLIST_ARRAY && array->type != NWR_PLIST_SET) ||
        !value) {
        return -1;
    }
    size_t n = array->u.array.count + 1;
    NwrPlistNode **items = realloc(array->u.array.items, n * sizeof(*items));
    if (!items) {
        return -1;
    }
    array->u.array.items = items;
    array->u.array.items[array->u.array.count] = value;
    array->u.array.count = n;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Parser                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t offset_size;
    size_t ref_size;
    uint64_t num_objects;
    uint64_t top_object;
    uint64_t offset_table;
    const uint8_t *offsets;      /* pointer to each object's offset */
    size_t offsets_stride;
    size_t nodes;
} PlistParser;

static int parse_ref(PlistParser *p, const uint8_t *at, uint64_t *ref)
{
    if (!p->ref_size || p->ref_size > 8 || at + p->ref_size > p->data + p->len) {
        return -1;
    }
    *ref = read_be(at, p->ref_size);
    return *ref < p->num_objects ? 0 : -1;
}

static int read_count(PlistParser *p, size_t *pos, unsigned low, uint64_t *count)
{
    if (low != 0x0f) {
        *count = low;
        return 0;
    }
    if (*pos >= p->len) {
        return -1;
    }
    uint8_t marker = p->data[*pos];
    if ((marker >> 4) != 0x1) {
        return -1;
    }
    size_t n = (size_t)1 << (marker & 0x0f);
    if (n == 0 || n > 8 || *pos + 1 + n > p->len) {
        return -1;
    }
    *count = read_be(p->data + *pos + 1, n);
    *pos += 1 + n;
    return 0;
}

static uint64_t offset_of(PlistParser *p, uint64_t index)
{
    const uint8_t *at = p->offsets + (size_t)index * p->offsets_stride;
    return read_be(at, p->offsets_stride);
}

static NwrPlistNode *parse_object(PlistParser *p, uint64_t index, int depth)
{
    uint64_t off;
    uint8_t marker;
    unsigned type, low;
    uint64_t count;

    if (depth > 64 || index >= p->num_objects || ++p->nodes > 2000000) {
        return NULL;
    }
    off = offset_of(p, index);
    if (off >= p->len) {
        return NULL;
    }
    marker = p->data[off];
    type = marker >> 4;
    low = marker & 0x0f;
    size_t pos = (size_t)off + 1;

    switch (type) {
    case 0x0:
        if (low == 0x0 || low == 0x0f) return nwr_plist_new_null();
        if (low == 0x8) return nwr_plist_new_bool(0);
        if (low == 0x9) return nwr_plist_new_bool(1);
        return NULL;
    case 0x1: {
        size_t n = (size_t)1 << low;
        if (n == 0 || n > 8 || off + 1 + n > p->len) {
            return NULL;
        }
        uint64_t raw = read_be(p->data + off + 1, n);
        /* Apple writes negative integers as 8-byte two's complement and
         * positives as the shortest unsigned width. */
        return nwr_plist_new_int((int64_t)raw);
    }
    case 0x2:
        if (low == 2 && off + 5 <= p->len) {
            return nwr_plist_new_real((double)read_f32_be(p->data + off + 1));
        }
        if (low == 3 && off + 9 <= p->len) {
            return nwr_plist_new_real(read_f64_be(p->data + off + 1));
        }
        return NULL;
    case 0x3: {
        if (low != 3 || off + 9 > p->len) {
            return NULL;
        }
        NwrPlistNode *n = nwr_plist_new_real(read_f64_be(p->data + off + 1));
        if (n) {
            n->type = NWR_PLIST_DATE;
            n->u.date = read_f64_be(p->data + off + 1);
        }
        return n;
    }
    case 0x4:
        if (read_count(p, &pos, low, &count) != 0 || count > p->len - pos) {
            return NULL;
        }
        return nwr_plist_new_data(p->data + pos, (size_t)count);
    case 0x5:
        if (read_count(p, &pos, low, &count) != 0 || count > p->len - pos) {
            return NULL;
        }
        for (uint64_t i = 0; i < count; i++) {
            if (p->data[pos + i] & 0x80) {
                return NULL;
            }
        }
        return nwr_plist_new_string_len((const char *)p->data + pos, (size_t)count);
    case 0x6: {
        if (read_count(p, &pos, low, &count) != 0 || count > (p->len - pos) / 2) {
            return NULL;
        }
        size_t units = (size_t)count;
        size_t cap = units * 3 + 1;
        char *utf8 = malloc(cap);
        if (!utf8) {
            return NULL;
        }
        size_t out = 0;
        for (size_t i = 0; i < units; i++) {
            uint32_t u = ((uint32_t)p->data[pos + i * 2] << 8) |
                         p->data[pos + i * 2 + 1];
            if (u >= 0xd800 && u <= 0xdbff && i + 1 < units) {
                uint32_t u2 = ((uint32_t)p->data[pos + (i + 1) * 2] << 8) |
                              p->data[pos + (i + 1) * 2 + 1];
                if (u2 >= 0xdc00 && u2 <= 0xdfff) {
                    u = 0x10000 + ((u - 0xd800) << 10) + (u2 - 0xdc00);
                    i++;
                }
            }
            if (u < 0x80) {
                utf8[out++] = (char)u;
            } else if (u < 0x800) {
                utf8[out++] = (char)(0xc0 | (u >> 6));
                utf8[out++] = (char)(0x80 | (u & 0x3f));
            } else if (u < 0x10000) {
                utf8[out++] = (char)(0xe0 | (u >> 12));
                utf8[out++] = (char)(0x80 | ((u >> 6) & 0x3f));
                utf8[out++] = (char)(0x80 | (u & 0x3f));
            } else {
                utf8[out++] = (char)(0xf0 | (u >> 18));
                utf8[out++] = (char)(0x80 | ((u >> 12) & 0x3f));
                utf8[out++] = (char)(0x80 | ((u >> 6) & 0x3f));
                utf8[out++] = (char)(0x80 | (u & 0x3f));
            }
        }
        utf8[out] = '\0';
        NwrPlistNode *n = nwr_plist_new_string_len(utf8, out);
        free(utf8);
        return n;
    }
    case 0x7:
        if (read_count(p, &pos, low, &count) != 0 || count > p->len - pos) {
            return NULL;
        }
        return nwr_plist_new_string_len((const char *)p->data + pos, (size_t)count);
    case 0x8: {
        size_t n = low + 1;
        if (n > 8 || off + 1 + n > p->len) {
            return NULL;
        }
        return nwr_plist_new_uid(read_be(p->data + off + 1, n));
    }
    case 0xa:
    case 0xc: {
        if (read_count(p, &pos, low, &count) != 0 || count > (p->len - pos) / p->ref_size) {
            return NULL;
        }
        NwrPlistNode *n = new_node(type == 0xa ? NWR_PLIST_ARRAY : NWR_PLIST_SET);
        if (!n) {
            return NULL;
        }
        n->u.array.items = count ? calloc((size_t)count, sizeof(*n->u.array.items)) : NULL;
        if (count && !n->u.array.items) {
            free(n);
            return NULL;
        }
        for (uint64_t i = 0; i < count; i++) {
            uint64_t ref;
            if (parse_ref(p, p->data + pos + (size_t)i * p->ref_size, &ref) != 0) {
                nwr_plist_free(n);
                return NULL;
            }
            n->u.array.items[i] = parse_object(p, ref, depth + 1);
            if (!n->u.array.items[i]) {
                n->u.array.count = (size_t)i;
                nwr_plist_free(n);
                return NULL;
            }
        }
        n->u.array.count = (size_t)count;
        return n;
    }
    case 0xd: {
        if (read_count(p, &pos, low, &count) != 0 ||
            count > (p->len - pos) / (2 * p->ref_size)) {
            return NULL;
        }
        NwrPlistNode *n = new_node(NWR_PLIST_DICT);
        if (!n) {
            return NULL;
        }
        n->u.dict.keys = count ? calloc((size_t)count, sizeof(*n->u.dict.keys)) : NULL;
        n->u.dict.values = count ? calloc((size_t)count, sizeof(*n->u.dict.values)) : NULL;
        if (count && (!n->u.dict.keys || !n->u.dict.values)) {
            nwr_plist_free(n);
            return NULL;
        }
        const uint8_t *keyrefs = p->data + pos;
        const uint8_t *valrefs = keyrefs + (size_t)count * p->ref_size;
        for (uint64_t i = 0; i < count; i++) {
            uint64_t ref;
            if (parse_ref(p, keyrefs + (size_t)i * p->ref_size, &ref) != 0) {
                n->u.dict.count = (size_t)i;
                nwr_plist_free(n);
                return NULL;
            }
            n->u.dict.keys[i] = parse_object(p, ref, depth + 1);
            if (!n->u.dict.keys[i]) {
                n->u.dict.count = (size_t)i;
                nwr_plist_free(n);
                return NULL;
            }
            if (parse_ref(p, valrefs + (size_t)i * p->ref_size, &ref) != 0) {
                n->u.dict.count = (size_t)i + 1;
                nwr_plist_free(n);
                return NULL;
            }
            n->u.dict.values[i] = parse_object(p, ref, depth + 1);
            if (!n->u.dict.values[i]) {
                n->u.dict.count = (size_t)i + 1;
                nwr_plist_free(n);
                return NULL;
            }
        }
        n->u.dict.count = (size_t)count;
        return n;
    }
    default:
        return NULL;
    }
}

NwrPlistNode *nwr_plist_parse(const uint8_t *data, size_t len)
{
    PlistParser p;
    memset(&p, 0, sizeof(p));
    if (!data || len < 40 || memcmp(data, "bplist00", 8) != 0) {
        return NULL;
    }
    const uint8_t *tr = data + len - 32;
    p.data = data;
    p.len = len;
    p.offset_size = tr[6];
    p.ref_size = tr[7];
    p.num_objects = read_be(tr + 8, 8);
    p.top_object = read_be(tr + 16, 8);
    p.offset_table = read_be(tr + 24, 8);
    if (p.offset_size < 1 || p.offset_size > 8 || p.ref_size < 1 || p.ref_size > 8 ||
        p.num_objects == 0 || p.num_objects > 1000000 ||
        p.offset_table >= len ||
        p.num_objects > (len - p.offset_table) / p.offset_size ||
        p.top_object >= p.num_objects) {
        return NULL;
    }
    p.offsets = data + p.offset_table;
    p.offsets_stride = (size_t)p.offset_size;
    return parse_object(&p, p.top_object, 0);
}

/* ------------------------------------------------------------------------- */
/* Serializer                                                                */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} ByteBuf;

static int buf_append(ByteBuf *b, const void *data, size_t len)
{
    if (len > SIZE_MAX - b->len) {
        return -1;
    }
    size_t need = b->len + len;
    if (need > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < need) {
            if (cap > SIZE_MAX / 2) {
                cap = need;
                break;
            }
            cap *= 2;
        }
        uint8_t *nb = realloc(b->data, cap);
        if (!nb) {
            return -1;
        }
        b->data = nb;
        b->cap = cap;
    }
    if (len) {
        memcpy(b->data + b->len, data, len);
    }
    b->len += len;
    return 0;
}

static int buf_u8(ByteBuf *b, uint8_t v)
{
    return buf_append(b, &v, 1);
}

static int buf_be(ByteBuf *b, uint64_t v, size_t n)
{
    uint8_t tmp[8];
    write_be(tmp, v, n);
    return buf_append(b, tmp, n);
}

typedef struct {
    const NwrPlistNode **nodes;
    size_t count;
    size_t cap;
} NodeList;

static int node_id(const NodeList *list, const NwrPlistNode *node)
{
    for (size_t i = 0; i < list->count; i++) {
        if (list->nodes[i] == node) {
            return (int)i;
        }
    }
    return -1;
}

static int collect_nodes(NodeList *list, const NwrPlistNode *node)
{
    if (!node) {
        return -1;
    }
    if (node_id(list, node) >= 0) {
        return 0;
    }
    if (list->count == list->cap) {
        size_t cap = list->cap ? list->cap * 2 : 64;
        const NwrPlistNode **nn = realloc((void *)list->nodes, cap * sizeof(*nn));
        if (!nn) {
            return -1;
        }
        list->nodes = nn;
        list->cap = cap;
    }
    list->nodes[list->count++] = node;
    if (node->type == NWR_PLIST_ARRAY || node->type == NWR_PLIST_SET) {
        for (size_t i = 0; i < node->u.array.count; i++) {
            if (collect_nodes(list, node->u.array.items[i]) != 0) {
                return -1;
            }
        }
    } else if (node->type == NWR_PLIST_DICT) {
        for (size_t i = 0; i < node->u.dict.count; i++) {
            if (collect_nodes(list, node->u.dict.keys[i]) != 0 ||
                collect_nodes(list, node->u.dict.values[i]) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static int encode_count(ByteBuf *b, uint8_t base_marker, uint64_t count)
{
    if (count < 15) {
        return buf_u8(b, (uint8_t)(base_marker | count));
    }
    if (buf_u8(b, (uint8_t)(base_marker | 0x0f)) != 0) {
        return -1;
    }
    size_t n = count <= 0xff ? 1 : count <= 0xffff ? 2 : count <= 0xffffffffULL ? 4 : 8;
    if (buf_u8(b, (uint8_t)(0x10 | (n == 1 ? 0 : n == 2 ? 1 : n == 4 ? 2 : 3))) != 0) {
        return -1;
    }
    return buf_be(b, count, n);
}

static int encode_int(ByteBuf *b, int64_t value)
{
    size_t n;
    if (value < 0) {
        n = 8; /* CFBinaryPlist writes negatives as 8-byte two's complement */
    } else if (value <= 0xff) {
        n = 1;
    } else if (value <= 0xffff) {
        n = 2;
    } else if (value <= 0xffffffffLL) {
        n = 4;
    } else {
        n = 8;
    }
    if (buf_u8(b, (uint8_t)(0x10 | (n == 1 ? 0 : n == 2 ? 1 : n == 4 ? 2 : 3))) != 0) {
        return -1;
    }
    return buf_be(b, (uint64_t)value, n);
}

static int encode_node(ByteBuf *b, const NodeList *list, const NwrPlistNode *node,
                       size_t ref_size)
{
    switch (node->type) {
    case NWR_PLIST_NULL:
        return buf_u8(b, 0x00);
    case NWR_PLIST_BOOL:
        return buf_u8(b, node->u.boolean ? 0x09 : 0x08);
    case NWR_PLIST_INT:
        return encode_int(b, node->u.integer);
    case NWR_PLIST_REAL: {
        uint8_t tmp[8];
        write_f64_be(tmp, node->u.real);
        if (buf_u8(b, 0x23) != 0) return -1;
        return buf_append(b, tmp, 8);
    }
    case NWR_PLIST_DATE: {
        uint8_t tmp[8];
        write_f64_be(tmp, node->u.date);
        if (buf_u8(b, 0x33) != 0) return -1;
        return buf_append(b, tmp, 8);
    }
    case NWR_PLIST_DATA:
        if (encode_count(b, 0x40, node->u.bytes.len) != 0) return -1;
        return buf_append(b, node->u.bytes.data, node->u.bytes.len);
    case NWR_PLIST_STRING: {
        const uint8_t *s = (const uint8_t *)node->u.string.utf8;
        size_t len = node->u.string.len;
        int ascii = 1;
        for (size_t i = 0; i < len; i++) {
            if (s[i] & 0x80) {
                ascii = 0;
                break;
            }
        }
        if (ascii) {
            if (encode_count(b, 0x50, len) != 0) return -1;
            return buf_append(b, s, len);
        }
        /* Other bplist readers (Python's plistlib among them) do not accept
         * the 0x7 UTF-8 marker, so non-ASCII strings are written as UTF-16BE. */
        size_t out_cap = (len + 1) * 2;
        uint8_t *u16 = malloc(out_cap);
        if (!u16) return -1;
        size_t units = 0;
        size_t i = 0;
        while (i < len) {
            uint32_t cp = 0xfffd;
            uint8_t c = s[i];
            if (c < 0x80) {
                cp = c; i += 1;
            } else if ((c & 0xe0) == 0xc0 && i + 1 < len) {
                cp = ((uint32_t)(c & 0x1f) << 6) | (s[i + 1] & 0x3f);
                i += 2;
            } else if ((c & 0xf0) == 0xe0 && i + 2 < len) {
                cp = ((uint32_t)(c & 0x0f) << 12) |
                     ((uint32_t)(s[i + 1] & 0x3f) << 6) | (s[i + 2] & 0x3f);
                i += 3;
            } else if ((c & 0xf8) == 0xf0 && i + 3 < len) {
                cp = ((uint32_t)(c & 0x07) << 18) |
                     ((uint32_t)(s[i + 1] & 0x3f) << 12) |
                     ((uint32_t)(s[i + 2] & 0x3f) << 6) | (s[i + 3] & 0x3f);
                i += 4;
            } else {
                i += 1;
            }
            if (cp >= 0x10000) {
                uint32_t v = cp - 0x10000;
                uint16_t hi = (uint16_t)(0xd800 + (v >> 10));
                uint16_t lo = (uint16_t)(0xdc00 + (v & 0x3ff));
                u16[units * 2] = (uint8_t)(hi >> 8);
                u16[units * 2 + 1] = (uint8_t)hi;
                units++;
                u16[units * 2] = (uint8_t)(lo >> 8);
                u16[units * 2 + 1] = (uint8_t)lo;
                units++;
            } else {
                u16[units * 2] = (uint8_t)(cp >> 8);
                u16[units * 2 + 1] = (uint8_t)cp;
                units++;
            }
        }
        int rc = encode_count(b, 0x60, units);
        if (rc == 0) rc = buf_append(b, u16, units * 2);
        free(u16);
        return rc;
    }
    case NWR_PLIST_UID: {
        uint64_t v = node->u.uid;
        size_t n = 1;
        while (n < 8 && (v >> (n * 8)) != 0) n++;
        if (buf_u8(b, (uint8_t)(0x80 | (n - 1))) != 0) return -1;
        return buf_be(b, v, n);
    }
    case NWR_PLIST_ARRAY:
    case NWR_PLIST_SET: {
        if (encode_count(b, node->type == NWR_PLIST_ARRAY ? 0xa0 : 0xc0,
                         node->u.array.count) != 0) return -1;
        for (size_t i = 0; i < node->u.array.count; i++) {
            int id = node_id(list, node->u.array.items[i]);
            if (id < 0 || buf_be(b, (uint64_t)id, ref_size) != 0) return -1;
        }
        return 0;
    }
    case NWR_PLIST_DICT: {
        if (encode_count(b, 0xd0, node->u.dict.count) != 0) return -1;
        for (size_t i = 0; i < node->u.dict.count; i++) {
            int id = node_id(list, node->u.dict.keys[i]);
            if (id < 0 || buf_be(b, (uint64_t)id, ref_size) != 0) return -1;
        }
        for (size_t i = 0; i < node->u.dict.count; i++) {
            int id = node_id(list, node->u.dict.values[i]);
            if (id < 0 || buf_be(b, (uint64_t)id, ref_size) != 0) return -1;
        }
        return 0;
    }
    default:
        return -1;
    }
}

uint8_t *nwr_plist_serialize(const NwrPlistNode *root, size_t *out_len)
{
    NodeList list = {0};
    ByteBuf objects = {0};
    ByteBuf result = {0};
    uint64_t *offsets = NULL;
    size_t offset_size;

    if (!root || !out_len) {
        return NULL;
    }
    if (collect_nodes(&list, root) != 0 || list.count == 0) {
        free((void *)list.nodes);
        return NULL;
    }
    size_t ref_size = list.count <= 0xff ? 1 : list.count <= 0xffff ? 2 :
                      list.count <= 0xffffffffULL ? 4 : 8;
    offsets = calloc(list.count, sizeof(*offsets));
    if (!offsets) {
        free((void *)list.nodes);
        return NULL;
    }
    for (size_t i = 0; i < list.count; i++) {
        offsets[i] = 8 + objects.len; /* offsets are from the start of the file */
        if (encode_node(&objects, &list, list.nodes[i], ref_size) != 0) {
            goto fail;
        }
    }
    offset_size = objects.len < 0xffffffffULL ? 4 : 8;
    uint64_t offset_table = 8 + objects.len;
    if (buf_append(&result, "bplist00", 8) != 0 ||
        buf_append(&result, objects.data, objects.len) != 0) {
        goto fail;
    }
    for (size_t i = 0; i < list.count; i++) {
        if (buf_be(&result, offsets[i], (size_t)offset_size) != 0) {
            goto fail;
        }
    }
    uint8_t trailer[32];
    memset(trailer, 0, sizeof(trailer));
    trailer[6] = (uint8_t)offset_size;
    trailer[7] = (uint8_t)ref_size;
    write_be(trailer + 8, list.count, 8);
    write_be(trailer + 16, 0, 8);
    write_be(trailer + 24, offset_table, 8);
    if (buf_append(&result, trailer, sizeof(trailer)) != 0) {
        goto fail;
    }
    free((void *)list.nodes);
    free(offsets);
    free(objects.data);
    *out_len = result.len;
    return result.data;

fail:
    free((void *)list.nodes);
    free(offsets);
    free(objects.data);
    free(result.data);
    return NULL;
}
