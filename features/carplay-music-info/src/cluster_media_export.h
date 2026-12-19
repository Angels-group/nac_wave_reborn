/*
 * cluster_media_export — builds the export signals for the cluster's media
 * display.
 *
 * The cluster's media line is fed by the head unit's export component: a
 * system D-Bus service (com.contiautomotive.export) that media sources push
 * short values through with SendSignals(source, signals). A signal is an
 * identifier plus a value; for text the value is the raw UTF-8 bytes.
 *
 * This file is the part that needs no D-Bus and no target: it turns a track's
 * title, album and artist into those signals, so it can be unit-tested on the
 * host. The D-Bus call is in export_service_client.cpp.
 *
 * The identifiers and the "value is raw UTF-8" rule are the ones the head
 * unit's own exporter uses; docs/DESIGN_NOTES.md records where they come from.
 */

#ifndef CARPLAY_MUSIC_INFO_CLUSTER_MEDIA_EXPORT_H_
#define CARPLAY_MUSIC_INFO_CLUSTER_MEDIA_EXPORT_H_

#include <stddef.h>
#include <stdint.h>

namespace carplay_music_info {

// Export signal identifiers used by the cluster's media display. Only the
// ones this feature sends are named here.
enum SignalId : int32_t {
  kSignalSourceNameText = 8,  // an audio source's own name
  kSignalMediaLine1 = 11,     // first media text line
  kSignalMediaLine2 = 17,     // second media text line
  kSignalTrackTitle = 18,     // the current track's title
  kSignalAlbum = 19,          // the current album
  kSignalArtist = 20,         // the current artist
  kSignalFileName = 21,       // the current file name
};

// Fixed size: the target path allocates nothing. Titles and names fit.
constexpr size_t kMaxSignalValueBytes = 512;

// Export source identifier the stock media layer uses for a music device
// (the iPod) on this firmware: getSourceID() maps the music device types to 3
// for the primary source. Passed to the sender rather than baked into the
// call, because the identifier a given cluster accepts is confirmed on the
// car.
constexpr uint32_t kExportSourceIdMusicDevice = 3;

struct ExportSignal {
  int32_t id = 0;
  size_t size = 0;
  uint8_t value[kMaxSignalValueBytes] = {0};
};

// Copies `text` (UTF-8) into `out` as signal `id`, truncating at a character
// boundary if it does not fit. The value is a byte count, not a C string, so
// it is never terminated. A null `text` makes an empty value. Returns false
// only for a null `out`.
bool SetSignalText(ExportSignal* out, int32_t id, const char* text);

// Writes the three signals the cluster needs for the current track — title,
// album, artist, in that order — into `out`. Empty strings still produce
// their signal with an empty value. Returns the number of signals written, or
// 0 when `out` is null or `capacity` is below 3.
size_t BuildBasicMetadataSignals(const char* title, const char* album, const char* artist,
                                 ExportSignal* out, size_t capacity);

}  // namespace carplay_music_info

#endif  // CARPLAY_MUSIC_INFO_CLUSTER_MEDIA_EXPORT_H_
