// The iAP2 tap: an LD_PRELOAD observer — and, when asked, requester — for the
// head unit's accessory session.
//
// The process that owns the accessory session talks to the phone through one
// libusb call: an interrupt transfer on the HID endpoint. Interposing that one
// call gives the whole link stream in both directions, which is everything
// this feature needs:
//
//   inbound   the link monitor finds the control stream and hands the phone's
//             Route Guidance to the navigation process, which owns the
//             cluster's maneuver widget;
//   outbound  the stream rewriter can add this feature's own declaration and
//             its subscription, without ever adding a link packet.
//
// Both directions are protocol-level work, so the interesting parts live in
// iap2_link.*, where they are unit-tested on the host; this file is the thin
// part that only exists on the unit.
//
// What is observed is never changed: the return value and the bytes of every
// transfer are exactly what the stock call would have produced. The outgoing
// rewriting is OFF unless CLUSTER_NAV_MIRROR_UPSTREAM=1 is set, because it
// changes what the car declares to the phone and can only be judged on a car.
// Loaded into a process that has no iAP2 session, it simply never sees one and
// does nothing.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include "iap2_link.h"
#include "iap2_peer.h"
#include "iap2_route_guidance.h"

namespace {

using cluster_nav_mirror::Iap2ControlAssembler;
using cluster_nav_mirror::Iap2LinkMonitor;
using cluster_nav_mirror::Iap2OutStream;
using cluster_nav_mirror::Iap2SessionState;

using TransferFn = int (*)(void *dev, unsigned char endpoint, unsigned char *data, int length,
                           int *actual_length, unsigned int timeout);

pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_once_t g_once = PTHREAD_ONCE_INIT;

Iap2LinkMonitor g_in;
Iap2ControlAssembler g_assembler;
Iap2SessionState g_session;
Iap2OutStream g_out;

int g_peer = -1;
bool g_upstream = false;
bool g_debug = false;
bool g_saw_guidance = false;
bool g_saw_link = false;
uint8_t g_subscription[64];
size_t g_subscription_len = 0;

bool EnvIsSet(const char *name) {
  const char *value = getenv(name);
  return value != nullptr && strcmp(value, "1") == 0;
}

void Log(const char *format, ...) {
  va_list args;
  va_start(args, format);
  fputs("[nwr-iap2] ", stderr);
  vfprintf(stderr, format, args);
  fputc('\n', stderr);
  va_end(args);
}

// The datagram address of the navigation process. On Linux it is an abstract
// name: nothing is created on disk, so no write ever reaches the NAND.
socklen_t PeerAddress(struct sockaddr_un *addr) {
  memset(addr, 0, sizeof(*addr));
  addr->sun_family = AF_UNIX;
#ifdef __linux__
  addr->sun_path[0] = '\0';
  snprintf(addr->sun_path + 1, sizeof(addr->sun_path) - 1, "%s",
           cluster_nav_mirror::kIap2PeerSocketName);
  return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 +
                     strlen(cluster_nav_mirror::kIap2PeerSocketName));
#else
  snprintf(addr->sun_path, sizeof(addr->sun_path), "/tmp/%s.sock",
           cluster_nav_mirror::kIap2PeerSocketName);
  return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(addr->sun_path) + 1);
#endif
}

// Hands one complete control message to the navigation process. The socket is
// a datagram one and is never waited on: if nobody is listening the message is
// simply dropped, which is the right answer for an observer.
void Publish(const uint8_t *message, size_t len) {
  if (g_peer < 0) return;
  struct sockaddr_un addr;
  const socklen_t alen = PeerAddress(&addr);
  const ssize_t sent = sendto(g_peer, message, len, MSG_DONTWAIT,
                              reinterpret_cast<struct sockaddr *>(&addr), alen);
  if (sent < 0 && g_debug) {
    Log("could not hand a %zu-byte message over: %s", len, strerror(errno));
  }
}

void OnControlMessage(void * /*opaque*/, const uint8_t *message, size_t len) {
  g_session.Observe(message, len);
  if (len < 6) return;
  const uint16_t id = static_cast<uint16_t>((message[4] << 8) | message[5]);
  if (id != 0x5201 && id != 0x5202 && id != 0x5204) return;
  if (!g_saw_guidance) {
    g_saw_guidance = true;
    Log("the phone is sending Route Guidance: forwarding it to the navigation process");
  }
  Publish(message, len);
}

void OnControlPayload(void * /*opaque*/, const uint8_t *data, size_t len) {
  g_assembler.Feed(data, len, OnControlMessage, nullptr);
}

// The link was reset (the session ended): nothing that came from it is still
// true, so the widget must stop showing it.
void OnLinkReset(void * /*opaque*/) {
  g_assembler.Reset();
  // A new link is a new identification/authentication exchange: without
  // resetting these, the out-stream would believe the old session's
  // declaration and subscription were already settled and leave the next
  // identification untouched.
  g_session.Reset();
  g_out.Reset();
  g_saw_guidance = false;
  static const uint8_t kStopped[] = {0x40, 0x40, 0x00, 0x06, 0x52, 0x03};
  Publish(kStopped, sizeof(kStopped));
}

