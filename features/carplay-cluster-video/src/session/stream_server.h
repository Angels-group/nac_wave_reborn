/*
 * stream_server.h - the listener that accepts the phone's stream 111
 * connection and feeds decrypted Annex-B frames to the decoder daemon.
 */
#ifndef CARPLAY_CLUSTER_VIDEO_STREAM_SERVER_H
#define CARPLAY_CLUSTER_VIDEO_STREAM_SERVER_H

#include <stdint.h>
#include <sys/socket.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Prepare (or replace) the stream-111 listener for a new SETUP.  The socket
 * is bound on port 0 on the same local address the stock RTSP connection
 * arrived on (local_addr/local_len, may be NULL for INADDR_ANY).  On success
 * returns 0 and writes the chosen TCP port to *port_out.  The listener stays
 * alive until the next prepare or process exit.
 */
int nwr_stream_server_prepare(uint64_t stream_connection_id,
                              const struct sockaddr *local_addr,
                              socklen_t local_addr_len,
                              uint16_t *port_out);

/* Stop the current listener (used by the library destructor). */
void nwr_stream_server_stop(void);

#ifdef __cplusplus
}
#endif

#endif
