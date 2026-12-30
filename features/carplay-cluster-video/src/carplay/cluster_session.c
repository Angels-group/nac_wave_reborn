/*
 * cluster_session.c - /info and /setup plist edits for the cluster stream.
 */

#include "cluster_session.h"

#include <stdlib.h>
#include <string.h>

void nwr_carplay_cluster_display_default(NwrCarplayClusterDisplay *disp)
{
    if (!disp) {
        return;
    }
    memset(disp, 0, sizeof(*disp));
    disp->width = 800;
    disp->height = 480;
    disp->width_mm = 196;
    disp->height_mm = 118;
    disp->max_fps = 30;
    disp->view_width = 800;
    disp->view_height = 480;
    disp->uuid = NWR_CARPLAY_CLUSTER_UUID;
    disp->initial_url = NWR_CARPLAY_CLUSTER_URL;
}

static int set_int(NwrPlistNode *dict, const char *key, int64_t value)
{
    NwrPlistNode *n = nwr_plist_new_int(value);
    if (!n) {
        return -1;
    }
    if (nwr_plist_dict_set(dict, key, n) != 0) {
        nwr_plist_free(n);
        return -1;
    }
    return 0;
}

static int set_string(NwrPlistNode *dict, const char *key, const char *value)
{
    NwrPlistNode *n = nwr_plist_new_string(value);
    if (!n) {
        return -1;
    }
    if (nwr_plist_dict_set(dict, key, n) != 0) {
        nwr_plist_free(n);
        return -1;
    }
    return 0;
}

static int set_bool(NwrPlistNode *dict, const char *key, int value)
{
    NwrPlistNode *n = nwr_plist_new_bool(value);
    if (!n) {
        return -1;
    }
    if (nwr_plist_dict_set(dict, key, n) != 0) {
        nwr_plist_free(n);
        return -1;
    }
    return 0;
}

/* Modern iOS builds read the physical-screen description from displayPanels
 * and CarKit requires a present, non-empty initialVideoStreams array naming
 * the display's own uuid.  The stock Wave 2 /info has the old schema only, so
 * the proxy adds these fields to both the main display and the cluster. */
static int set_initial_video_streams(NwrPlistNode *display, const char *uuid)
{
    NwrPlistNode *streams;
    NwrPlistNode *entry;

    if (!display || display->type != NWR_PLIST_DICT || !uuid || !*uuid) {
        return -1;
    }
    streams = nwr_plist_new_array();
    entry = nwr_plist_new_dict();
    if (!streams || !entry ||
        set_int(entry, "originXPixels", 0) != 0 ||
        set_int(entry, "originYPixels", 0) != 0 ||
        set_string(entry, "uuid", uuid) != 0 ||
        set_int(entry, "zIndex", 0) != 0 ||
        nwr_plist_array_append(streams, entry) != 0) {
        nwr_plist_free(entry);
        nwr_plist_free(streams);
        return -1;
    }
    if (nwr_plist_dict_set(display, "initialVideoStreams", streams) != 0) {
        nwr_plist_free(streams);
        return -1;
    }
    return 0;
}