void Start() {
  g_upstream = EnvIsSet("CLUSTER_NAV_MIRROR_UPSTREAM");
  g_debug = EnvIsSet("CLUSTER_NAV_MIRROR_TAP_DEBUG");
  const char *delay_env = getenv("CLUSTER_NAV_MIRROR_SUBSCRIPTION_DELAY_MS");
  if (delay_env != nullptr && *delay_env != '\0') {
    char *end = nullptr;
    unsigned long ms = strtoul(delay_env, &end, 10);
    if (end != delay_env && *end == '\0' && ms <= 60000ul) {
      g_session.SetSubscribeDelayMs(ms);
    } else if (g_debug) {
      Log("ignoring CLUSTER_NAV_MIRROR_SUBSCRIPTION_DELAY_MS=%s", delay_env);
    }
  }

  if (g_upstream) {
    g_subscription_len = cluster_nav_mirror::BuildStartRouteGuidanceUpdates(
        cluster_nav_mirror::kIap2RouteGuidanceComponentId, g_subscription,
        sizeof(g_subscription));
  }

  g_peer = socket(AF_UNIX, SOCK_DGRAM, 0);
  if (g_peer < 0 && g_debug) {
    Log("no hand-off socket (%s); the guidance will not be forwarded", strerror(errno));
  }
  if (g_upstream) {
    Log("watching the accessory session (pid %d); outgoing rewriting ENABLED; subscription delay %llu ms",
        static_cast<int>(getpid()),
        static_cast<unsigned long long>(g_session.subscribe_delay_ms()));
  } else {
    Log("watching the accessory session (pid %d)", static_cast<int>(getpid()));
  }
}

// The one place the two directions are told apart.
int Tap(TransferFn real, void *dev, unsigned char endpoint, unsigned char *data, int length,
        int *actual_length, unsigned int timeout) {
  pthread_once(&g_once, Start);

  if ((endpoint & 0x80) != 0) {
    // Inbound: the phone's bytes. Observed, never touched.
    const int rc = real(dev, endpoint, data, length, actual_length, timeout);
    if (rc == 0 && data != nullptr && actual_length != nullptr && *actual_length > 0) {
      pthread_mutex_lock(&g_lock);
      if (!g_saw_link) {
        g_saw_link = true;
        Log("the accessory link is live; reassembling it");
      }
      g_in.Feed(data, static_cast<size_t>(*actual_length), OnControlPayload, OnLinkReset, nullptr);
      pthread_mutex_unlock(&g_lock);
    }
    return rc;
  }

  // Outbound: unchanged unless the rewriting was asked for.
  if (!g_upstream || length <= 0) return real(dev, endpoint, data, length, actual_length, timeout);

  Iap2OutStream::Options options;
  options.declare_component = true;
  options.subscribe = true;
  options.subscription = g_subscription;
  options.subscription_len = g_subscription_len;
  options.control_session_known = g_in.control_session_known();
  options.control_session = g_in.control_session();

  uint8_t chunk[4096];
  size_t want = static_cast<size_t>(length);
  if (want > sizeof(chunk)) want = sizeof(chunk);

  // The lock is held across the transfers on purpose: the queue and the link
  // have to stay in step, and a transfer that fails half way leaves the rest
  // of the packet queued for the next call rather than interleaved with
  // another thread's bytes.
  pthread_mutex_lock(&g_lock);
  g_out.Feed(data, static_cast<size_t>(length), options, g_session);
  int rc = 0;
  size_t n = 0;
  while (want > 0 && (n = g_out.Take(chunk, want)) > 0) {
    int sent = 0;
    const int result = real(dev, endpoint, chunk, static_cast<int>(n), &sent, timeout);
    if (result != 0) {
      rc = result;
      break;
    }
  }
  const bool declared = g_out.declared_component();
  const bool subscribed = g_out.subscribed();
  const bool already = g_out.component_already_declared();
  pthread_mutex_unlock(&g_lock);

  static bool reported_declared = false;
  static bool reported_subscribed = false;
  static bool reported_already = false;
  if (already && !reported_already) {
    reported_already = true;
    Log("the identification already declares a route-guidance component: the car owns "
        "that path, so nothing was added and nothing was subscribed");
  } else if (declared && subscribed && !reported_subscribed) {
    reported_subscribed = true;
    Log("the identification now declares the route-guidance component and the "
        "subscription has been sent");
  } else if (declared && !reported_declared) {
    reported_declared = true;
    Log("the identification now declares the route-guidance component");
  }
  if (rc == 0) {
    if (actual_length != nullptr) *actual_length = length;
  } else if (actual_length != nullptr) {
    // The application must not read a length we did not write.
    *actual_length = 0;
  }
  return rc;
}
TransferFn Resolve(const char *name) {
  TransferFn fn = reinterpret_cast<TransferFn>(dlsym(RTLD_NEXT, name));
  if (fn == nullptr && g_debug) Log("could not find %s: %s", name, dlerror());
  return fn;
}

}  // namespace

// The two libusb entry points the accessory session uses. Both are interposed
// the same way; a firmware that uses only one of them is covered either way.
extern "C" int libusb_interrupt_transfer(void *dev, unsigned char endpoint, unsigned char *data,
                                         int length, int *actual_length, unsigned int timeout) {
  static TransferFn real = nullptr;
  if (real == nullptr) real = Resolve("libusb_interrupt_transfer");
  if (real == nullptr) return -1;
  return Tap(real, dev, endpoint, data, length, actual_length, timeout);
}

extern "C" int libusb_bulk_transfer(void *dev, unsigned char endpoint, unsigned char *data,
                                    int length, int *actual_length, unsigned int timeout) {
  static TransferFn real = nullptr;
  if (real == nullptr) real = Resolve("libusb_bulk_transfer");
  if (real == nullptr) return -1;
  return Tap(real, dev, endpoint, data, length, actual_length, timeout);
}
