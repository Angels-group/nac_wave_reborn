// cluster-nav-mirror — an LD_PRELOAD observer for the NAC's navigation app.
//
// The idea and several architectural choices here are inspired by the
// NAC UNCHAINED project ("AA Proxy Cluster Map", feature 06) — its author
// was first to show this kind of mirroring is even possible on this
// platform. This file is a separate, independent implementation of that
// same idea, written from scratch: its own code structure, its own naming,
// its own design decisions wherever the task allows more than one
// reasonable approach. See docs/DESIGN_NOTES.md for what's done so far and
// what's still open.
//
// WHAT THIS DOES
// ---------------
// The NAC's navigation process (NavigationApp, built against
// libNavigationAppLogicLib.so) owns one instance of
// CNavExportDisplayProxy, a class whose methods (setNavigationStatus,
// setInstructionDistance, setDetailedInstructionPictogram,
// setLaneGuidance, setStreetName, setArrivalTime, and more — the full
// surface of the INavExportDisplay interface) are how the navigation
// logic pushes turn-by-turn state towards the instrument cluster's own
// CAN-based display (via libAfwNavExport.so and the car's CAN bus, not
// touched by this file).
//
// This component, loaded via LD_PRELOAD into the NavigationApp process,
// provides its own versions of that proxy class's constructor and setters
// under the same names, so the dynamic linker finds ours first. Each one:
//   1. looks up the real (stock) implementation once, lazily, via
//      dlsym(RTLD_NEXT, ...) and caches the pointer;
//   2. ALWAYS still calls through to that real implementation with the
//      original arguments unchanged — the instrument cluster's native
//      picture and the main-screen navigation keep working exactly as
//      before, untouched;
//   3. additionally records the values it was called with into a shared
//      table, so a second consumer (driven by a GLib timer) can push the
//      same data out a second time, towards whatever extra display this
//      feature drives — for the original project, the instrument cluster,
//      mirroring a phone's own Android Auto / CarPlay navigation picture
//      rather than the car's own nav engine.
//
// This file implements the observer side: the proxy class, its lazy
// real-method resolution, the pending-change table, the 300 ms flush
// timer, and an IN-MEMORY second-source path. A maneuver source (such as a
// CarPlay iAP2 route-guidance parser) feeds maneuvers in through
// cluster_nav_mirror_submit_maneuver(); NOTHING is written to disk.
//
// NAND SAFETY (hardware-critical): Wave 2's NAND chip is fragile and must
// not take frequent runtime writes. So — unlike the project that inspired
// this — there is NO control file: maneuver data flows in memory only, and
// diagnostics go to stderr / an opt-in localhost UDP socket, never to a
// file. See docs/DESIGN_NOTES.md.
//
// It does not include a transport to any physical cluster screen — that's
// a separate, much larger piece and is intentionally out of scope here.
//
// WHY A FRESH IMPLEMENTATION INSTEAD OF THE ORIGINAL FILE
// -----------------------------------------------------------
// The method names this file exports only resolve correctly when the
// binary layout (class fields, enum sizes, argument order) matches one
// specific build of libNavigationAppLogicLib.so. We confirmed the method
// *names* are identical between NAC Wave 2 (21.08.87.32) and NAC Wave 4
// (44.07.33.32) firmware, which is why porting looks realistic at all —
// but matching names don't guarantee matching internal layout between
// different builds. With source available, every fork can rebuild against
// its own target firmware and check its own symbols, instead of trusting
// one binary that was never built or tested against it.
//
// BUILD
// -----
// Cross-compile for the real target: ARM EABI5, Cortex-A9-class core,
// glibc no newer than 2.11 on NAC Wave 2 (newer on Wave 4 — check
// `strings libc.so.6 | grep ^GLIBC_` on your own rootfs and pick a
// matching target; don't assume the host's libc version applies). See
// ../BUILDING.md for the exact build command and its current limits.
//
// STATUS: a working sketch, NOT YET TESTED ON HARDWARE. Everything below
// is written from the intended behaviour, not confirmed by running it on
// a real NAC. See docs/DESIGN_NOTES.md before trusting any specific
// constant.

#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <new>

#include <glib.h>