NwrPlistNode *nwr_carplay_cluster_display_node(const NwrCarplayClusterDisplay *disp)
{
    NwrPlistNode *d;
    NwrPlistNode *areas;
    NwrPlistNode *area;
    NwrPlistNode *props;
    NwrPlistNode *limited;
    const char *uuid;

    if (!disp) {
        return NULL;
    }
    uuid = disp->uuid ? disp->uuid : NWR_CARPLAY_CLUSTER_UUID;
    d = nwr_plist_new_dict();
    if (!d) {
        return NULL;
    }
    if (set_string(d, "name", "Instrument Cluster") != 0 ||
        set_int(d, "type", 111) != 0 ||
        set_int(d, "widthPixels", disp->width) != 0 ||
        set_int(d, "heightPixels", disp->height) != 0 ||
        set_int(d, "widthPhysical", disp->width_mm) != 0 ||
        set_int(d, "heightPhysical", disp->height_mm) != 0 ||
        set_int(d, "maxFPS", disp->max_fps) != 0 ||
        set_int(d, "features", 0) != 0 ||
        set_string(d, "uuid", uuid) != 0 ||
        set_string(d, "uid", uuid) != 0 ||
        set_string(d, "initialURL", disp->initial_url ? disp->initial_url : NWR_CARPLAY_CLUSTER_URL) != 0 ||
        set_int(d, "initialViewArea", 0) != 0 ||
        set_int(d, "cornerMasks", 0) != 0 ||
        set_bool(d, "nightMode", 1) != 0 ||
        set_bool(d, "limitedUI", 0) != 0) {
        goto fail;
    }

    props = nwr_plist_new_array();
    if (!props) {
        goto fail;
    }
    if (nwr_plist_array_append(props, nwr_plist_new_string("Instrument Cluster")) != 0 ||
        nwr_plist_array_append(props, nwr_plist_new_string("showsInstruments")) != 0 ||
        nwr_plist_dict_set(d, "properties", props) != 0) {
        nwr_plist_free(props);
        goto fail;
    }

    limited = nwr_plist_new_array();
    if (!limited || nwr_plist_dict_set(d, "limitedUIElements", limited) != 0) {
        if (limited) {
            nwr_plist_free(limited);
        }
        goto fail;
    }

    if (set_initial_video_streams(d, uuid) != 0) {
        goto fail;
    }

    areas = nwr_plist_new_array();
    area = nwr_plist_new_dict();
    if (!areas || !area) {
        nwr_plist_free(areas);
        nwr_plist_free(area);
        goto fail;
    }
    if (set_int(area, "originXPixels", 0) != 0 ||
        set_int(area, "originYPixels", 0) != 0 ||
        set_int(area, "widthPixels", disp->view_width) != 0 ||
        set_int(area, "heightPixels", disp->view_height) != 0) {
        nwr_plist_free(area);
        nwr_plist_free(areas);
        goto fail;
    }
    if (disp->has_safe_area) {
        NwrPlistNode *safe = nwr_plist_new_dict();
        if (!safe || set_int(safe, "originXPixels", disp->safe_x) != 0 ||
            set_int(safe, "originYPixels", disp->safe_y) != 0 ||
            set_int(safe, "widthPixels", disp->safe_w) != 0 ||
            set_int(safe, "heightPixels", disp->safe_h) != 0 ||
            nwr_plist_dict_set(area, "safeArea", safe) != 0) {
            if (safe) {
                nwr_plist_free(safe);
            }
            nwr_plist_free(area);
            nwr_plist_free(areas);
            goto fail;
        }
    }
    if (nwr_plist_array_append(areas, area) != 0 ||
        nwr_plist_dict_set(d, "viewAreas", areas) != 0) {
        nwr_plist_free(area);
        nwr_plist_free(areas);
        goto fail;
    }
    return d;

fail:
    nwr_plist_free(d);
    return NULL;
}

static int node_uuid_matches(const NwrPlistNode *d, const char *uuid)
{
    const char *u;
    if (!d || d->type != NWR_PLIST_DICT || !uuid) {
        return 0;
    }
    u = nwr_plist_as_string(nwr_plist_dict_get(d, "uuid"), NULL);
    return u && strcmp(u, uuid) == 0;
}

int nwr_carplay_display_is_cluster(const NwrPlistNode *display,
                                   const char *cluster_uuid)
{
    int64_t type = 0;
    if (!display || display->type != NWR_PLIST_DICT) {
        return 0;
    }
    if (nwr_plist_as_int(nwr_plist_dict_get(display, "type"), &type) == 0 &&
        type == 111) {
        return 1;
    }
    return node_uuid_matches(display, cluster_uuid ? cluster_uuid
                                                   : NWR_CARPLAY_CLUSTER_UUID);
}

