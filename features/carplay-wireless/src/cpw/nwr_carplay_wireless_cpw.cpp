/*
 * nwr_carplay_wireless_cpw.so - Bluetooth iAP2 handover hook.
 *
 * Loaded into the media / SmartApps processes, so the Bluetooth ipod-player
 * child inherits it.  Only a Bluetooth ipod-player is acted on: the first PTY
 * it opens is the iAP2 link to the iPhone.  Outgoing IdentificationInformation
 * is extended with the wireless CarPlay capability and the request
 * 0x5702 is answered with AccessoryWiFiConfigurationInformation 0x5703 using
 * the hotspot settings written by the watcher.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "iap2_wireless.h"

namespace {

constexpr size_t kLinkHeader = 9;
constexpr uint8_t kSof0 = 0xFF;
constexpr uint8_t kSof1 = 0x5A;
constexpr uint8_t kSyn = 0x80;
constexpr uint8_t kAck = 0x40;
constexpr uint8_t kEak = 0x20;
constexpr uint8_t kRst = 0x10;

typedef int (*OpenFn)(const char*, int, ...);
typedef int (*ReadFn)(int, void*, size_t);
typedef ssize_t (*WriteFn)(int, const void*, size_t);
typedef int (*CloseFn)(int);

OpenFn g_real_open;
OpenFn g_real_open64;
ReadFn g_real_read;
WriteFn g_real_write;
CloseFn g_real_close;

pthread_once_t g_once = PTHREAD_ONCE_INIT;
pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
bool g_enabled;
bool g_debug;
int g_transport_fd = -1;

bool g_control_known;
uint8_t g_control_session;
bool g_pending_wifi_reply;
std::string g_wifi_path = "/tmp/nwr_carplay_wireless.wifi";
std::vector<uint8_t> g_in_buffer;
nwr_carplay_wireless::WifiConfig g_cfg;
bool g_cfg_loaded;
bool g_cfg_ok;

void Log(const char* fmt, ...) {
  if (!g_debug) return;
  va_list ap;
  va_start(ap, fmt);
  fputs("nwr-carplay-wireless-cpw: ", stderr);
  vfprintf(stderr, fmt, ap);
  fputc('\n', stderr);
  va_end(ap);
}

bool ContainsNoCase(const char* haystack, const char* needle) {
  if (haystack == nullptr || needle == nullptr) return false;
  const size_t n = strlen(needle);
  if (n == 0) return true;
  for (const char* p = haystack; *p != '\0'; ++p) {
    size_t i = 0;
    while (i < n && p[i] != '\0') {
      char a = p[i];
      char b = needle[i];
      if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
      if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
      if (a != b) break;
      ++i;
    }
    if (i == n) return true;
  }
  return false;
}

std::string ReadSmallFile(const char* path, size_t limit) {
  std::string out;
  int fd = g_real_open ? g_real_open(path, O_RDONLY, 0) : -1;
  if (fd < 0) return out;
  char buf[256];
  while (out.size() < limit) {
    ssize_t n = g_real_read(fd, buf, sizeof(buf));
    if (n <= 0) break;
    out.append(buf, (size_t)n);
  }
  if (g_real_close) g_real_close(fd);
  return out;
}

bool ProcessIsBluetoothIpodPlayer() {
  std::string comm = ReadSmallFile("/proc/self/comm", 128);
  while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\r'))
    comm.pop_back();
  if (comm.find("ipod-player") == std::string::npos) return false;
  if (comm.find("bt-") != std::string::npos) return true;
  std::string cmd = ReadSmallFile("/proc/self/cmdline", 2048);
  for (char& c : cmd) {
    if (c == '\0') c = ' ';
  }
  return ContainsNoCase(cmd.c_str(), "bluetooth");
}

void InitOnce() {
  g_real_open = (OpenFn)dlsym(RTLD_NEXT, "open");
  g_real_open64 = (OpenFn)dlsym(RTLD_NEXT, "open64");
  if (g_real_open64 == nullptr) g_real_open64 = g_real_open;
  g_real_read = (ReadFn)dlsym(RTLD_NEXT, "read");
  g_real_write = (WriteFn)dlsym(RTLD_NEXT, "write");
  g_real_close = (CloseFn)dlsym(RTLD_NEXT, "close");
  const char* dbg = getenv("NWR_CARPLAY_WIRELESS_CPW_DEBUG");
  g_debug = dbg != nullptr && *dbg != '\0' && strcmp(dbg, "0") != 0;
  const char* path = getenv("NWR_CARPLAY_WIRELESS_WIFI_FILE");
  if (path != nullptr && *path != '\0') g_wifi_path = path;
  g_enabled = ProcessIsBluetoothIpodPlayer();
}

bool LoadConfigLocked() {
  if (!g_cfg_loaded) {
    g_cfg_loaded = true;
    g_cfg_ok = nwr_carplay_wireless::ParseWifiConfigFile(g_wifi_path.c_str(), &g_cfg);
    Log("hotspot settings %s (%s)", g_cfg_ok ? "loaded" : "missing or incomplete",
        g_wifi_path.c_str());
  }
  return g_cfg_ok;
}

bool IsTransportPath(const char* path) {
  if (path == nullptr) return false;
  return strncmp(path, "/dev/pts/", 9) == 0 ||
         strncmp(path, "/dev/tty", 8) == 0 ||
         strncmp(path, "/dev/rfcomm", 11) == 0;
}

void ResetSessionLocked() {
  g_control_known = false;
  g_pending_wifi_reply = false;
  g_in_buffer.clear();
}

void FeedInboundLocked(const uint8_t* data, size_t len) {
  g_in_buffer.insert(g_in_buffer.end(), data, data + len);
  size_t off = 0;
  while (g_in_buffer.size() - off >= kLinkHeader) {
    const uint8_t* p = g_in_buffer.data() + off;
    if (p[0] != kSof0 || p[1] != kSof1) {
      ++off;
      continue;
    }
    const size_t total = (size_t)((p[2] << 8) | p[3]);
    if (total < kLinkHeader || total > 0xFFFF) {
      ++off;
      continue;
    }
    if (g_in_buffer.size() - off < total) break;
    uint8_t control, seq, ack, session;
    size_t payload_len = 0;
    if (!nwr_carplay_wireless::LinkParseHeader(p, g_in_buffer.size() - off, nullptr,
                                       &control, &seq, &ack, &session,
                                       &payload_len)) {
      ++off;
      continue;
    }
    const uint8_t* payload = payload_len > 0 ? p + kLinkHeader : nullptr;
    if ((control & kRst) != 0) {
      ResetSessionLocked();
      off += total;
      continue;
    }
    if ((control & kSyn) != 0) {
      if (payload != nullptr) {
        uint8_t cs = 0;
        if (nwr_carplay_wireless::LinkParseControlSession(payload, payload_len, &cs)) {
          g_control_session = cs;
          g_control_known = true;
          Log("link up, control session %u", (unsigned)cs);
        }
      }
      off += total;
      continue;
    }
    if ((control & kEak) != 0 || payload_len == 0) {
      off += total;
      continue;
    }
    if (!g_control_known && payload[0] == 0x40 && payload[1] == 0x40) {
      g_control_session = session;
      g_control_known = true;
    }
    if (g_control_known && session == g_control_session &&
        nwr_carplay_wireless::PayloadContainsMessage(payload, payload_len, 0x5702)) {
      if (!g_pending_wifi_reply) {
        Log("iPhone requested accessory Wi-Fi configuration (0x5702)");
      }
      g_pending_wifi_reply = true;
    }
    off += total;
  }
  if (off > 0) g_in_buffer.erase(g_in_buffer.begin(), g_in_buffer.begin() + off);
}

bool BuildRebuiltPacket(const std::vector<uint8_t>& payload, uint8_t control,
                        uint8_t seq, uint8_t ack, uint8_t session,
                        std::vector<uint8_t>* out) {
  if (out == nullptr || payload.size() + kLinkHeader + 1 > 0xFFFF) return false;
  out->clear();
  out->reserve(kLinkHeader + payload.size() + 1);
  out->push_back(kSof0);
  out->push_back(kSof1);
  out->push_back((uint8_t)((payload.size() + kLinkHeader + 1) >> 8));
  out->push_back((uint8_t)(payload.size() + kLinkHeader + 1));
  out->push_back(control);
  out->push_back(seq);
  out->push_back(ack);
  out->push_back(session);
  unsigned sum = 0;
  for (size_t i = 0; i < 8; ++i) sum += (*out)[i];
  out->push_back((uint8_t)((0u - sum) & 0xFFu));
  out->insert(out->end(), payload.begin(), payload.end());
  unsigned psum = 0;
  for (uint8_t b : payload) psum += b;
  out->push_back((uint8_t)((0u - psum) & 0xFFu));
  return true;
}

void ProcessOutboundLocked(const uint8_t* data, size_t len,
                           std::vector<uint8_t>* out) {
  out->clear();
  size_t off = 0;
  while (off < len) {
    const uint8_t* p = data + off;
    const size_t remain = len - off;
    if (remain < kLinkHeader || p[0] != kSof0 || p[1] != kSof1) {
      out->insert(out->end(), p, p + remain);
      break;
    }
    const size_t total = (size_t)((p[2] << 8) | p[3]);
    if (total < kLinkHeader || total > remain) {
      out->insert(out->end(), p, p + remain);
      break;
    }
    uint8_t control, seq, ack, session;
    size_t payload_len = 0;
    if (!nwr_carplay_wireless::LinkParseHeader(p, remain, nullptr, &control, &seq, &ack,
                                       &session, &payload_len)) {
      out->insert(out->end(), p, p + total);
      off += total;
      continue;
    }
    const uint8_t* payload = payload_len > 0 ? p + kLinkHeader : nullptr;
    bool rebuilt = false;

    if ((control & kRst) != 0) {
      ResetSessionLocked();
    } else if ((control & kSyn) != 0) {
      if (payload != nullptr) {
        uint8_t cs = 0;
        if (nwr_carplay_wireless::LinkParseControlSession(payload, payload_len, &cs)) {
          g_control_session = cs;
          g_control_known = true;
        }
      }
    } else if ((control & (kEak | kSyn | kRst)) == 0 && payload_len > 0 &&
               g_control_known && session == g_control_session) {
      std::vector<uint8_t> new_payload(payload, payload + payload_len);
      bool changed = false;
      if (nwr_carplay_wireless::PayloadContainsMessage(payload, payload_len, 0x1D01)) {
        const bool have_cfg = LoadConfigLocked();
        std::string ssid = have_cfg ? g_cfg.ssid : std::string();
        std::vector<uint8_t> rewritten;
        if (nwr_carplay_wireless::RewriteIdentificationPayload(
                new_payload.data(), new_payload.size(), ssid, &rewritten) &&
            rewritten.size() <= 0xFFFF - kLinkHeader - 1) {
          new_payload.swap(rewritten);
          changed = true;
          Log("identification extended for wireless CarPlay (%zu bytes)",
              new_payload.size());
        }
      }
      if (g_pending_wifi_reply && LoadConfigLocked()) {
        std::vector<uint8_t> appended;
        if (nwr_carplay_wireless::AppendWifiConfigToPayload(
                new_payload.data(), new_payload.size(), g_cfg, &appended) &&
            appended.size() <= 0xFFFF - kLinkHeader - 1) {
          new_payload.swap(appended);
          changed = true;
          g_pending_wifi_reply = false;
          Log("0x5703 appended to an outgoing control packet");
        }
      }
      if (changed) {
        rebuilt = BuildRebuiltPacket(new_payload, control, seq, ack, session,
                                     out);
      }
    } else if (g_pending_wifi_reply &&
               (control & (kEak | kSyn | kRst)) == 0 &&
               (control & kAck) != 0 && (control & ~kAck) == 0 &&
               payload_len == 0 && g_control_known) {
      if (LoadConfigLocked()) {
        std::vector<uint8_t> packet;
        if (nwr_carplay_wireless::AckToWifiConfigPacket(p, total, g_cfg,
                                                g_control_session, &packet)) {
          out->insert(out->end(), packet.begin(), packet.end());
          rebuilt = true;
          g_pending_wifi_reply = false;
          Log("0x5703 sent by turning the link ACK into a data packet (%zu bytes)",
              packet.size());
        }
      }
    }

    if (!rebuilt) out->insert(out->end(), p, p + total);
    off += total;
  }
}

ssize_t RealWriteAll(WriteFn fn, int fd, const uint8_t* data, size_t len) {
  size_t done = 0;
  while (done < len) {
    ssize_t n = fn(fd, data + done, len - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (n == 0) return -1;
    done += (size_t)n;
  }
  return (ssize_t)done;
}

}  // namespace

extern "C" int open(const char* path, int flags, ...) {
  pthread_once(&g_once, InitOnce);
  OpenFn fn = g_real_open;
  if (fn == nullptr) {
    errno = ENOSYS;
    return -1;
  }
  int fd;
  if ((flags & O_CREAT) != 0) {
    va_list ap;
    va_start(ap, flags);
    mode_t mode = (mode_t)va_arg(ap, int);
    va_end(ap);
    fd = fn(path, flags, mode);
  } else {
    fd = fn(path, flags);
  }
  if (fd >= 0 && g_enabled && g_transport_fd < 0 && IsTransportPath(path)) {
    pthread_mutex_lock(&g_lock);
    g_transport_fd = fd;
    ResetSessionLocked();
    pthread_mutex_unlock(&g_lock);
    Log("Bluetooth transport opened on %s (fd %d)", path, fd);
  }
  return fd;
}

extern "C" int open64(const char* path, int flags, ...) {
  pthread_once(&g_once, InitOnce);
  OpenFn fn = g_real_open64 ? g_real_open64 : g_real_open;
  if (fn == nullptr) {
    errno = ENOSYS;
    return -1;
  }
  int fd;
  if ((flags & O_CREAT) != 0) {
    va_list ap;
    va_start(ap, flags);
    mode_t mode = (mode_t)va_arg(ap, int);
    va_end(ap);
    fd = fn(path, flags, mode);
  } else {
    fd = fn(path, flags);
  }
  if (fd >= 0 && g_enabled && g_transport_fd < 0 && IsTransportPath(path)) {
    pthread_mutex_lock(&g_lock);
    g_transport_fd = fd;
    ResetSessionLocked();
    pthread_mutex_unlock(&g_lock);
    Log("Bluetooth transport opened on %s (fd %d)", path, fd);
  }
  return fd;
}

extern "C" ssize_t read(int fd, void* buf, size_t count) {
  pthread_once(&g_once, InitOnce);
  if (g_real_read == nullptr) {
    errno = ENOSYS;
    return -1;
  }
  ssize_t n = g_real_read(fd, buf, count);
  if (n > 0 && g_enabled && fd == g_transport_fd) {
    pthread_mutex_lock(&g_lock);
    FeedInboundLocked((const uint8_t*)buf, (size_t)n);
    pthread_mutex_unlock(&g_lock);
  }
  return n;
}

extern "C" ssize_t write(int fd, const void* buf, size_t count) {
  pthread_once(&g_once, InitOnce);
  if (g_real_write == nullptr) {
    errno = ENOSYS;
    return -1;
  }
  if (!g_enabled || fd != g_transport_fd || buf == nullptr || count == 0) {
    return g_real_write(fd, buf, count);
  }
  pthread_mutex_lock(&g_lock);
  std::vector<uint8_t> out;
  ProcessOutboundLocked((const uint8_t*)buf, count, &out);
  ssize_t rc;
  if (out.size() == count &&
      memcmp(out.data(), buf, count) == 0) {
    rc = g_real_write(fd, buf, count);
  } else {
    ssize_t wrote = RealWriteAll(g_real_write, fd, out.data(), out.size());
    rc = wrote < 0 ? -1 : (ssize_t)count;
  }
  pthread_mutex_unlock(&g_lock);
  return rc;
}

extern "C" int close(int fd) {
  pthread_once(&g_once, InitOnce);
  if (g_real_close == nullptr) {
    errno = ENOSYS;
    return -1;
  }
  if (fd == g_transport_fd) {
    pthread_mutex_lock(&g_lock);
    g_transport_fd = -1;
    ResetSessionLocked();
    pthread_mutex_unlock(&g_lock);
  }
  return g_real_close(fd);
}
