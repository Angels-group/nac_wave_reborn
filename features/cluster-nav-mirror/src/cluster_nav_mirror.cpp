// cluster-nav-mirror — an LD_PRELOAD observer for the NAC's navigation app.
//
// The idea and several architectural choices here are inspired by the
// NAC UNCHAINED project — its author was first to show this kind of
// mirroring is even possible on this platform. This file is a separate,
// independent implementation of that same idea, written from scratch: its
// own code structure, its own naming, its own design decisions wherever
// the task allows more than one reasonable approach. See
// docs/DESIGN_NOTES.md for what's done so far and what's still open.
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
// timer, and an IN-MEMORY second-source path. A maneuver source feeds
// maneuvers in through cluster_nav_mirror_submit_maneuver() or, for a
// CarPlay phone, whole iAP2 Route Guidance messages through
// cluster_nav_mirror_submit_iap2() (decoded by iap2_route_guidance.*);
// NOTHING is written to disk.
//
// The second source can also drive the cluster's own maneuver widget: when
// CLUSTER_NAV_MIRROR_APPLY=1 is set in the environment, the timer applies
// the decoded maneuver through the real display-proxy setters. Apply is OFF
// by default, so a plain LD_PRELOAD only observes.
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
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <new>

#include <glib.h>

#include "iap2_peer.h"
#include "iap2_route_guidance.h"

// Part of the library's public C API, defined at the bottom of this file.
extern "C" void cluster_nav_mirror_submit_iap2(const uint8_t *data, size_t len);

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
// DispatchSetter() and drained by Flush(). The table covers the full
// INavExportDisplay setter surface, so every method the navigation logic
// calls is observed rather than silently missed.
// ---------------------------------------------------------------------
struct PendingCall {
  bool changed = false;
  uint32_t arg0 = 0;
  uint32_t arg1 = 0;
};

// One slot per intercepted method. The ids are the small numbers passed to
// DispatchSetter by the trampolines at the bottom of this file; they cover
// the full INavExportDisplay setter surface (plus init/send/settingUpdated),
// with room to spare.
constexpr int kMethodCount = 40;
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

  // The setters of INavExportDisplay. The trampolines at the bottom of this
  // file intercept the whole surface; this declaration lists the handful we
  // reason about directly and is deliberately not the full interface.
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

// ---------------------------------------------------------------------
// Track 1b: iAP2 Route Guidance input, and the opt-in path that applies a
// phone maneuver to the cluster's own maneuver widget.
//
// The decoder itself lives in iap2_route_guidance.*: a strict, in-memory
// parser for the phone's RouteGuidance messages. A source hook in the head
// unit's iAP2 transport hands finished control messages in through
// cluster_nav_mirror_submit_iap2(); the timer below turns the decoder's
// current state into a WidgetUpdate and — only when explicitly enabled —
// pushes it to the real display-proxy setters.
//
// APPLY IS OFF BY DEFAULT. Setting CLUSTER_NAV_MIRROR_APPLY=1 in the
// environment switches it on, so a plain LD_PRELOAD only OBSERVES and never
// changes what the cluster shows. See docs/DESIGN_NOTES.md.
// ---------------------------------------------------------------------

static pthread_mutex_t g_iap2_mutex = PTHREAD_MUTEX_INITIALIZER;
static RouteGuidanceModel g_iap2_model;
static std::atomic<long> g_iap2_generation{0};
static long g_applied_iap2_generation = -1;
static std::atomic<void *> g_live_proxy{nullptr};
static bool g_apply_enabled = false;
static bool g_apply_lanes_enabled = false;

// Reassembles control messages from a raw byte hook (see its header). Kept
// behind its own mutex so a transport thread can feed bytes while the model
// mutex is taken by a submit.
static Iap2ControlAssembler g_iap2_assembler;
static pthread_mutex_t g_iap2_assembler_mutex = PTHREAD_MUTEX_INITIALIZER;

// One real function from the next library in the search order — i.e. the
// stock implementation — looked up once.
static void *ResolveNext(const char *name) { return dlsym(RTLD_NEXT, name); }

// Qt5's QString is a single implicitly-shared data pointer. We never look
// inside it: we build one with the target's own QString::fromUtf8, hand its
// address straight to the stock setter, then release it.
struct QStringOpaque {
  void *d;
};