static int array_has_string(const NwrPlistNode *arr, const char *s)
{
    if (!arr || (arr->type != NWR_PLIST_ARRAY && arr->type != NWR_PLIST_SET)) {
        return 0;
    }
    for (size_t i = 0; i < arr->u.array.count; i++) {
        const char *v = nwr_plist_as_string(arr->u.array.items[i], NULL);
        if (v && strcmp(v, s) == 0) {
            return 1;
        }
    }
    return 0;
}

static int ensure_feature(NwrPlistNode *dict, const char *key, const char *feature,
                          int create)
{
    NwrPlistNode *arr = nwr_plist_dict_get(dict, key);
    if (!arr) {
        if (!create) {
            return 0;
        }
        arr = nwr_plist_new_array();
        if (!arr || nwr_plist_dict_set(dict, key, arr) != 0) {
            if (arr) {
                nwr_plist_free(arr);
            }
            return -1;
        }
    }
    if (arr->type != NWR_PLIST_ARRAY) {
        return 0;
    }
    if (array_has_string(arr, feature)) {
        return 0;
    }
    NwrPlistNode *s = nwr_plist_new_string(feature);
    if (!s || nwr_plist_array_append(arr, s) != 0) {
        if (s) {
            nwr_plist_free(s);
        }
        return -1;
    }
    return 1;
}

static int merge_features(NwrPlistNode *root, const char *key)
{
    int changed = 0;
    int rc;

    rc = ensure_feature(root, key, "altScreen", 1);
    if (rc < 0) return -1;
    changed |= rc;
    rc = ensure_feature(root, key, "viewAreas", 1);
    if (rc < 0) return -1;
    changed |= rc;
    return changed;
}

/* Makes a display dictionary usable as a modern displayPanels entry: uid is
 * the same string as uuid and initialVideoStreams names that uuid.  Refuses a
 * display without a real uuid, so the main screen's stock 110 mapping is never
 * replaced with a fabricated identity. */
static int modernize_display_panel(NwrPlistNode *display)
{
    const char *uuid;
    if (!display || display->type != NWR_PLIST_DICT) {
        return -1;
    }
    uuid = nwr_plist_as_string(nwr_plist_dict_get(display, "uuid"), NULL);
    if (!uuid || !*uuid) {
        return -1;
    }
    if (set_string(display, "uid", uuid) != 0) {
        return -1;
    }
    return set_initial_video_streams(display, uuid);
}

