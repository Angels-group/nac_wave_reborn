/*
 * plist.h - minimal Apple binary property list (bplist00) DOM.
 *
 * CarPlay's /info and /setup messages are binary plists.  To add a second
 * display or answer a stream-111 SETUP without a firmware-specific plist
 * library, the session shim parses the message into this small tree, edits
 * it and serializes it back.  The parser covers the standard bplist types
 * (null, bool, integer, real, date, data, ASCII/UTF-16/UTF-8 strings, UID,
 * array, set, dictionary); the serializer writes a valid bplist00 and
 * preserves shared references and every key it did not edit.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_PLIST_H
#define CARPLAY_CLUSTER_VIDEO_PLIST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NWR_PLIST_NULL = 0,
    NWR_PLIST_BOOL,
    NWR_PLIST_INT,
    NWR_PLIST_REAL,
    NWR_PLIST_DATE,
    NWR_PLIST_DATA,
    NWR_PLIST_STRING,
    NWR_PLIST_UID,
    NWR_PLIST_ARRAY,
    NWR_PLIST_SET,
    NWR_PLIST_DICT,
} NwrPlistType;

typedef struct NwrPlistNode NwrPlistNode;

struct NwrPlistNode {
    NwrPlistType type;
    union {
        int boolean;
        int64_t integer;
        double real;
        double date;                     /* seconds since 2001-01-01, raw */
        struct { uint8_t *data; size_t len; } bytes;
        struct { char *utf8; size_t len; } string;
        uint64_t uid;
        struct { NwrPlistNode **items; size_t count; } array;
        struct { NwrPlistNode **keys; NwrPlistNode **values; size_t count; } dict;
    } u;
};

/* Constructor / destructor. */
NwrPlistNode *nwr_plist_new_null(void);
NwrPlistNode *nwr_plist_new_bool(int value);
NwrPlistNode *nwr_plist_new_int(int64_t value);
NwrPlistNode *nwr_plist_new_real(double value);
NwrPlistNode *nwr_plist_new_data(const void *data, size_t len);
NwrPlistNode *nwr_plist_new_string(const char *utf8);
NwrPlistNode *nwr_plist_new_string_len(const char *utf8, size_t len);
NwrPlistNode *nwr_plist_new_uid(uint64_t uid);
NwrPlistNode *nwr_plist_new_array(void);
NwrPlistNode *nwr_plist_new_dict(void);
void nwr_plist_free(NwrPlistNode *node);

/* Deep copy. */
NwrPlistNode *nwr_plist_clone(const NwrPlistNode *node);

/* Parse / serialize bplist00.  Return NULL on malformed input. */
NwrPlistNode *nwr_plist_parse(const uint8_t *data, size_t len);
uint8_t *nwr_plist_serialize(const NwrPlistNode *root, size_t *out_len);

/* Typed accessors (return NULL / 0 when the node is the wrong type). */
const char *nwr_plist_as_string(const NwrPlistNode *node, size_t *len);
int nwr_plist_as_int(const NwrPlistNode *node, int64_t *out);
int nwr_plist_as_uint(const NwrPlistNode *node, uint64_t *out);
int nwr_plist_as_bool(const NwrPlistNode *node, int *out);

NwrPlistNode *nwr_plist_dict_get(const NwrPlistNode *dict, const char *key);
int nwr_plist_dict_set(NwrPlistNode *dict, const char *key, NwrPlistNode *value);
int nwr_plist_dict_remove(NwrPlistNode *dict, const char *key);
int nwr_plist_array_append(NwrPlistNode *array, NwrPlistNode *value);

#ifdef __cplusplus
}
#endif

#endif
