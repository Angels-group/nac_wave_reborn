/*
 * frame_link.h - send decrypted H.264 access units to the decoder daemon.
 */
#ifndef CARPLAY_CLUSTER_VIDEO_FRAME_LINK_H
#define CARPLAY_CLUSTER_VIDEO_FRAME_LINK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Send one Annex-B access unit (length-prefixed on the Unix socket). The
 * link is connected lazily and reconnected after errors. Returns 0 if the
 * daemon accepted the whole frame, -1 if it was dropped. */
int nwr_frame_link_send(const uint8_t *data, size_t len);

/* Close the current connection (the daemon then sends "inactive" to the
 * cluster overlay and resets its VPU decoder). */
void nwr_frame_link_close(void);

#ifdef __cplusplus
}
#endif

#endif