static bool SetStreetName(void *proxy, void *set_street_fn, const char *name) {
  using FromUtf8Fn = void (*)(QStringOpaque *, const char *, int);
  using DtorFn = void (*)(QStringOpaque *);
  static FromUtf8Fn from_utf8 = nullptr;
  static DtorFn dtor = nullptr;
  static bool resolved = false;
  if (!resolved) {
    resolved = true;
    from_utf8 = reinterpret_cast<FromUtf8Fn>(dlsym(RTLD_DEFAULT, "_ZN7QString8fromUtf8EPKci"));
    dtor = reinterpret_cast<DtorFn>(dlsym(RTLD_DEFAULT, "_ZN7QStringD1Ev"));
  }
  if (set_street_fn == nullptr || from_utf8 == nullptr) return false;
  QStringOpaque q{nullptr};
  from_utf8(&q, name, (int)strlen(name));
  reinterpret_cast<void (*)(void *, const QStringOpaque *)>(set_street_fn)(proxy, &q);
  if (dtor != nullptr && q.d != nullptr) dtor(&q);
  return true;
}

// QTime is a single 32-bit word counting milliseconds since local midnight;
// the invalid value (the widget's "no estimate") is 0xFFFFFFFF. We compute
// that word ourselves instead of calling into Qt, so the only assumption is
// the documented layout of the arrival-time value.
static bool ComputeArrivalTime(const Iap2WidgetUpdate &u, uint32_t *out) {
  if (u.has_eta) {
    // The phone's ETA is UTC seconds; the destination's offset in minutes
    // turns it into the local wall clock the cluster shows.
    long long secs = (long long)u.eta_unix_seconds;
    if (u.has_tz_offset) secs += (long long)u.tz_offset_minutes * 60;
    long long sod = secs % 86400;
    if (sod < 0) sod += 86400;
    *out = (uint32_t)(sod * 1000);
    return true;
  }
  if (u.has_time_remaining) {
    // No absolute ETA: current local time plus the time left.
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    tm local{};
    time_t t = now.tv_sec;
    if (localtime_r(&t, &local) == nullptr) return false;
    long long mds = ((((local.tm_hour * 60) + local.tm_min) * 60 + local.tm_sec) * 1000LL) +
                    (long long)u.time_remaining_seconds * 1000LL;
    mds %= 86400000LL;
    if (mds < 0) mds += 86400000LL;
    *out = (uint32_t)mds;
    return true;
  }
  return false;
}

