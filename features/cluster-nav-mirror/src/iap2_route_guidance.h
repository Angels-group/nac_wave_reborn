// iap2_route_guidance — a strict, in-memory decoder for the iAP2
// "Route Guidance" control messages a CarPlay phone sends to the head unit.
//
// WHY THIS EXISTS
// ---------------
// Track 1b of this feature puts a phone's own turn-by-turn maneuvers onto
// the instrument cluster, using the cluster's *native* maneuver widget
// instead of a mirrored video picture. The phone already sends everything
// that widget needs over iAP2 Route Guidance: the current road, the
// distance to the next maneuver, the maneuver kind (turn left, roundabout,
// …), lane guidance and the arrival time.
//
// The wire format decoded here is the open iAP2 Route Guidance protocol,
// documented from the control-message framing and the route-guidance
// parameter tables:
//
//   message   = 0x40 0x40 | length(2) | message_id(2) | parameter*
//   parameter = length(2) | parameter_id(2) | data
//
// Every length is big-endian and counts its own 4- or 6-byte header. A
// "group" parameter's data is itself a sequence of parameters. All of the
// numeric fields are big-endian; strings are UTF-8 and NOT required to be
// NUL-terminated.
//
// NAND SAFETY (hardware-critical): the NAC Wave 2's NAND chip is fragile and
// must not take frequent runtime writes. This decoder is pure in-memory: it
// allocates nothing, opens nothing, and writes nothing to disk. See
// docs/DESIGN_NOTES.md.
//
// STRICT BUT FORWARD-COMPATIBLE
// -----------------------------
// Structural errors (bad framing, a length that overruns the buffer, a
// length below its own header, a wrong-width field) make the whole message
// fail: FeedMessage() then merges NOTHING, so a malformed message can never
// leave the model half-updated. Unknown parameter ids are skipped on
// purpose, so a newer phone firmware that adds fields still works.

#ifndef CLUSTER_NAV_MIRROR_IAP2_ROUTE_GUIDANCE_H_
#define CLUSTER_NAV_MIRROR_IAP2_ROUTE_GUIDANCE_H_

#include <stddef.h>
#include <stdint.h>

