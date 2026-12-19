/*
 * carplay-music-info — public C API.
 *
 * Puts the current track's text on the instrument cluster's media display,
 * through the head unit's export service (com.contiautomotive.export, method
 * SendSignals). In-memory only; nothing is written to disk.
 */

#ifndef CARPLAY_MUSIC_INFO_H_
#define CARPLAY_MUSIC_INFO_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Sends the current track's title, album and artist to the cluster.
 *
 * source_id is the export source identifier. The stock media layer uses 3 for
 * a music device (the iPod); see docs/DESIGN_NOTES.md. It is a parameter
 * because the identifier a given cluster accepts is confirmed on the car.
 *
 * title, album and artist may be NULL or empty; an empty value is sent as an
 * empty signal, the same as the stock exporter does.
 *
 * Returns 0 on success, otherwise 1 (no signal list built), 2 (no system bus)
 * or 3 (the D-Bus call failed).
 */
int carplay_music_info_send_basic_metadata(uint32_t source_id, const char* title,
                                           const char* album, const char* artist);

#ifdef __cplusplus
}
#endif

#endif /* CARPLAY_MUSIC_INFO_H_ */