// Applies one WidgetUpdate to the cluster's own maneuver widget by calling
// the real proxy setters. Only setters whose meaning is fully pinned down are
// used: lane guidance needs the stock lane-type enum first, so it is
// deliberately left out for now (see docs/DESIGN_NOTES.md).
static void ApplyWidgetUpdate(const Iap2WidgetUpdate &u) {
  void *proxy = g_live_proxy.load(std::memory_order_acquire);
  if (proxy == nullptr) return;

  using Scalar2Fn = void (*)(void *, uint32_t, uint32_t);
  using Scalar1Fn = void (*)(void *, uint32_t);
  using RefFn = void (*)(void *, const void *);  // Qt value passed by const&
  using VoidFn = void (*)(void *);
  static Scalar2Fn set_pictogram = nullptr;
  static Scalar2Fn set_instruction_distance = nullptr;
  static Scalar1Fn set_distance_to_destination = nullptr;
  static RefFn set_arrival_time = nullptr;
  static Scalar1Fn set_navigation_status = nullptr;
  static void *set_street = nullptr;
  static VoidFn send_fn = nullptr;
  static bool resolved = false;
  if (!resolved) {
    resolved = true;
    set_pictogram = reinterpret_cast<Scalar2Fn>(ResolveNext(
        "_ZN22CNavExportDisplayProxy23setInstructionPictogramEN17INavExportDisplay10EPictogramENS0_22ETelecodingUsageStatusE"));
    set_instruction_distance = reinterpret_cast<Scalar2Fn>(ResolveNext(
        "_ZN22CNavExportDisplayProxy22setInstructionDistanceEjN17INavExportDisplay22ETelecodingUsageStatusE"));
    set_distance_to_destination = reinterpret_cast<Scalar1Fn>(
        ResolveNext("_ZN22CNavExportDisplayProxy24setDistanceToDestinationEj"));
    set_arrival_time = reinterpret_cast<RefFn>(
        ResolveNext("_ZN22CNavExportDisplayProxy14setArrivalTimeERK5QTime"));
    set_navigation_status = reinterpret_cast<Scalar1Fn>(
        ResolveNext("_ZN22CNavExportDisplayProxy19setNavigationStatusEN17INavExportDisplay7EStatusE"));
    set_street = ResolveNext("_ZN22CNavExportDisplayProxy13setStreetNameERK7QString");
    send_fn = reinterpret_cast<VoidFn>(ResolveNext("_ZN22CNavExportDisplayProxy4sendEv"));
  }

  // The stock navigation logic passes usage status 1 while guidance is
  // active for the instruction pictogram and distance; use the same value.
  const uint32_t kUsageActive = 1;
  // The guidance line appears only once the widget's navigation status says
  // guidance is running. The stock EStatus->signal map turns EStatus 0 into
  // the "active" value the car's own navigation uses while guiding.
  const uint32_t kStatusActive = 0;

  if (set_navigation_status != nullptr) {
    set_navigation_status(proxy, kStatusActive);
  }
  if (set_pictogram != nullptr) {
    set_pictogram(proxy, u.pictogram, kUsageActive);
  }
  if (set_instruction_distance != nullptr && u.has_instruction_distance) {
    set_instruction_distance(proxy, u.instruction_distance_m, kUsageActive);
  }
  if (set_distance_to_destination != nullptr && u.has_distance_to_destination) {
    set_distance_to_destination(proxy, u.distance_to_destination_m);
  }
  if (set_street != nullptr && u.has_street_name && u.street_name[0] != '\0') {
    SetStreetName(proxy, set_street, u.street_name);
  }
  if (set_arrival_time != nullptr) {
    uint32_t mds = 0;
    if (ComputeArrivalTime(u, &mds)) set_arrival_time(proxy, &mds);
  }
  if (send_fn != nullptr) send_fn(proxy);
}

// Applies lane guidance to the cluster's lane strip by building the exact
// QVector<ELaneGuidanceType> the stock setter expects and calling it. The
// QVector holds one lane-type value per lane, left to right; the setter
// centres them in its eight slots itself.
//
// Qt5's QVector<T> is a single pointer to an implicitly-shared QArrayData
// header, which is why this can be built without Qt headers: allocate a
// header for `count` 4-byte elements, set its size, write the values at the
// header's data offset, then hand the one-pointer vector to the stock setter.
static void ApplyLaneGuidance(const uint8_t *lane_types, size_t count) {
  void *proxy = g_live_proxy.load(std::memory_order_acquire);
  if (proxy == nullptr || lane_types == nullptr || count == 0 || count > 8) return;

  using AllocFn = void *(*)(uint32_t, uint32_t, uint32_t, uint32_t);
  using DeallocFn = void (*)(void *, uint32_t, uint32_t);
  using RefFn = void (*)(void *, const void *);
  using Scalar1Fn = void (*)(void *, uint32_t);
  using VoidFn = void (*)(void *);
  static AllocFn alloc_fn = nullptr;
  static DeallocFn dealloc_fn = nullptr;
  static RefFn set_lane = nullptr;
  static Scalar1Fn set_lane_visibility = nullptr;
  static VoidFn send_fn = nullptr;
  static bool resolved = false;
  if (!resolved) {
    resolved = true;
    alloc_fn = reinterpret_cast<AllocFn>(dlsym(RTLD_DEFAULT,
        "_ZN10QArrayData8allocateEjjj6QFlagsINS_16AllocationOptionEE"));
    dealloc_fn = reinterpret_cast<DeallocFn>(dlsym(RTLD_DEFAULT, "_ZN10QArrayData10deallocateEPS_jj"));
    set_lane = reinterpret_cast<RefFn>(ResolveNext(
        "_ZN22CNavExportDisplayProxy15setLaneGuidanceERK7QVectorIN17INavExportDisplay17ELaneGuidanceTypeEE"));
    set_lane_visibility = reinterpret_cast<Scalar1Fn>(ResolveNext(
        "_ZN22CNavExportDisplayProxy25setLaneGuidanceVisibilityEN17INavExportDisplay11EVisibilityE"));
    send_fn = reinterpret_cast<VoidFn>(ResolveNext("_ZN22CNavExportDisplayProxy4sendEv"));
  }
  if (alloc_fn == nullptr || dealloc_fn == nullptr || set_lane == nullptr) return;

  // QArrayData header, 4-byte elements, 4-byte alignment, no flags.
  void *header = alloc_fn(4, 4, (uint32_t)count, 0);
  if (header == nullptr) return;
  char *bytes = reinterpret_cast<char *>(header);
  *reinterpret_cast<uint32_t *>(bytes + 4) = (uint32_t)count;  // size
  const uint32_t offset = *reinterpret_cast<uint32_t *>(bytes + 12);
  uint32_t *data = reinterpret_cast<uint32_t *>(bytes + offset);
  for (size_t i = 0; i < count; ++i) data[i] = lane_types[i];

  struct QVectorOpaque {
    void *d;
  } vector{header};

  set_lane(proxy, &vector);
  if (set_lane_visibility != nullptr) {
    set_lane_visibility(proxy, 0);  // EVisibility 0 = show
  }
  if (send_fn != nullptr) send_fn(proxy);
  dealloc_fn(header, 4, 4);
}