namespace cluster_nav_mirror {

// ---------------------------------------------------------------------
// Opaque forward declarations for the navigation app's own types. We never
// need their real definitions: every intercepted call is simply forwarded
// to the real implementation with its arguments untouched, so treating
// them as opaque pointers at the call boundary is enough — and keeps this
// file independent of any proprietary header.
// ---------------------------------------------------------------------
class ISensorFramework;
class IApplicationSettings;

// INavExportDisplay's enums. We never construct a value of these
// ourselves — only forward whatever we received — so for our purposes
// they're just small integers at the call boundary. Named here for
// readability, not because we need their internal layout.
enum class EStatus : uint32_t {};
enum class EMapStatus : uint32_t {};
enum class EPictogram : uint32_t {};
enum class ETelecodingUsageStatus : uint32_t {};
enum class EVisibility : uint32_t {};

// ---------------------------------------------------------------------
// Diagnostics — NEVER writes to a file. Wave 2's NAND is fragile and must
// not take runtime writes (see docs/DESIGN_NOTES.md). Output goes to:
//   - stderr (always, cheap), and
//   - a localhost UDP socket the developer can attach to over SSH with
//     `nc -lu <port>`, enabled only when CLUSTER_NAV_MIRROR_DIAG_PORT is
//     set in the environment. Off by default = no socket, minimal cost.
//
// A deliberate filter keeps this readable without grepping a haystack:
//   - levels ERR / STATE / DATA; CLUSTER_NAV_MIRROR_DIAG_LEVEL selects the
//     threshold (default: ERR+STATE, i.e. DATA is suppressed);
//   - every line is tagged "[CLM] <LEVEL>" for easy filtering;
//   - the hot per-field path uses Data() which is suppressed by default,
//     so the normal stream is only errors and state changes.
// ---------------------------------------------------------------------
enum class DiagLevel : int { kErr = 0, kState = 1, kData = 2 };

class Diagnostics {
 public:
  void Init() {
    const char *lvl = getenv("CLUSTER_NAV_MIRROR_DIAG_LEVEL");
    if (lvl != nullptr) {
      if (strcmp(lvl, "data") == 0) threshold_ = DiagLevel::kData;
      else if (strcmp(lvl, "err") == 0) threshold_ = DiagLevel::kErr;
      else threshold_ = DiagLevel::kState;
    }
    const char *port = getenv("CLUSTER_NAV_MIRROR_DIAG_PORT");
    if (port != nullptr) {
      int p = atoi(port);
      if (p > 0 && p < 65536) OpenSocket(p);
    }
  }

  void Err(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
    va_list ap; va_start(ap, fmt); Emit(DiagLevel::kErr, "ERR", fmt, ap); va_end(ap);
  }
  void State(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
    va_list ap; va_start(ap, fmt); Emit(DiagLevel::kState, "STATE", fmt, ap); va_end(ap);
  }
  void Data(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
    va_list ap; va_start(ap, fmt); Emit(DiagLevel::kData, "DATA", fmt, ap); va_end(ap);
  }

 private:
  void OpenSocket(int port) {
    sock_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock_ < 0) return;
    memset(&dest_, 0, sizeof(dest_));
    dest_.sin_family = AF_INET;
    dest_.sin_port = htons((uint16_t)port);
    dest_.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  }

  void Emit(DiagLevel level, const char *tag, const char *fmt, va_list ap) {
    if ((int)level > (int)threshold_) return;

    char message[400];
    int mlen = vsnprintf(message, sizeof(message), fmt, ap);
    if (mlen < 0) return;

    timespec ts{}; clock_gettime(CLOCK_REALTIME, &ts);
    tm local{}; localtime_r(&ts.tv_sec, &local);
    long tid = syscall(SYS_gettid);

    char line[480];
    int n = snprintf(line, sizeof(line), "[CLM] %-5s %02d:%02d:%02d.%03ld [%ld] %.*s\n",
                     tag, local.tm_hour, local.tm_min, local.tm_sec, ts.tv_nsec / 1000000, tid,
                     mlen < (int)sizeof(message) ? mlen : (int)sizeof(message) - 1, message);
    if (n <= 0) return;
    size_t len = n < (int)sizeof(line) ? (size_t)n : sizeof(line) - 1;

    (void)!write(STDERR_FILENO, line, len);
    if (sock_ >= 0) {
      (void)sendto(sock_, line, len, MSG_DONTWAIT, (sockaddr *)&dest_, sizeof(dest_));
    }
  }