int nwr_carplay_patch_info(const uint8_t *in, size_t in_len,
                           const NwrCarplayClusterDisplay *disp,
                           uint8_t **out, size_t *out_len, int *changed)
{
    NwrPlistNode *root = NULL;
    NwrPlistNode *displays;
    int local_changed = 0;

    if (!in || !out || !out_len) {
        return -1;
    }
    *out = NULL;
    *out_len = 0;
    if (changed) {
        *changed = 0;
    }
    root = nwr_plist_parse(in, in_len);
    if (!root || root->type != NWR_PLIST_DICT) {
        nwr_plist_free(root);
        return -1;
    }
    displays = nwr_plist_dict_get(root, "displays");
    if (!displays || displays->type != NWR_PLIST_ARRAY) {
        nwr_plist_free(root);
        return -1;
    }
    size_t main_count = 0;
    size_t cluster_count = 0;
    NwrPlistNode *main_display = NULL;
    for (size_t i = 0; i < displays->u.array.count; i++) {
        if (nwr_carplay_display_is_cluster(displays->u.array.items[i],
                                           disp ? disp->uuid : NULL)) {
            cluster_count++;
        } else {
            main_count++;
            if (!main_display) {
                main_display = displays->u.array.items[i];
            }
        }
    }
    if (main_count != 1 || cluster_count > 1) {
        /* The phone expects one main display plus our cluster; leave a
         * response we do not understand untouched instead of guessing. */
        nwr_plist_free(root);
        return -1;
    }
    if (!nwr_carplay_display_is_cluster(main_display, NULL)) {
        const char *mu = nwr_plist_as_string(
            nwr_plist_dict_get(main_display, "uuid"), NULL);
        const char *cu = disp ? (disp->uuid ? disp->uuid : NWR_CARPLAY_CLUSTER_UUID)
                              : NWR_CARPLAY_CLUSTER_UUID;
        if (!mu || !*mu || strcmp(mu, cu) == 0) {
            nwr_plist_free(root);
            return -1;
        }
    }
    if (cluster_count == 0) {
        NwrPlistNode *d = nwr_carplay_cluster_display_node(disp);
        if (!d || nwr_plist_array_append(displays, d) != 0) {
            if (d) {
                nwr_plist_free(d);
            }
            nwr_plist_free(root);
            return -1;
        }
        local_changed = 1;
    }
    for (size_t i = 0; i < displays->u.array.count; i++) {
        if (modernize_display_panel(displays->u.array.items[i]) != 0) {
            nwr_plist_free(root);
            return -1;
        }
    }
    NwrPlistNode *panels = nwr_plist_clone(displays);
    if (!panels || nwr_plist_dict_set(root, "displayPanels", panels) != 0) {
        if (panels) {
            nwr_plist_free(panels);
        }
        nwr_plist_free(root);
        return -1;
    }
    local_changed = 1;  /* the modern displayPanels tree is written */
    int frc = merge_features(root, "extendedFeatures");
    if (frc < 0) {
        nwr_plist_free(root);
        return -1;
    }
    local_changed |= frc;

    uint8_t *buf = nwr_plist_serialize(root, out_len);
    nwr_plist_free(root);
    if (!buf) {
        return -1;
    }
    *out = buf;
    if (changed) {
        *changed = local_changed;
    }
    return 0;
}

static int get_stream_type(const NwrPlistNode *dict, int64_t *type)
{
    if (nwr_plist_as_int(nwr_plist_dict_get(dict, "type"), type) == 0) {
        return 0;
    }
    if (nwr_plist_as_int(nwr_plist_dict_get(dict, "streamType"), type) == 0) {
        return 0;
    }
    return -1;
}

int nwr_carplay_extract_stream111(const uint8_t *in, size_t in_len,
                                  int *found, uint64_t *stream_connection_id,
                                  char uuid_out[64], uint8_t **filtered_out,
                                  size_t *filtered_len)
{
    NwrPlistNode *root;
    NwrPlistNode *streams;
    int hit = 0;

    if (!in || !found || !stream_connection_id || !filtered_out || !filtered_len) {
        return -1;
    }
    *found = 0;
    *filtered_out = NULL;
    *filtered_len = 0;
    if (uuid_out) {
        uuid_out[0] = '\0';
    }
    root = nwr_plist_parse(in, in_len);
    if (!root || root->type != NWR_PLIST_DICT) {
        nwr_plist_free(root);
        return -1;
    }
    streams = nwr_plist_dict_get(root, "streams");
    if (!streams || streams->type != NWR_PLIST_ARRAY) {
        nwr_plist_free(root);
        return 0;
    }
    for (size_t i = 0; i < streams->u.array.count; i++) {
        NwrPlistNode *s = streams->u.array.items[i];
        int64_t type = 0;
        uint64_t cid = 0;
        if (!s || s->type != NWR_PLIST_DICT || get_stream_type(s, &type) != 0 ||
            type != 111) {
            continue;
        }
        if (nwr_plist_as_uint(nwr_plist_dict_get(s, "streamConnectionID"), &cid) != 0) {
            cid = 0;
        }
        *stream_connection_id = cid;
        if (uuid_out) {
            const char *u = nwr_plist_as_string(nwr_plist_dict_get(s, "uuid"), NULL);
            if (u) {
                size_t n = strlen(u);
                if (n >= 64) {
                    n = 63;
                }
                memcpy(uuid_out, u, n);
                uuid_out[n] = '\0';
            }
        }
        nwr_plist_free(s);
        memmove(streams->u.array.items + i, streams->u.array.items + i + 1,
                (streams->u.array.count - i - 1) * sizeof(*streams->u.array.items));
        streams->u.array.count--;
        hit = 1;
        break;
    }
    if (!hit) {
        nwr_plist_free(root);
        return 0;
    }
    uint8_t *buf = nwr_plist_serialize(root, filtered_len);
    nwr_plist_free(root);
    if (!buf) {
        return -1;
    }
    *found = 1;
    *filtered_out = buf;
    return 0;
}