// ---------------------------------------------------------------------
// The input half: the phone's Route Guidance, as the session process sends
// it.
//
// The two halves of this feature live in two processes. The session process
// (the one that owns the USB link) is the only place the phone's guidance can
// be seen, and the navigation process is the only place the cluster's widget
// can be driven — so the two talk over one datagram socket, carrying whole
// control messages in one direction and nothing in the other. The socket is
// abstract on Linux: no file, no NAND write, nothing to clean up.
//
// Nothing here is required for the feature to be loaded: with no session
// process sending anything, the socket simply stays empty.
// ---------------------------------------------------------------------

static int g_peer_socket = -1;
static std::atomic<bool> g_guidance_stopped{false};
static bool g_widget_driven = false;

static void StartIap2Peer() {
  int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
  if (fd < 0) {
    g_diag.Err("no socket for the iAP2 hand-off: %s", strerror(errno));
    return;
  }
  struct sockaddr_un addr;
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
#ifdef __linux__
  addr.sun_path[0] = '\0';
  snprintf(addr.sun_path + 1, sizeof(addr.sun_path) - 1, "%s", kIap2PeerSocketName);
  const socklen_t alen = static_cast<socklen_t>(
      offsetof(struct sockaddr_un, sun_path) + 1 + strlen(kIap2PeerSocketName));
#else
  snprintf(addr.sun_path, sizeof(addr.sun_path), "/tmp/%s.sock", kIap2PeerSocketName);
  const socklen_t alen = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) +
                                                strlen(addr.sun_path) + 1);
#endif
  if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), alen) != 0) {
    g_diag.Err("could not bind the iAP2 hand-off: %s", strerror(errno));
    close(fd);
    return;
  }
  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  g_peer_socket = fd;
  g_diag.State("listening for the phone's Route Guidance on the iAP2 hand-off");
}

// Takes everything the session process has sent since the last tick. A
// datagram is one whole control message; StopRouteGuidanceUpdates means the
// session is gone and whatever we drove must stop being shown.
static void DrainIap2Peer() {
  if (g_peer_socket < 0) return;
  for (;;) {
    uint8_t buffer[4096];
    const ssize_t n = recv(g_peer_socket, buffer, sizeof(buffer), 0);
    if (n <= 0) break;
    if (n < 6) continue;
    const uint16_t id = static_cast<uint16_t>((buffer[4] << 8) | buffer[5]);
    if (id == kIap2PeerGuidanceStopped) {
      g_guidance_stopped.store(true, std::memory_order_release);
      continue;
    }
    cluster_nav_mirror_submit_iap2(buffer, static_cast<size_t>(n));
  }
}

