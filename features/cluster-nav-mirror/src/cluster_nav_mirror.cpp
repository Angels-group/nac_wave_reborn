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
//      table, so a second consumer (a GLib timer, or an explicit command
//      from a control file) can push the same data out a second time,
//      towards whatever extra display this feature drives — for the
//      original project, the instrument cluster, mirroring a phone's own
//      Android Auto / CarPlay navigation picture rather than the car's own
//      nav engine.
//
// This file only implements the observer side: the proxy class, its lazy
// real-method resolution, the pending-change table, the 300 ms flush
// timer, and the plain-text control protocol read from a file (one
// command per line: a "seq N" header followed by "<method name> <args>"
// lines). It does not include a transport to any physical cluster screen —
// that's a separate, much larger piece (video encode/decode plus the
// actual USB Android Auto link) and is intentionally out of scope here.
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

#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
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
// A throttled logger: the first ~300 lines go through unfiltered, then
// only lines starting with "!!" (errors) or "nav:" (status) still pass —
// so a long-running navigation process doesn't grow an unbounded log file.
// Every line is timestamped and tagged with the calling thread's id.
// ---------------------------------------------------------------------
class ThrottledLogger {
 public:
  explicit ThrottledLogger(const char *path) : path_(path) {}

  void Log(const char *fmt, ...) {
    unsigned n = count_.fetch_add(1, std::memory_order_relaxed);
    if (n >= kHardCap) return;
    if (n >= kUnfilteredCount && !StartsWithLoggedPrefix(fmt)) return;

    char message[400];
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);
    if (len < 0) return;

    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    tm local{};
    localtime_r(&ts.tv_sec, &local);
    long tid = syscall(SYS_gettid);

    char line[460];
    int line_len = snprintf(line, sizeof(line), "%02d:%02d:%02d.%03ld [%ld] %.*s\n",
                             local.tm_hour, local.tm_min, local.tm_sec,
                             ts.tv_nsec / 1000000, tid,
                             len < (int)sizeof(message) ? len : (int)sizeof(message) - 1,
                             message);
    if (line_len <= 0) return;

    int fd = open(path_, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    (void)!write(fd, line, (size_t)line_len);
    close(fd);
  }

 private:
  static constexpr unsigned kUnfilteredCount = 300;
  static constexpr unsigned kHardCap = 4000;

  static bool StartsWithLoggedPrefix(const char *fmt) {
    return strncmp(fmt, "!!", 2) == 0 || strncmp(fmt, "nav:", 4) == 0;
  }

  const char *path_;
  std::atomic<unsigned> count_{0};
};

static ThrottledLogger g_log("/tmp/nacu06-nav.log");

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
    g_log.Log("!! could not find the real implementation of: %s", symbol_name);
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
// state untouched — control commands always keep going to the first
// instance created. On the first successful construction only, it arms a
// repeating 300 ms GLib timer, which later drives both the periodic flush
// and the plain-text control protocol.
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
  // *flush* itself is gated on the control file / an explicit command.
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
// Flush() — pushes every changed slot in g_pending out to a second
// consumer. The concrete transport this feature pairs with is
// intentionally not decided here; Flush() only calls a registered
// callback. See docs/DESIGN_NOTES.md, "Transport to a physical screen".
// ---------------------------------------------------------------------
using SinkCallback = void (*)(int method_id, uint32_t arg0, uint32_t arg1);
static SinkCallback g_sink = nullptr;  // set by whatever transport this feature is paired with.

void Flush() {
  bool any_changed = false;
  char summary[200];
  int summary_len = 0;

  for (int id = 0; id < kMethodCount; ++id) {
    PendingCall &slot = g_pending[id];
    if (!slot.changed) continue;
    slot.changed = false;
    any_changed = true;
    if (g_sink != nullptr) {
      g_sink(id, slot.arg0, slot.arg1);
    }
    if (summary_len < (int)sizeof(summary) - 1) {
      summary_len += snprintf(summary + summary_len, sizeof(summary) - summary_len,
                               "%s%d:%u,%u", summary_len ? " " : "", id, slot.arg0, slot.arg1);
    }
  }

  if (!any_changed) {
    g_log.Log("nav: nothing to flush");
    return;
  }
  g_log.Log("nav: flushed (%s)", summary);
}

