// cluster_media_export — implementation. Nothing here allocates or touches
// D-Bus; see the header for what it is for.

#include "cluster_media_export.h"

#include <string.h>

namespace carplay_music_info {
namespace {

// Length of `text` that fits in `limit` bytes without cutting a UTF-8
// character in half: a continuation byte (0b10xxxxxx) is never the first byte
// kept after the cut.
size_t Utf8SafeLength(const char* text, size_t limit) {
  size_t len = strlen(text);
  if (len <= limit) return len;
  size_t n = limit;
  while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xc0) == 0x80) {
    --n;
  }
  return n;
}

}  // namespace

bool SetSignalText(ExportSignal* out, int32_t id, const char* text) {
  if (out == nullptr) return false;
  out->id = id;
  out->size = 0;
  if (text == nullptr) return true;  // an empty value, not a missing signal
  const size_t n = Utf8SafeLength(text, kMaxSignalValueBytes);
  memcpy(out->value, text, n);
  out->size = n;
  return true;
}

size_t BuildBasicMetadataSignals(const char* title, const char* album, const char* artist,
                                 ExportSignal* out, size_t capacity) {
  if (out == nullptr || capacity < 3) return 0;
  SetSignalText(&out[0], kSignalTrackTitle, title);
  SetSignalText(&out[1], kSignalAlbum, album);
  SetSignalText(&out[2], kSignalArtist, artist);
  return 3;
}

}  // namespace carplay_music_info