// Puts the widget back to showing nothing, for when the phone's guidance ends
// or its session goes away.
//
// It cannot restore what the stock navigation logic last put there: those are
// Qt values the stock code builds on its own stack for the call, so they are
// gone by the time anyone could replay them. It hides what we drove instead —
// and if the stock logic is navigating, its very next update restores every
// field by itself, which is why hiding is enough.
static void ClearWidget() {
  void *proxy = g_live_proxy.load(std::memory_order_acquire);
  if (proxy == nullptr) return;
  using Scalar1Fn = void (*)(void *, uint32_t);
  using VoidFn = void (*)(void *);
  static Scalar1Fn set_navigation_status = nullptr;
  static Scalar1Fn set_detailed_visibility = nullptr;
  static Scalar1Fn set_lane_visibility = nullptr;
  static VoidFn send_fn = nullptr;
  static bool resolved = false;
  if (!resolved) {
    resolved = true;
    set_navigation_status = reinterpret_cast<Scalar1Fn>(ResolveNext(
        "_ZN22CNavExportDisplayProxy19setNavigationStatusEN17INavExportDisplay7EStatusE"));
    set_detailed_visibility = reinterpret_cast<Scalar1Fn>(ResolveNext(
        "_ZN22CNavExportDisplayProxy32setDetailedInstructionVisibilityEN17INavExportDisplay11EVisibilityE"));
    set_lane_visibility = reinterpret_cast<Scalar1Fn>(ResolveNext(
        "_ZN22CNavExportDisplayProxy25setLaneGuidanceVisibilityEN17INavExportDisplay11EVisibilityE"));
    send_fn = reinterpret_cast<VoidFn>(ResolveNext("_ZN22CNavExportDisplayProxy4sendEv"));
  }
  const uint32_t kHide = 1;  // EVisibility: 0 shows, 1 hides
  // Take a finished turn off the cluster widget with status 1 and hide the
  // detailed/lane rows; without the status change the last arrow and street
  // name can stay on screen when the phone disconnects.
  const uint32_t kStatusInactive = 1;
  if (set_navigation_status != nullptr) set_navigation_status(proxy, kStatusInactive);
  if (set_detailed_visibility != nullptr) set_detailed_visibility(proxy, kHide);
  if (set_lane_visibility != nullptr) set_lane_visibility(proxy, kHide);
  if (send_fn != nullptr) send_fn(proxy);
  g_diag.State("the phone's guidance ended: the maneuver widget was told to show nothing");
}

// The 300 ms GLib timer: applies a newly decoded phone maneuver (if apply is
// enabled and the generation changed) and flushes observed changes. No file
// I/O at all.
static long g_applied_generation = -1;

