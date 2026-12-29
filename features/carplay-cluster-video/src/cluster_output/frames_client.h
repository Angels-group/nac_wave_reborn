/*
 * frames_client.h - the connector from the decoder daemon's frame socket to
 * the cluster_output staging API.
 *
 * Starts one detached thread when called. The thread connects to the decoder
 * daemon's Unix socket (CLUSTER_OUTPUT_FRAMES_SOCKET, default
 * /tmp/nwr_carplay_cluster.frames), receives NV12 frames and hands them to
 * cluster_overlay_submit_nv12, switching the overlay on while frames arrive
 * and off when the stream stops. If the daemon is not running it retries
 * once a second; the navigation process is otherwise untouched.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_FRAMES_CLIENT_H
#define CARPLAY_CLUSTER_VIDEO_FRAMES_CLIENT_H

#ifdef __cplusplus
extern "C" {
#endif

void cluster_frames_client_start(void);

#ifdef __cplusplus
}
#endif

#endif