namespace cluster_nav_mirror {

// Control-message ids this decoder understands.
enum Iap2MessageId : uint16_t {
  kIap2StartRouteGuidanceUpdates = 0x5200,  // head unit -> phone (we send this)
  kIap2RouteGuidanceUpdate = 0x5201,        // phone -> head unit (route-wide state)
  kIap2RouteGuidanceManeuverUpdate = 0x5202,// phone -> head unit (one maneuver)
  kIap2StopRouteGuidanceUpdates = 0x5203,   // head unit -> phone
  kIap2LaneGuidanceInformation = 0x5204,    // phone -> head unit (one junction)
};

// Parameter ids of RouteGuidanceUpdate (0x5201).
namespace rg {
enum : uint16_t {
  kComponentIdentifiers = 0,
  kState = 1,
  kManeuverState = 2,
  kCurrentRoadName = 3,
  kDestinationName = 4,
  kEstimatedTimeOfArrival = 5,
  kTimeRemainingToDestination = 6,
  kDistanceRemaining = 7,
  kDistanceRemainingUnits = 9,
  kDistanceToNextManeuver = 10,
  kDistanceToNextManeuverUnits = 12,
  kCurrentManeuverList = 13,
  kManeuverCount = 14,
  kVisibleInApp = 15,
  kLaneGuidanceIndex = 16,
  kLaneGuidanceTotalCount = 17,
  kLaneGuidanceShowing = 18,
  kSourceName = 19,
  kSourceSupportsRouteGuidance = 20,
  kDestinationTimezoneOffsetMinutes = 21,
};
}  // namespace rg

// Parameter ids of RouteGuidanceManeuverUpdate (0x5202).
namespace rgm {
enum : uint16_t {
  kComponentIdentifiers = 0,
  kIndex = 1,
  kDescription = 2,
  kManeuverType = 3,
  kAfterManeuverRoadName = 4,
  kDistanceBetweenManeuver = 5,
  kDistanceBetweenManeuverUnits = 7,
  kDrivingSide = 8,
  kJunctionType = 9,
  kJunctionElementAngle = 10,
  kJunctionElementExitAngle = 11,
  kLinkedLaneGuidanceInformation = 12,
  kExitInfo = 13,
};
}  // namespace rgm

// Parameter ids of LaneGuidanceInformation (0x5204) and its lane groups.
namespace lg {
enum : uint16_t {
  kComponentIdentifiers = 0,
  kIndex = 1,
  kLaneInformation = 2,
  kDescription = 3,
};
namespace la {
enum : uint16_t {
  kPosition = 0,
  kStatus = 1,
  kDirection = 2,
  kHighlightDirection = 3,
};
}  // namespace la
}  // namespace lg

// RouteGuidanceState (0x5201 parameter 1).
enum Iap2RouteGuidanceState : uint8_t {
  kIap2NoRoute = 0,
  kIap2RouteSet = 1,
  kIap2Arrived = 2,
  kIap2Loading = 3,
  kIap2Locating = 4,
  kIap2Rerouting = 5,
  kIap2Proceed = 6,
};

// ManeuverState (0x5201 parameter 2).
enum Iap2ManeuverState : uint8_t {
  kIap2ManeuverContinue = 0,
  kIap2ManeuverInitial = 1,
  kIap2ManeuverPrepare = 2,
  kIap2ManeuverExecute = 3,
};

// DrivingSide (0x5202 parameter 8).
enum Iap2DrivingSide : uint8_t {
  kIap2RightHandTraffic = 0,
  kIap2LeftHandTraffic = 1,
};

// JunctionType (0x5202 parameter 9).
enum Iap2JunctionType : uint8_t {
  kIap2Intersection = 0,
  kIap2Roundabout = 1,
};

// Result of feeding one control message to the decoder.
enum class Iap2Status {
  kOk,        // a route-guidance message we understood; merged into the model
  kIgnored,   // valid framing, but not one of the messages we handle
  kMalformed, // framing/TLV error: NOTHING was merged
};

// Capacity limits. The phone may send more; extra entries are simply not
// stored (no dynamic allocation anywhere). Lane direction arrays are
// degrees, repeated once per direction the lane allows.
constexpr size_t kIap2MaxRoadName = 64;
constexpr size_t kIap2MaxManeuvers = 8;
constexpr size_t kIap2MaxLaneGuidances = 8;
constexpr size_t kIap2MaxLanesPerGuidance = 8;
constexpr size_t kIap2MaxLaneDirections = 6;
constexpr size_t kIap2MaxCurrentManeuvers = 4;
constexpr size_t kIap2MaxJunctionElements = 8;

// One maneuver, keyed by its index (0x5202 parameter 1). Absent fields keep
// their last value until the phone updates them again.
struct Iap2Maneuver {
  bool present = false;
  uint16_t index = 0;
  uint8_t type = 0;  // iAP2 ManeuverType, 0..53
  bool has_driving_side = false;
  uint8_t driving_side = 0;
  bool has_junction_type = false;
  uint8_t junction_type = 0;
  bool has_distance_between = false;
  uint32_t distance_between_m = 0;
  bool has_linked_lane = false;
  uint16_t linked_lane_index = 0;
  // Junction geometry (0x5202 parameters 10 and 11): the angles of the roads
  // that meet at this maneuver, and the angle of the road it exits on. The
  // phone sends them only when it has something to draw; an entry element is
  // implied at 180 degrees, positive angles to the right.
  bool has_junction_elements = false;
  uint8_t junction_element_count = 0;
  int16_t junction_elements[kIap2MaxJunctionElements] = {0};
  bool has_junction_exit_angle = false;
  int16_t junction_exit_angle = 0;
  char after_road[kIap2MaxRoadName] = {0};
  char description[kIap2MaxRoadName] = {0};
  char exit_info[kIap2MaxRoadName] = {0};
};

// One lane of a lane-guidance entry (a sub-parameter of 0x5204 parameter 2).
struct Iap2Lane {
  uint16_t position = 0;
  uint8_t status = 0;  // 0 bad, 1 good, 2 preferred/recommended
  uint8_t direction_count = 0;
  int16_t directions[kIap2MaxLaneDirections] = {0};
  bool has_highlight = false;
  int16_t highlight = 0;
};

// Lane guidance for one junction (0x5204), keyed by its index.
struct Iap2LaneGuidance {
  bool present = false;
  uint16_t index = 0;
  uint8_t lane_count = 0;
  Iap2Lane lanes[kIap2MaxLanesPerGuidance];
  char description[kIap2MaxRoadName] = {0};
};

// The route-wide state, merged from every RouteGuidanceUpdate (0x5201).
struct Iap2RouteState {
  uint8_t state = kIap2NoRoute;
  bool route_present = false;  // state != kIap2NoRoute
  bool arrived = false;        // state == kIap2Arrived
  bool has_maneuver_state = false;
  uint8_t maneuver_state = 0;
  bool has_current_road = false;
  char current_road[kIap2MaxRoadName] = {0};
  bool has_destination = false;
  char destination[kIap2MaxRoadName] = {0};
  bool has_eta = false;
  uint64_t eta_unix_seconds = 0;
  bool has_time_remaining = false;
  uint64_t time_remaining_seconds = 0;
  bool has_tz_offset = false;
  int16_t tz_offset_minutes = 0;
  bool has_distance_remaining = false;
  uint32_t distance_remaining_m = 0;
  bool has_distance_to_maneuver = false;
  uint32_t distance_to_maneuver_m = 0;
  bool has_lane_guidance_showing = false;
  bool lane_guidance_showing = false;
  bool has_lane_guidance_index = false;
  uint16_t lane_guidance_index = 0;
  bool has_source_supports = false;
  bool source_supports_route_guidance = false;
  bool current_maneuver_list_known = false;
  uint16_t current_maneuver_count = 0;
  uint16_t current_maneuver_list[kIap2MaxCurrentManeuvers] = {0};
};

// The decoder: feed it control messages, read back the merged route state.
// Not thread-safe by itself; FeedMessage() and the readers are expected to
// run on the same thread (the navigation app's event loop).
class RouteGuidanceModel {
 public:
  // Decodes one complete control message (a whole `0x40 0x40 …` frame).
  // On kMalformed, no part of the message is applied.
  Iap2Status FeedMessage(const uint8_t* data, size_t len);