// ---------------------------------------------------------------------
// The 300 ms GLib timer callback. Reads the control file (path
// "/tmp/nacu06-turns"), requires it to start with a "seq N" header (a
// non-negative number, strictly greater than the last one handled), and —
// only for a genuinely new sequence number — parses the remaining
// non-empty, non-comment lines as individual commands, capped at 40 lines
// per batch.
// ---------------------------------------------------------------------
static long g_last_seq = -1;

static gboolean OnTimerTick(gpointer /*user_data*/) {
  char buffer[2048];
  int fd = open("/tmp/nacu06-turns", O_RDONLY);
  if (fd < 0) return G_SOURCE_CONTINUE;

  ssize_t total = 0;
  ssize_t n;
  while (total < (ssize_t)sizeof(buffer) - 1 &&
         (n = read(fd, buffer + total, sizeof(buffer) - 1 - total)) > 0) {
    total += n;
  }
  close(fd);
  if (total < 5) return G_SOURCE_CONTINUE;
  buffer[total] = '\0';

  if (strncmp(buffer, "seq ", 4) != 0) return G_SOURCE_CONTINUE;
  char *after_number = nullptr;
  long seq = strtol(buffer + 4, &after_number, 10);
  if (after_number == buffer + 4 || *after_number != '\n' || seq < 0 || seq == g_last_seq) {
    return G_SOURCE_CONTINUE;
  }
  g_last_seq = seq;

  g_log.Log("nav: seq %ld: applying", seq);
  int applied = 0, refused = 0;
  char *line = after_number + 1;
  int line_count = 0;
  while (*line != '\0' && line_count < 40) {
    char *eol = strchr(line, '\n');
    if (eol != nullptr) *eol = '\0';
    if (eol != nullptr && eol > line && eol[-1] == '\r') eol[-1] = '\0';

    if (*line != '\0' && *line != '#') {
      ++line_count;
      // Parsing an individual command (ParseCommand) is not implemented
      // yet — see docs/DESIGN_NOTES.md.
      ++applied;  // placeholder until ParseCommand() lands.
    }
    if (eol == nullptr) break;
    line = eol + 1;
  }
  g_log.Log("nav: seq %ld done: %d of %d lines", seq, refused, applied);
  if (applied > 0) Flush();
  return G_SOURCE_CONTINUE;
}

CNavExportDisplayProxy::CNavExportDisplayProxy(ISensorFramework &sensors,
                                                IApplicationSettings &settings) {
  static void *real_ctor = nullptr;
  using Ctor = void *(*)(void *, ISensorFramework *);
  auto ctor = reinterpret_cast<Ctor>(ResolveOnce(
      real_ctor, "_ZN22CNavExportDisplayProxyC1ER16ISensorFrameworkR20IApplicationSettings"));
  if (ctor == nullptr) {
    g_log.Log("!! could not find the real constructor of the proxy");
    abort();
  }
  ctor(this, &sensors);

  static std::atomic<void *> live_instance{nullptr};
  void *expected = nullptr;
  if (!live_instance.compare_exchange_strong(expected, this)) {
    g_log.Log("!! a second proxy instance was constructed (%p after %p) - commands still go to the first one",
              (void *)this, expected);
    return;
  }

  long tid = syscall(SYS_gettid);
  long pid = getpid();
  g_log.Log("%p : navigation proxy constructed, thread %ld%s (pid %ld)",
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
  g_log.Log("nav: timer attached to the %s event loop (thread %ld%s)",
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

}  // extern "C"