  DiagLevel threshold_ = DiagLevel::kState;  // ERR + STATE by default, DATA suppressed.
  int sock_ = -1;
  sockaddr_in dest_{};
};

static Diagnostics g_diag;

// ---------------------------------------------------------------------
// Lazy real-method resolution. Every intercepted method goes through
// this: find the real implementation exactly once via
// dlsym(RTLD_NEXT, name), cache it, and from then on just call it. If it
// is never found, log once and abort — there's no safe way to "pretend"
// to construct a proprietary C++ object whose layout we don't know.
// ---------------------------------------------------------------------
template <typename FnPtr>
FnPtr ResolveOnce(FnPtr &cache, const char *symbol_name) {
  if (cache != nullptr) return cache;
  void *sym = dlsym(RTLD_NEXT, symbol_name);
  cache = reinterpret_cast<FnPtr>(sym);
  if (cache == nullptr) {
    g_diag.Err("could not find the real implementation of: %s", symbol_name);
  }
  return cache;
}

// ---------------------------------------------------------------------
// The pending-change table: one slot per intercepted method, filled in by
// DispatchSetter() and drained by Flush().
//
// Sized for 20 slots — the full method count of the INavExportDisplay
// interface — even though only a subset of those methods has an
// intercepting trampoline implemented so far (see docs/DESIGN_NOTES.md,
// "What's left to do"). Sizing it this way up front makes it easy to wire
// up more trampolines later without changing the data structure again.
// ---------------------------------------------------------------------
struct PendingCall {
  bool changed = false;
  uint32_t arg0 = 0;
  uint32_t arg1 = 0;
};

constexpr int kMethodCount = 20;  // the full setter surface of INavExportDisplay.
static PendingCall g_pending[kMethodCount];
static std::atomic<long> g_generation{0};  // bumped on every applied change; read by Flush().

// ---------------------------------------------------------------------
// CNavExportDisplayProxy — the class whose methods we intercept.
//
// The constructor looks up the real constructor via dlsym, calls it to
// build the real object, and logs that it did. If a second instance is
// constructed while one is already alive, it logs that and leaves shared
// state untouched. On the first successful construction only, it arms a
// repeating 300 ms GLib timer, which drives both the periodic flush of
// observed changes and applying any newly submitted maneuver.
// ---------------------------------------------------------------------
class CNavExportDisplayProxy {
 public:
  CNavExportDisplayProxy(ISensorFramework &sensors, IApplicationSettings &settings);

  // The setters of INavExportDisplay. Only the methods we confirmed exist
  // under this exact name in the target library have a trampoline
  // implemented below — the rest of the interface is intentionally not
  // declared here yet, so the code doesn't pretend to support more than it
  // does. See docs/DESIGN_NOTES.md for the full list and status of each.
  void setNavigationStatus(EStatus v);
  void setNavigationCalculatingStatus(EStatus v);
  void setLocationIsMapped(EMapStatus v);
  void setInstructionPictogram(EPictogram v, ETelecodingUsageStatus u);
  void setInstructionDistance(unsigned v, ETelecodingUsageStatus u);
  void setDetailedInstructionVisibility(EVisibility v);
  void setDetailedInstructionPictogram(EPictogram v);
  void setDetailedInstructionDistance(unsigned v);
  void setDetailedInstructionBargraphSegments(unsigned char v);
};

// A note on object layout: the trampolines below are free functions named
// after the class's methods, taking a pointer to the object (`this`) as
// their first argument — the usual calling convention for methods on ARM
// EABI with GCC/Clang. They never touch a field of `this` directly, only
// pass it through to the real implementation found via dlsym. That's
// exactly what lets this file intercept the class without ever knowing its
// real field layout: every method below takes and returns exactly what its
// signature promises, and forwards the object pointer opaquely.