  // Clears every stored field. Called when guidance stops.
  void Reset();

  const Iap2RouteState& route() const { return route_; }

  // Keyed lookups; nullptr when that index has not been seen.
  const Iap2Maneuver* FindManeuver(uint16_t index) const;
  const Iap2LaneGuidance* FindLaneGuidance(uint16_t index) const;

  // The maneuver index the phone currently wants shown: the first entry of
  // its current-maneuver list (0x5201 parameter 13). If the phone has sent
  // the list and it is empty, there is deliberately NO fall-through to a
  // later (prefetched) maneuver, and this returns false. Only when the
  // phone has never sent the list at all does it fall back to the lowest
  // known maneuver index, so a phone that omits the list still works.
  bool CurrentManeuverIndex(uint16_t* out) const;

  size_t maneuver_count() const { return maneuver_count_; }
  size_t lane_guidance_count() const { return lane_guidance_count_; }

 private:
  Iap2RouteState route_;
  Iap2Maneuver maneuvers_[kIap2MaxManeuvers];
  size_t maneuver_count_ = 0;
  Iap2LaneGuidance lane_guidances_[kIap2MaxLaneGuidances];
  size_t lane_guidance_count_ = 0;
};

// A flat, ready-to-apply description of what the cluster's maneuver widget
// should currently show. The bridge layer turns this into calls on the
// instrument-cluster display interface; keeping it a plain value makes the
// whole "phone maneuver -> widget" step testable without any hardware.
struct Iap2WidgetUpdate {
  bool valid = false;            // true when there is a route to show
  bool guidance_active = false;
  bool arrived = false;
  uint8_t pictogram = 0;         // instrument-cluster pictogram value
  bool has_instruction_distance = false;
  uint32_t instruction_distance_m = 0;
  bool has_distance_to_destination = false;
  uint32_t distance_to_destination_m = 0;
  bool has_eta = false;
  uint64_t eta_unix_seconds = 0;
  bool has_time_remaining = false;
  uint64_t time_remaining_seconds = 0;
  bool has_tz_offset = false;
  int16_t tz_offset_minutes = 0;
  bool has_street_name = false;
  char street_name[kIap2MaxRoadName] = {0};
  bool has_driving_side = false;
  uint8_t driving_side = 0;
  bool has_lane_guidance = false;
  const Iap2LaneGuidance* lane_guidance = nullptr;  // borrowed from the model

  // Roundabout exit number (1..19), derived from the maneuver type: the
  // phone encodes "RoundaboutExitN" as type 27 + N.
  bool has_roundabout_exit = false;
  uint8_t roundabout_exit = 0;

  // Highway exit information (0x5202 parameter 13), only sent when the head
  // unit asks for it in the 0x5200 request.
  bool has_exit_info = false;
  char exit_info[kIap2MaxRoadName] = {0};