int nwr_carplay_patch_setup_response(const uint8_t *in, size_t in_len,
                                     uint64_t stream_connection_id,
                                     uint16_t data_port,
                                     uint8_t **out, size_t *out_len,
                                     int *changed)
{
    NwrPlistNode *root = NULL;
    NwrPlistNode *streams;
    int local_changed = 0;

    if (!out || !out_len) {
        return -1;
    }
    *out = NULL;
    *out_len = 0;
    if (changed) {
        *changed = 0;
    }
    if (in && in_len) {
        root = nwr_plist_parse(in, in_len);
        if (!root) {
            return -1;
        }
        if (root->type != NWR_PLIST_DICT) {
            nwr_plist_free(root);
            return -1;
        }
    } else {
        root = nwr_plist_new_dict();
        if (!root) {
            return -1;
        }
    }
    int add_stream = (stream_connection_id != 0 || data_port != 0);
    if (add_stream) {
        streams = nwr_plist_dict_get(root, "streams");
        if (!streams) {
            streams = nwr_plist_new_array();
            if (!streams || nwr_plist_dict_set(root, "streams", streams) != 0) {
                if (streams) {
                    nwr_plist_free(streams);
                }
                nwr_plist_free(root);
                return -1;
            }
        }
        if (streams->type != NWR_PLIST_ARRAY) {
            nwr_plist_free(root);
            return -1;
        }
        int exists = 0;
        for (size_t i = 0; i < streams->u.array.count; i++) {
            NwrPlistNode *entry = streams->u.array.items[i];
            int64_t type = 0;
            if (get_stream_type(entry, &type) == 0 && type == 111) {
                int64_t old_port = 0;
                int64_t old_cid = 0;
                exists = 1;
                if (nwr_plist_as_int(nwr_plist_dict_get(entry, "dataPort"),
                                     &old_port) != 0 ||
                    old_port != data_port) {
                    if (set_int(entry, "dataPort", data_port) != 0) {
                        nwr_plist_free(root);
                        return -1;
                    }
                    local_changed = 1;
                }
                if (stream_connection_id != 0 &&
                    (nwr_plist_as_int(
                         nwr_plist_dict_get(entry, "streamConnectionID"),
                         &old_cid) != 0 ||
                     old_cid != (int64_t)stream_connection_id)) {
                    if (set_int(entry, "streamConnectionID",
                                (int64_t)stream_connection_id) != 0) {
                        nwr_plist_free(root);
                        return -1;
                    }
                    local_changed = 1;
                }
                break;
            }
        }
        if (!exists) {
            NwrPlistNode *s = nwr_plist_new_dict();
            if (!s || set_int(s, "dataPort", data_port) != 0 ||
                set_int(s, "type", 111) != 0 ||
                set_int(s, "streamConnectionID", (int64_t)stream_connection_id) != 0 ||
                nwr_plist_array_append(streams, s) != 0) {
                if (s) {
                    nwr_plist_free(s);
                }
                nwr_plist_free(root);
                return -1;
            }
            local_changed = 1;
        }
    }
    int frc = merge_features(root, "enabledFeatures");
    if (frc < 0) {
        nwr_plist_free(root);
        return -1;
    }
    local_changed |= frc;

    uint8_t *buf = nwr_plist_serialize(root, out_len);
    nwr_plist_free(root);
    if (!buf) {
        return -1;
    }
    *out = buf;
    if (changed) {
        *changed = local_changed;
    }
    return 0;
}
