// Host-side unit tests for the cluster media export core.
//
// Build and run with:
//   c++ -std=c++17 -Wall -Wextra -O2 \
//     features/carplay-music-info/src/cluster_media_export.cpp \
//     features/carplay-music-info/tests/cluster_media_export_test.cpp \
//     -o /tmp/cmi_test && /tmp/cmi_test

#include "../src/cluster_media_export.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

using namespace carplay_music_info;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                \
  do {                                                             \
    ++g_checks;                                                    \
    if (!(cond)) {                                                 \
      ++g_failures;                                                \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
    }                                                              \
  } while (0)

#define CHECK_EQ(a, b)                                                         \
  do {                                                                         \
    ++g_checks;                                                                \
    auto va = (a);                                                             \
    auto vb = (b);                                                             \
    if (!(va == vb)) {                                                         \
      ++g_failures;                                                            \
      std::printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, \
                  #a, #b, (long long)va, (long long)vb);                       \
    }                                                                          \
  } while (0)

static bool SameValue(const ExportSignal& s, const char* text) {
  const size_t n = std::strlen(text);
  return s.size == n && std::memcmp(s.value, text, n) == 0;
}

static void TestSetSignalText() {
  ExportSignal s;
  CHECK(SetSignalText(&s, kSignalTrackTitle, "Main Street"));
  CHECK_EQ(s.id, kSignalTrackTitle);
  CHECK_EQ(s.size, std::strlen("Main Street"));
  CHECK(SameValue(s, "Main Street"));

  // UTF-8 bytes are copied as they are.
  CHECK(SetSignalText(&s, kSignalAlbum, "caf\xc3\xa9"));
  CHECK(SameValue(s, "caf\xc3\xa9"));

  // A null string is an empty value, not a missing signal.
  CHECK(SetSignalText(&s, kSignalArtist, nullptr));
  CHECK_EQ(s.id, kSignalArtist);
  CHECK_EQ(s.size, 0u);

  // A null output is refused.
  CHECK(!SetSignalText(nullptr, kSignalAlbum, "x"));
}

static void TestUtf8Truncation() {
  // A value one byte over the limit, ending in a two-byte character, must not
  // keep half of it.
  std::string text(kMaxSignalValueBytes - 1, 'a');
  text += "\xc3\xa9";  // 'é', two bytes: total length = limit + 1
  CHECK_EQ(text.size(), kMaxSignalValueBytes + 1);

  ExportSignal s;
  CHECK(SetSignalText(&s, kSignalAlbum, text.c_str()));
  // The whole é is dropped: only the ASCII prefix is kept.
  CHECK_EQ(s.size, kMaxSignalValueBytes - 1);
  CHECK(std::memcmp(s.value, text.data(), s.size) == 0);
}

static void TestBuildBasicMetadataSignals() {
  ExportSignal out[3];
  const size_t n = BuildBasicMetadataSignals("Title", "Album", "Artist", out, 3);
  CHECK_EQ(n, 3u);
  CHECK_EQ(out[0].id, kSignalTrackTitle);
  CHECK_EQ(out[1].id, kSignalAlbum);
  CHECK_EQ(out[2].id, kSignalArtist);
  CHECK(SameValue(out[0], "Title"));
  CHECK(SameValue(out[1], "Album"));
  CHECK(SameValue(out[2], "Artist"));

  // Empty fields still produce their signal with an empty value.
  const size_t m = BuildBasicMetadataSignals("", nullptr, "", out, 3);
  CHECK_EQ(m, 3u);
  CHECK_EQ(out[0].id, kSignalTrackTitle);
  CHECK_EQ(out[0].size, 0u);
  CHECK_EQ(out[1].size, 0u);
  CHECK_EQ(out[2].size, 0u);

  // Too small a buffer writes nothing.
  CHECK_EQ(BuildBasicMetadataSignals("T", "A", "R", out, 2), 0u);
  CHECK_EQ(BuildBasicMetadataSignals("T", "A", "R", nullptr, 3), 0u);
}

int main() {
  TestSetSignalText();
  TestUtf8Truncation();
  TestBuildBasicMetadataSignals();

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