static gboolean OnTimerTick(gpointer /*user_data*/) {
  // Whatever the session process has handed over since the last tick: the
  // phone's guidance messages, and a note when its session went away.
  DrainIap2Peer();
  if (g_guidance_stopped.exchange(false) && g_widget_driven) {
    ClearWidget();
    g_widget_driven = false;
  }

  if (g_apply_enabled) {
    long gen = g_iap2_generation.load(std::memory_order_acquire);
    if (gen != g_applied_iap2_generation) {
      g_applied_iap2_generation = gen;
      Iap2WidgetUpdate u;
      bool have = false;
      uint8_t lane_types[8] = {0};
      size_t lane_count = 0;
      pthread_mutex_lock(&g_iap2_mutex);
      have = BuildWidgetUpdate(g_iap2_model, &u);
      if (have && u.has_lane_guidance && u.lane_guidance != nullptr) {
        lane_count = BuildLaneTypes(*u.lane_guidance, lane_types, sizeof(lane_types));
      }
      pthread_mutex_unlock(&g_iap2_mutex);
      // Never apply anything borrowed from inside the lock.
      u.lane_guidance = nullptr;
      u.has_lane_guidance = false;
      if (have) {
        g_diag.State("iap2 apply pict=%u dist=%u street=\"%s\" lanes=%zu", u.pictogram,
                     u.has_instruction_distance ? u.instruction_distance_m : 0,
                     u.has_street_name ? u.street_name : "", lane_count);
        ApplyWidgetUpdate(u);
        g_widget_driven = true;
        if (g_apply_lanes_enabled && lane_count > 0) {
          ApplyLaneGuidance(lane_types, lane_count);
        }
      } else if (g_widget_driven) {
        // The phone has no route to show any more (it ended it, arrived, or
        // is only rerouting): take our maneuver back off the widget.
        ClearWidget();
        g_widget_driven = false;
      }
    }
  }

  long gen = g_source.generation.load(std::memory_order_acquire);
  if (gen != g_applied_generation) {
    g_applied_generation = gen;
    g_diag.State("maneuver gen=%ld pict=%u dist=%u lanes=%u street=\"%s\"",
                 gen, g_source.instruction_pictogram, g_source.instruction_distance,
                 g_source.lane_guidance, g_source.street_name);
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

  // Publish the instance for the apply path (track 1b) before anything else
  // can try to use it.
  g_live_proxy.store(this, std::memory_order_release);

  g_diag.Init();

  const char *apply_env = getenv("CLUSTER_NAV_MIRROR_APPLY");
  g_apply_enabled = (apply_env != nullptr && strcmp(apply_env, "1") == 0);
  const char *lanes_env = getenv("CLUSTER_NAV_MIRROR_APPLY_LANES");
  g_apply_lanes_enabled = (lanes_env != nullptr && strcmp(lanes_env, "1") == 0);
  if (g_apply_enabled) {
    g_diag.State("apply path ENABLED (CLUSTER_NAV_MIRROR_APPLY=1): phone maneuvers will drive the cluster widget");
  }
  if (g_apply_lanes_enabled) {
    g_diag.State("lane-guidance apply ENABLED (CLUSTER_NAV_MIRROR_APPLY_LANES=1)");
  }
  long tid = syscall(SYS_gettid);
  long pid = getpid();
  g_diag.State("navigation proxy constructed %p, thread %ld%s (pid %ld)",
               (void *)this, tid, tid == pid ? " = main thread" : "", pid);

  // Listen for the phone's Route Guidance. The session process that owns the
  // USB link is a different process, so this is where the two meet.
  StartIap2Peer();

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

// The rest of the INavExportDisplay setter surface. The three macros below
// generate a trampoline for one method each: 0, 1 or 2 arguments after
// `this`. Pointer arguments (QString/QTime/QVector references and enum
// references) arrive as the pointer in a register, so forwarding them as a
// uint32_t is exact on 32-bit ARM — and the trampoline still never
// dereferences anything, it only records and forwards.
//
// The valueless void()/void(uint32_t) signatures here intentionally do not
// declare the real argument types: we never use them, and dlsym resolves the
// real function by the exact mangled name the macro stringifies.
#define CLM_FORWARD_0(sym, id)                                                   \
  void sym(void *self) {                                                         \
    auto resolver = [](int) -> void * { RESOLVE_REAL_METHOD(#sym) };             \
    DispatchSetter(id, self, 0, 0, resolver);                                    \
  }

#define CLM_FORWARD_1(sym, id)                                                   \
  void sym(void *self, uint32_t a0) {                                            \
    auto resolver = [](int) -> void * { RESOLVE_REAL_METHOD(#sym) };             \
    DispatchSetter(id, self, a0, 0, resolver);                                   \
  }

#define CLM_FORWARD_2(sym, id)                                                   \
  void sym(void *self, uint32_t a0, uint32_t a1) {                               \
    auto resolver = [](int) -> void * { RESOLVE_REAL_METHOD(#sym) };             \
    DispatchSetter(id, self, a0, a1, resolver);                                  \
  }

// QString / QTime / QVector reference arguments, forwarded opaquely.
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy13setStreetNameERK7QString, 9)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy14setCountryCodeERK7QString, 10)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy14setArrivalTimeERK5QTime, 11)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy24setDistanceToDestinationEj, 12)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy32setDetailedInstructionStreetNameERK7QString, 13)
CLM_FORWARD_2(
    _ZN22CNavExportDisplayProxy38setDetailedInstructionDynamicPictogramERK7QVectorI20ESegmentDisplayTypesEN17INavExportDisplay23ERoundaboutSegmentValueE,
    14)
CLM_FORWARD_2(
    _ZN22CNavExportDisplayProxy32setDetailedInstructionRoundaboutERK7QVectorI20ESegmentDisplayTypesEN17INavExportDisplay12EDrivingSideE,
    15)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy14setDrivingSideEN17INavExportDisplay12EDrivingSideE, 16)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy18setArrivalFlagIconEN17INavExportDisplay11EVisibilityE, 17)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy18setArrivalTimeIconEN17INavExportDisplay11EVisibilityE, 18)
CLM_FORWARD_1(
    _ZN22CNavExportDisplayProxy21setSafetyLocationIconEN17INavExportDisplay19ESafetyLocationIconE, 19)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy16setMaxLegalSpeedEh, 20)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy13setSpeedLimitEh, 21)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy28setSpeedDisplayAuthorizationEb, 22)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy15setJunctionViewERKN17INavExportDisplay13EJunctionTypeE,
              23)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy19setJunctionViewTypeEh, 24)