  // The maneuver's own description (0x5202 parameter 2).
  bool has_maneuver_description = false;
  char maneuver_description[kIap2MaxRoadName] = {0};

  // Junction geometry (0x5202 parameters 10 and 11), when the phone sent it.
  bool has_junction = false;
  uint8_t junction_element_count = 0;
  int16_t junction_elements[kIap2MaxJunctionElements] = {0};
  bool has_junction_exit_angle = false;
  int16_t junction_exit_angle = 0;
};

// Maps an iAP2 ManeuverType byte (0..53) to the instrument-cluster
// pictogram the stock navigation logic uses for the same maneuver. When the
// maneuver's driving side is known it is used where the icon depends on it
// (U-turns and side-agnostic off-ramps); otherwise right-hand traffic is
// assumed, which is the majority case.
uint8_t CarPlayManeuverToPictogram(uint8_t maneuver_type, bool has_driving_side = false,
                                   uint8_t driving_side = 0);

// --- lane guidance -> instrument-cluster lane types --------------------

// The direction a lane allows, from the angle the phone gives it (0 is
// straight ahead, negative is to the left, positive to the right).
enum class Iap2LaneKind : uint8_t {
  kUnknown = 0,
  kStraight,
  kExitRight,
  kExitLeft,
  kUturnRight,
  kUturnLeft,
};

// Classifies one lane direction angle (degrees). Any significant left/right
// angle is an exit to that side; near-straight is straight; near-180 is a
// U-turn.
Iap2LaneKind ClassifyLaneAngle(int16_t degrees);

// The instrument-cluster lane type that draws `kind`, highlighted when
// `recommended`. `kUnknown` maps to 0 ("no lane guidance"). The numeric
// values are the stock widget's own lane-type enumeration; see
// docs/DESIGN_NOTES.md for how each was established.
uint8_t LaneWidgetType(Iap2LaneKind kind, bool recommended);

// Turns one lane-guidance entry into instrument-cluster lane types, left to
// right (ordered by the phone's lane position). Writes at most `capacity`
// values and returns how many. A lane whose direction cannot be classified
// becomes 0.
size_t BuildLaneTypes(const Iap2LaneGuidance& guidance, uint8_t* lane_types, size_t capacity);

// Fills *out from the model's current state. Returns false (and leaves *out
// zeroed) when there is nothing to show — no route, or a route with no
// current maneuver — so callers can simply skip the update rather than show
// a guessed maneuver.
bool BuildWidgetUpdate(const RouteGuidanceModel& model, Iap2WidgetUpdate* out);

// Builds a StartRouteGuidanceUpdates (0x5200) request that asks the phone to
// start sending the route-guidance stream for one display component: the
// component identifier plus four empty request flags. Each flag is what makes
// the phone send the matching field: report the source app's name, report
// whether the source supports route guidance, that we show exit information
// (0x5202 parameter 13), and that we want the destination time-zone offset
// (0x5201 parameter 21). This is the message the head unit sends the phone;
// the phone answers with 0x5201/0x5202/0x5204. Returns the message length in
// bytes, or 0 if the output buffer is too small (28 bytes is enough).
size_t BuildStartRouteGuidanceUpdates(uint16_t component_id, uint8_t* out, size_t capacity);

// Reassembles complete iAP2 control messages out of an arbitrary byte stream.
//
// A control message is self-delimiting (`0x40 0x40 | length | ...`), so a
// hook that receives raw bytes — whether the payloads of iAP2 link packets
// or a clean control stream — can feed them here chunk by chunk and get each
// whole message back. False `0x40 0x40` sequences are resynchronised past,
// and a message that never completes is simply held until more bytes arrive.
class Iap2ControlAssembler {
 public:
  // Called once per complete, correctly-sized control message. `msg` points
  // into the assembler's own buffer and is only valid for the call.
  using MessageCallback = void (*)(void* opaque, const uint8_t* msg, size_t len);

  static constexpr size_t kMaxMessage = 4096;

  void Reset() { used_ = 0; }
  void Feed(const uint8_t* data, size_t len, MessageCallback callback, void* opaque);

 private:
  void DropFront(size_t n);
  void Process(MessageCallback callback, void* opaque);

  uint8_t buffer_[kMaxMessage];
  size_t used_ = 0;
};

}  // namespace cluster_nav_mirror

#endif  // CLUSTER_NAV_MIRROR_IAP2_ROUTE_GUIDANCE_H_
