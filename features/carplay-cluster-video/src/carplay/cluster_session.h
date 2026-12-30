/*
 * cluster_session.h - the CarPlay /info and /setup message edits for
 * carplay-cluster-video.
 *
 * The stock Wave 2 CarPlay stack advertises a single screen and rejects
 * stream type 111.  These helpers are the version-independent message side
 * of the session hook:
 *
 *   /info response  add the cluster display descriptor, enable altScreen
 *   /setup request  carry streamConnectionID/uuid of the 111 stream out and
 *                   remove it before the stock receiver sees it
 *   /setup response add the 111 stream answer with our own listening port,
 *                   and merge altScreen/viewAreas into enabledFeatures
 *
 * All three work on binary plists and can be tested on the host against the
 * message shapes defined by the public CarPlay protocol.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_CLUSTER_SESSION_H
#define CARPLAY_CLUSTER_VIDEO_CLUSTER_SESSION_H

#include <stddef.h>
#include <stdint.h>

#include "plist.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NWR_CARPLAY_CLUSTER_UUID "b7e6c5a0-2222-4000-8000-000000000002"
#define NWR_CARPLAY_CLUSTER_URL  "maps:/car/instrumentcluster/map"

typedef struct {
    int width;              /* pixels, 800 on the NAC cluster */
    int height;             /* pixels, 480 */
    int width_mm;           /* 196 */
    int height_mm;          /* 118 */
    int max_fps;            /* 30 */
    int view_width;
    int view_height;
    int safe_x;
    int safe_y;
    int safe_w;
    int safe_h;
    int has_safe_area;
    const char *uuid;
    const char *initial_url;
} NwrCarplayClusterDisplay;

/* 800x480, 196x118 mm, 30 FPS, one view area, no safe area. */
void nwr_carplay_cluster_display_default(NwrCarplayClusterDisplay *disp);

/* Build the display dictionary ("type" = 111) described by disp. */
NwrPlistNode *nwr_carplay_cluster_display_node(const NwrCarplayClusterDisplay *disp);

/* 1 when a display node already has type 111 or the cluster UUID. */
int nwr_carplay_display_is_cluster(const NwrPlistNode *display,
                                   const char *cluster_uuid);

/*
 * Patch an /info response plist.  On success always returns a newly
 * serialized document via out/out_len (caller frees) and reports in
 * *changed whether the cluster display or features were added.
 * Returns 0 on success, -1 on a malformed input or allocation failure.
 */
int nwr_carplay_patch_info(const uint8_t *in, size_t in_len,
                           const NwrCarplayClusterDisplay *disp,
                           uint8_t **out, size_t *out_len, int *changed);

/*
 * Inspect an incoming /setup request plist.  When it contains a stream of
 * type 111, *found is set to 1, *stream_connection_id and uuid are filled,
 * and filtered_out/filtered_len receive a serialized copy of the request
 * without that stream entry (caller frees).  When no 111 stream is present,
 * *found is 0 and *filtered_out is NULL.
 */
int nwr_carplay_extract_stream111(const uint8_t *in, size_t in_len,
                                  int *found,
                                  uint64_t *stream_connection_id,
                                  char uuid_out[64],
                                  uint8_t **filtered_out,
                                  size_t *filtered_len);

/*
 * Patch a /setup response plist: add (or replace) the stream-111 entry with
 * data_port and merge altScreen/viewAreas into enabledFeatures.  The input
 * may be NULL/0 to build a fresh response dictionary (caller combines it
 * with an RTSP status line).  Passing stream_connection_id == 0 AND
 * data_port == 0 merges the features only and does not add a stream entry,
 * for SETUP replies that did not ask for stream 111.
 */
int nwr_carplay_patch_setup_response(const uint8_t *in, size_t in_len,
                                     uint64_t stream_connection_id,
                                     uint16_t data_port,
                                     uint8_t **out, size_t *out_len,
                                     int *changed);

#ifdef __cplusplus
}
#endif

#endif