CLM_FORWARD_1(
    _ZN22CNavExportDisplayProxy25setJunctionViewVisibilityEN17INavExportDisplay11EVisibilityE, 25)
CLM_FORWARD_1(
    _ZN22CNavExportDisplayProxy28setJunctionViewExitPictogramERKN17INavExportDisplay13EJunctionTypeE,
    26)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy23setJunctionViewExitNameERK7QString, 27)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy25setJunctionViewShieldTextERK7QString, 28)
// Lane guidance: a QVector<ELaneGuidanceType> reference plus its visibility.
CLM_FORWARD_1(
    _ZN22CNavExportDisplayProxy15setLaneGuidanceERK7QVectorIN17INavExportDisplay17ELaneGuidanceTypeEE,
    29)
CLM_FORWARD_1(
    _ZN22CNavExportDisplayProxy25setLaneGuidanceVisibilityEN17INavExportDisplay11EVisibilityE, 30)
// Lifecycle and settings notifications.
CLM_FORWARD_0(_ZN22CNavExportDisplayProxy4initEv, 31)
CLM_FORWARD_0(_ZN22CNavExportDisplayProxy4sendEv, 32)
CLM_FORWARD_1(_ZN22CNavExportDisplayProxy14settingUpdatedEN20IApplicationSettings11ESettingKeyE, 33)

#undef CLM_FORWARD_0
#undef CLM_FORWARD_1
#undef CLM_FORWARD_2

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
// ---------------------------------------------------------------------
// Public entry point for a second consumer of the observed values: it is
// called once per changed field with the method id and its two raw
// arguments, on the timer's thread. Registering one is optional — the
// observer works without it — and nothing here is ever required for the
// cluster to keep working.
// ---------------------------------------------------------------------
void cluster_nav_mirror_set_sink(void (*sink)(int method_id, uint32_t arg0, uint32_t arg1)) {
  cluster_nav_mirror::g_sink = sink;
}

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

// ---------------------------------------------------------------------
// Public entry point for an iAP2 Route Guidance source hook. It takes one
// COMPLETE control message (a whole `0x40 0x40 …` frame, message id 0x5201,
// 0x5202 or 0x5204) exactly as it came off the wire, and merges it into the
// shared decoder. The 300 ms timer then derives the widget update from the
// decoder's state and applies it (when apply is enabled).
//
// NAND-safe and allocation-free: the decoder only writes to its own
// in-memory model. Thread-safe: callable from the iAP2 transport thread.
// Malformed input changes nothing.
// ---------------------------------------------------------------------
void cluster_nav_mirror_submit_iap2(const uint8_t *data, size_t len) {
  pthread_mutex_lock(&cluster_nav_mirror::g_iap2_mutex);
  cluster_nav_mirror::Iap2Status status =
      cluster_nav_mirror::g_iap2_model.FeedMessage(data, len);
  pthread_mutex_unlock(&cluster_nav_mirror::g_iap2_mutex);

  if (status == cluster_nav_mirror::Iap2Status::kMalformed) {
    cluster_nav_mirror::g_diag.Err("malformed iAP2 route-guidance message (%zu bytes) ignored", len);
    return;
  }
  cluster_nav_mirror::g_iap2_generation.fetch_add(1, std::memory_order_release);
}

// Callback for the control-message assembler: one complete message.
static void ClusterNavMirrorOnIap2Message(void * /*opaque*/, const uint8_t *msg, size_t len) {
  cluster_nav_mirror_submit_iap2(msg, len);
}

// ---------------------------------------------------------------------
// Public entry point for a hook that receives raw iAP2 bytes rather than
// whole messages (for example the payloads of iAP2 link-layer packets). The
// assembler finds complete control messages in the stream and forwards each
// one to cluster_nav_mirror_submit_iap2(). Thread-safe; allocation-free; a
// partial message is held until the rest arrives.
// ---------------------------------------------------------------------
void cluster_nav_mirror_feed_iap2_bytes(const uint8_t *data, size_t len) {
  pthread_mutex_lock(&cluster_nav_mirror::g_iap2_assembler_mutex);
  cluster_nav_mirror::g_iap2_assembler.Feed(data, len, ClusterNavMirrorOnIap2Message, nullptr);
  pthread_mutex_unlock(&cluster_nav_mirror::g_iap2_assembler_mutex);
}

}  // extern "C"
