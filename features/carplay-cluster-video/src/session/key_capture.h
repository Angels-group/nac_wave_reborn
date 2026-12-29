/*
 * key_capture.h - take a read-only copy of the CarPlay session AES key from
 * the stock Wave 2 receiver without owning its MFi session.
 *
 * The stock libNmeCarPlay.so derives the per-stream AES key/IV from a 16-byte
 * session key in its screen-setup path.  This module finds that function in
 * the already-loaded library at runtime by following the two literal
 * references to its "AirPlayStreamKey"/"AirPlayStreamIV" strings (no fixed
 * offsets and no on-disk modification), installs a small in-memory jump, and
 * records the first 16 bytes passed as the key when the stock screen stream
 * is set up.  The original function is still called through a trampoline, so
 * stream 110 and audio behave exactly as before.
 *
 * The jump is restored to the original bytes in a destructor when the
 * library is unloaded.
 */

#ifndef CARPLAY_CLUSTER_VIDEO_KEY_CAPTURE_H
#define CARPLAY_CLUSTER_VIDEO_KEY_CAPTURE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start the background scanner (idempotent). */
void nwr_key_capture_install(void);

/* Wait up to timeout_ms for the session key; returns 1 when copied. */
int nwr_key_capture_wait(uint8_t key[16], int timeout_ms);

/* Non-blocking query. */
int nwr_key_capture_poll(uint8_t key[16]);

#ifdef __cplusplus
}
#endif

#endif