extern "C" {

// The shared entry point every setter trampoline goes through: the only
// thing that differs between one setter and another is its method id and
// how many arguments it takes (one or two).
static void DispatchSetter(int method_id, void *proxy_this, uint32_t arg0, uint32_t arg1,
                            void *(*lazy_resolver)(int)) {
  void *real_fn = lazy_resolver(method_id);

  // Record the value for a later flush regardless of whether mirroring is
  // active right now — the table is always kept up to date; only the
  // *flush* itself decides what to forward to the sink.
  PendingCall &slot = g_pending[method_id];
  slot.arg0 = arg0;
  slot.arg1 = arg1;
  slot.changed = true;
  g_generation.fetch_add(1, std::memory_order_relaxed);

  // Always forward to the real implementation — that's the whole point of
  // being an observer rather than a replacement.
  if (real_fn != nullptr) {
    using Setter2 = void (*)(void *, uint32_t, uint32_t);
    reinterpret_cast<Setter2>(real_fn)(proxy_this, arg0, arg1);
  }
}

}  // extern "C"

// ---------------------------------------------------------------------
// The second-source path (NAND-safe, in-memory only).
//
// IMPORTANT: unlike the project that inspired this, there is NO control
// file. Wave 2's NAND must not take runtime writes, so a maneuver source
// (e.g. a CarPlay iAP2 route-guidance parser) hands maneuvers in through
// SubmitManeuver() below, straight into memory. The 300 ms timer then
// pushes the current state to the registered sink. Nothing touches disk.
// ---------------------------------------------------------------------

// One maneuver's worth of values the second source wants shown. Plain
// integers/short strings; mirrors the setter surface we forward.
struct ManeuverState {
  std::atomic<long> generation{0};  // bumped by SubmitManeuver, read by the timer.
  uint32_t instruction_pictogram = 0;
  uint32_t instruction_distance = 0;
  uint32_t detailed_pictogram = 0;
  uint32_t detailed_distance = 0;
  uint32_t lane_guidance = 0;
  uint32_t arrival_time = 0;
  uint32_t distance_to_destination = 0;
  char street_name[64] = {0};
};

static ManeuverState g_source;

// Pushes every changed slot in g_pending (the observed stock values) out to
// a second consumer. The concrete transport this feature pairs with is
// intentionally not decided here; Flush() only calls a registered callback.
using SinkCallback = void (*)(int method_id, uint32_t arg0, uint32_t arg1);
static SinkCallback g_sink = nullptr;

void Flush() {
  int changed = 0;
  for (int id = 0; id < kMethodCount; ++id) {
    PendingCall &slot = g_pending[id];
    if (!slot.changed) continue;
    slot.changed = false;
    ++changed;
    if (g_sink != nullptr) g_sink(id, slot.arg0, slot.arg1);
    g_diag.Data("flush id=%d a0=%u a1=%u", id, slot.arg0, slot.arg1);
  }
  if (changed > 0) g_diag.State("flushed %d changed field(s)", changed);
}

// The 300 ms GLib timer: applies a newly submitted maneuver (if the
// generation changed since last time) and flushes observed changes. No file
// I/O at all.
static long g_applied_generation = -1;

static gboolean OnTimerTick(gpointer /*user_data*/) {
  long gen = g_source.generation.load(std::memory_order_acquire);
  if (gen != g_applied_generation) {
    g_applied_generation = gen;
    g_diag.State("maneuver gen=%ld pict=%u dist=%u lanes=%u street=\"%s\"",
                 gen, g_source.instruction_pictogram, g_source.instruction_distance,
                 g_source.lane_guidance, g_source.street_name);
    // Applying the submitted maneuver to the widget (calling the real
    // setters with g_source's values) is the next step — see
    // docs/DESIGN_NOTES.md. Kept separate from observing so the two
    // directions stay independent.
  }
  Flush();
  return G_SOURCE_CONTINUE;
}

CNavExportDisplayProxy::CNavExportDisplayProxy(ISensorFramework &sensors,
                                                IApplicationSettings &settings) {
  static void *real_ctor = nullptr;
  using Ctor = void *(*)(void *, ISensorFramework *, IApplicationSettings *);
  auto ctor = reinterpret_cast<Ctor>(ResolveOnce(
      real_ctor, "_ZN22CNavExportDisplayProxyC1ER16ISensorFrameworkR20IApplicationSettings"));
  if (ctor == nullptr) {
    g_diag.Err("could not find the real constructor of the proxy");
    abort();
  }
  // The real constructor takes both references (see its mangled name:
  // ...R16ISensorFrameworkR20IApplicationSettings). Forward both unchanged.
  ctor(this, &sensors, &settings);

  static std::atomic<void *> live_instance{nullptr};
  void *expected = nullptr;
  if (!live_instance.compare_exchange_strong(expected, this)) {
    g_diag.Err("a second proxy instance was constructed (%p after %p) - commands still go to the first one",
               (void *)this, expected);
    return;
  }

  g_diag.Init();
  long tid = syscall(SYS_gettid);
  long pid = getpid();
  g_diag.State("navigation proxy constructed %p, thread %ld%s (pid %ld)",
               (void *)this, tid, tid == pid ? " = main thread" : "", pid);

  static std::atomic<bool> timer_armed{false};
  if (timer_armed.exchange(true)) return;

  // This component links libglib-2.0 directly at build time: the NAC's
  // navigation process always has GLib loaded already (pulled in
  // transitively by Qt/DBus), so there's no need to resolve it lazily —
  // a direct link is simpler to read and verify.
  GSource *source = g_timeout_source_new(300);
  g_source_set_callback(source, OnTimerTick, nullptr, nullptr);
  GMainContext *ctx = g_main_context_get_thread_default();
  if (ctx == nullptr) ctx = g_main_context_default();
  guint tag = g_source_attach(source, ctx);
  g_source_unref(source);
  g_diag.State("timer attached to the %s event loop (thread %ld%s)",
               ctx == g_main_context_default() ? "default" : "per-thread", tid,
               tid == pid ? " = main thread" : "");
  (void)tag;
}

}  // namespace cluster_nav_mirror

// ---------------------------------------------------------------------
// The exported method trampolines. Each one corresponds to one method of
// the INavExportDisplay interface that we confirmed exists under this
// exact name in both firmware builds we checked (NAC Wave 2 and Wave 4).
// Before adding a trampoline for another method of the interface, confirm
// its name actually exists in your own target firmware — see
// docs/DESIGN_NOTES.md.
// ---------------------------------------------------------------------
using cluster_nav_mirror::CNavExportDisplayProxy;
using cluster_nav_mirror::DispatchSetter;

extern "C" {

// Caches the pointer to one method's real implementation on first use, so
// we don't look it up again on every call.
#define RESOLVE_REAL_METHOD(symbol_name)                        \
  static void *cached = nullptr;                                 \
  if (cached == nullptr) cached = dlsym(RTLD_NEXT, symbol_name); \
  return cached;

void _ZN22CNavExportDisplayProxy19setNavigationStatusEN17INavExportDisplay7EStatusE(
    void *self, uint32_t status) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD("_ZN22CNavExportDisplayProxy19setNavigationStatusEN17INavExportDisplay7EStatusE")
  };
  DispatchSetter(0, self, status, 0, resolver);
}

void _ZN22CNavExportDisplayProxy30setNavigationCalculatingStatusEN17INavExportDisplay7EStatusE(
    void *self, uint32_t status) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD(
        "_ZN22CNavExportDisplayProxy30setNavigationCalculatingStatusEN17INavExportDisplay7EStatusE")
  };
  DispatchSetter(1, self, status, 0, resolver);
}

void _ZN22CNavExportDisplayProxy19setLocationIsMappedEN17INavExportDisplay10EMapStatusE(
    void *self, uint32_t map_status) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD("_ZN22CNavExportDisplayProxy19setLocationIsMappedEN17INavExportDisplay10EMapStatusE")
  };
  DispatchSetter(2, self, map_status, 0, resolver);
}

void _ZN22CNavExportDisplayProxy23setInstructionPictogramEN17INavExportDisplay10EPictogramENS0_22ETelecodingUsageStatusE(
    void *self, uint32_t pictogram, uint32_t usage_status) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD(
        "_ZN22CNavExportDisplayProxy23setInstructionPictogramEN17INavExportDisplay10EPictogramENS0_22ETelecodingUsageStatusE")
  };
  DispatchSetter(3, self, pictogram, usage_status, resolver);
}

void _ZN22CNavExportDisplayProxy22setInstructionDistanceEjN17INavExportDisplay22ETelecodingUsageStatusE(
    void *self, uint32_t distance, uint32_t usage_status) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD(
        "_ZN22CNavExportDisplayProxy22setInstructionDistanceEjN17INavExportDisplay22ETelecodingUsageStatusE")
  };
  DispatchSetter(4, self, distance, usage_status, resolver);
}

void _ZN22CNavExportDisplayProxy32setDetailedInstructionVisibilityEN17INavExportDisplay11EVisibilityE(
    void *self, uint32_t visibility) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD(
        "_ZN22CNavExportDisplayProxy32setDetailedInstructionVisibilityEN17INavExportDisplay11EVisibilityE")
  };
  DispatchSetter(5, self, visibility, 0, resolver);
}

void _ZN22CNavExportDisplayProxy31setDetailedInstructionPictogramEN17INavExportDisplay10EPictogramE(
    void *self, uint32_t pictogram) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD(
        "_ZN22CNavExportDisplayProxy31setDetailedInstructionPictogramEN17INavExportDisplay10EPictogramE")
  };
  DispatchSetter(6, self, pictogram, 0, resolver);
}

void _ZN22CNavExportDisplayProxy30setDetailedInstructionDistanceEj(void *self, uint32_t distance) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD("_ZN22CNavExportDisplayProxy30setDetailedInstructionDistanceEj")
  };
  DispatchSetter(7, self, distance, 0, resolver);
}

void _ZN22CNavExportDisplayProxy38setDetailedInstructionBargraphSegmentsEh(void *self,
                                                                            unsigned char segments) {
  auto resolver = [](int) -> void * {
    RESOLVE_REAL_METHOD("_ZN22CNavExportDisplayProxy38setDetailedInstructionBargraphSegmentsEh")
  };
  DispatchSetter(8, self, segments, 0, resolver);
}

#undef RESOLVE_REAL_METHOD

void *_ZN22CNavExportDisplayProxyC1ER16ISensorFrameworkR20IApplicationSettings(
    void *memory, void *sensors, void *settings) {
  // Placement-new into memory the caller already allocated — this matches
  // how the navigation app itself calls this constructor: it allocates
  // first, then calls the constructor over that memory, rather than
  // expecting the constructor to allocate and return a new object.
  new (memory) CNavExportDisplayProxy(*reinterpret_cast<cluster_nav_mirror::ISensorFramework *>(sensors),
                                       *reinterpret_cast<cluster_nav_mirror::IApplicationSettings *>(settings));
  return memory;
}

// ---------------------------------------------------------------------
// Public entry point for a maneuver source (e.g. a CarPlay iAP2
// route-guidance parser). It writes the maneuver into the in-memory
// ManeuverState and bumps the generation; the 300 ms timer picks it up.
// NAND-safe by construction: no file is touched. Thread-safe to call from
// another thread than the nav event loop.
// ---------------------------------------------------------------------
void cluster_nav_mirror_submit_maneuver(uint32_t instruction_pictogram,
                                        uint32_t instruction_distance,
                                        uint32_t detailed_pictogram,
                                        uint32_t detailed_distance,
                                        uint32_t lane_guidance,
                                        uint32_t arrival_time,
                                        uint32_t distance_to_destination,
                                        const char *street_name) {
  cluster_nav_mirror::ManeuverState &s = cluster_nav_mirror::g_source;
  s.instruction_pictogram = instruction_pictogram;
  s.instruction_distance = instruction_distance;
  s.detailed_pictogram = detailed_pictogram;
  s.detailed_distance = detailed_distance;
  s.lane_guidance = lane_guidance;
  s.arrival_time = arrival_time;
  s.distance_to_destination = distance_to_destination;
  if (street_name != nullptr) {
    snprintf(s.street_name, sizeof(s.street_name), "%s", street_name);
  } else {
    s.street_name[0] = '\0';
  }
  // Publish last: the generation bump is the release that makes all the
  // field writes above visible to the reader (the timer uses acquire).
  s.generation.fetch_add(1, std::memory_order_release);
}

}  // extern "C"
