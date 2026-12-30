// Host-side unit tests for the iAP2 Route Guidance decoder.
//
// These run on the development machine (no NAC hardware needed) and cover
// the framing, the all-or-nothing merge rule, the maneuver->pictogram
// mapping and the lane-guidance groups. Build and run with:
//
//   c++ -std=c++17 -Wall -Wextra -O2 \
//     features/cluster-nav-mirror/src/iap2_route_guidance.cpp \
//     features/cluster-nav-mirror/tests/iap2_route_guidance_test.cpp \
//     -o /tmp/iap2_rg_test && /tmp/iap2_rg_test
//
// Deliberately framework-free: a few macros and a counter keep it readable
// and dependency-free.

#include "../src/iap2_route_guidance.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace cluster_nav_mirror;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++g_checks;                                                         \
    if (!(cond)) {                                                      \
      ++g_failures;                                                     \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
    }                                                                   \
  } while (0)

#define CHECK_EQ(a, b)                                                          \
  do {                                                                          \
    ++g_checks;                                                                 \
    auto va = (a);                                                              \
    auto vb = (b);                                                              \
    if (!(va == vb)) {                                                          \
      ++g_failures;                                                             \
      std::printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__,  \
                  #a, #b, (long long)va, (long long)vb);                        \
    }                                                                           \
  } while (0)

// --- tiny iAP2 message builder -----------------------------------------

using Bytes = std::vector<uint8_t>;

static void PutU16(Bytes* b, uint16_t v) {
  b->push_back((uint8_t)(v >> 8));
  b->push_back((uint8_t)(v & 0xff));
}

// A parameter: length(2, including the 4-byte header) | id(2) | data.
static Bytes Param(uint16_t id, const Bytes& data) {
  Bytes p;
  PutU16(&p, (uint16_t)(4 + data.size()));
  PutU16(&p, id);
  p.insert(p.end(), data.begin(), data.end());
  return p;
}

static Bytes U8Param(uint16_t id, uint8_t v) { return Param(id, Bytes{v}); }
static Bytes U16Param(uint16_t id, uint16_t v) {
  Bytes d;
  PutU16(&d, v);
  return Param(id, d);
}
static Bytes U32Param(uint16_t id, uint32_t v) {
  return Param(id, Bytes{(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8),
                         (uint8_t)v});
}
static Bytes U64Param(uint16_t id, uint64_t v) {
  Bytes d(8);
  for (int i = 7; i >= 0; --i) {
    d[i] = (uint8_t)(v & 0xff);
    v >>= 8;
  }
  return Param(id, d);
}
static Bytes StrParam(uint16_t id, const char* s) {
  return Param(id, Bytes(s, s + std::strlen(s)));
}
static Bytes I16Param(uint16_t id, int16_t v) { return U16Param(id, (uint16_t)v); }

static Bytes Message(uint16_t msgid, const std::vector<Bytes>& params) {
  Bytes body;
  for (const Bytes& p : params) body.insert(body.end(), p.begin(), p.end());
  Bytes msg;
  msg.push_back(0x40);
  msg.push_back(0x40);
  PutU16(&msg, (uint16_t)(6 + body.size()));
  PutU16(&msg, msgid);
  msg.insert(msg.end(), body.begin(), body.end());
  return msg;
}

static void Append(Bytes* dst, const Bytes& more) {
  dst->insert(dst->end(), more.begin(), more.end());
}

static Iap2Status Feed(RouteGuidanceModel* m, const Bytes& msg) {
  return m->FeedMessage(msg.data(), msg.size());
}

// --- tests --------------------------------------------------------------

static void TestManeuverMapping() {
  // Full turns.
  CHECK_EQ(CarPlayManeuverToPictogram(1), 6);   // Left
  CHECK_EQ(CarPlayManeuverToPictogram(2), 7);   // Right
  CHECK_EQ(CarPlayManeuverToPictogram(20), 6);  // LeftAtEnd
  CHECK_EQ(CarPlayManeuverToPictogram(21), 7);  // RightAtEnd
  CHECK_EQ(CarPlayManeuverToPictogram(3), 0);   // Straight
  CHECK_EQ(CarPlayManeuverToPictogram(0), 0);   // NoTurn
  CHECK_EQ(CarPlayManeuverToPictogram(5), 0);   // FollowRoad
  CHECK_EQ(CarPlayManeuverToPictogram(11), 0);  // StartRoute
  // U-turns (default = right-hand traffic -> over the left).
  CHECK_EQ(CarPlayManeuverToPictogram(4), 3);   // UTurn
  CHECK_EQ(CarPlayManeuverToPictogram(18), 3);  // StartRouteWithUTurn
  CHECK_EQ(CarPlayManeuverToPictogram(26), 3);  // UTurnWhenPossible
  CHECK_EQ(CarPlayManeuverToPictogram(4, true, 1), 4);  // UTurn, left-hand traffic
  // Roundabouts and their exits.
  CHECK_EQ(CarPlayManeuverToPictogram(6), 5);   // EnterRoundabout
  CHECK_EQ(CarPlayManeuverToPictogram(7), 5);   // ExitRoundabout
  CHECK_EQ(CarPlayManeuverToPictogram(19), 5);  // UTurnAtRoundabout
  CHECK_EQ(CarPlayManeuverToPictogram(28), 5);  // RoundaboutExit(1)
  CHECK_EQ(CarPlayManeuverToPictogram(46), 5);  // RoundaboutExit(19)
  // Ramps and keeps.
  CHECK_EQ(CarPlayManeuverToPictogram(8), 2);                 // OffRamp (RHT -> right)
  CHECK_EQ(CarPlayManeuverToPictogram(8, true, 1), 1);        // OffRamp (LHT -> left)
  CHECK_EQ(CarPlayManeuverToPictogram(9), 2);                 // OnRamp (RHT -> right)
  CHECK_EQ(CarPlayManeuverToPictogram(13), 1);                // KeepLeft
  CHECK_EQ(CarPlayManeuverToPictogram(14), 2);                // KeepRight
  CHECK_EQ(CarPlayManeuverToPictogram(22), 1);                // OffRampLeft
  CHECK_EQ(CarPlayManeuverToPictogram(23), 2);                // OffRampRight
  // Arrival, in every form.
  CHECK_EQ(CarPlayManeuverToPictogram(10), 24);  // ArriveEndOfNavigation
  CHECK_EQ(CarPlayManeuverToPictogram(12), 24);  // Arrive
  CHECK_EQ(CarPlayManeuverToPictogram(24), 24);  // ArriveLeft
  CHECK_EQ(CarPlayManeuverToPictogram(25), 24);  // ArriveRight
  CHECK_EQ(CarPlayManeuverToPictogram(27), 24);  // ArriveEndOfDirections
  // Sharp / slight.
  CHECK_EQ(CarPlayManeuverToPictogram(47), 6);  // SharpLeft
  CHECK_EQ(CarPlayManeuverToPictogram(48), 7);  // SharpRight
  CHECK_EQ(CarPlayManeuverToPictogram(49), 1);  // SlightLeft
  CHECK_EQ(CarPlayManeuverToPictogram(50), 2);  // SlightRight
  CHECK_EQ(CarPlayManeuverToPictogram(52), 1);  // ChangeHighwayLeft
  CHECK_EQ(CarPlayManeuverToPictogram(53), 2);  // ChangeHighwayRight
  // Unnamed values degrade to straight, never to garbage.
  CHECK_EQ(CarPlayManeuverToPictogram(200), 0);
}

static void TestRouteUpdateMerge() {
  RouteGuidanceModel m;
  Bytes msg = Message(kIap2RouteGuidanceUpdate,
                      {U8Param(rg::kState, kIap2RouteSet),
                       StrParam(rg::kCurrentRoadName, "Rue de Rivoli"),
                       U32Param(rg::kDistanceRemaining, 12345),
                       U64Param(rg::kEstimatedTimeOfArrival, 1800000000ull),
                       U64Param(rg::kTimeRemainingToDestination, 600ull),
                       U32Param(rg::kDistanceToNextManeuver, 300)});
  CHECK(Feed(&m, msg) == Iap2Status::kOk);
  CHECK(m.route().route_present);
  CHECK(!m.route().arrived);
  CHECK(m.route().has_current_road);
  CHECK(std::strcmp(m.route().current_road, "Rue de Rivoli") == 0);
  CHECK_EQ(m.route().distance_remaining_m, 12345u);
  CHECK_EQ(m.route().distance_to_maneuver_m, 300u);
  CHECK(m.route().has_eta);
  CHECK_EQ((long long)m.route().eta_unix_seconds, 1800000000ll);
  CHECK(m.route().has_time_remaining);
  CHECK_EQ((long long)m.route().time_remaining_seconds, 600ll);
}

static void TestManeuverAndSnapshot() {
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U32Param(rg::kDistanceToNextManeuver, 150),
                          U32Param(rg::kDistanceRemaining, 9000),
                          U64Param(rg::kTimeRemainingToDestination, 480ull),
                          U16Param(rg::kCurrentManeuverList, 7)})) == Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 7), U8Param(rgm::kManeuverType, 1),
                          U8Param(rgm::kDrivingSide, kIap2RightHandTraffic),
                          StrParam(rgm::kAfterManeuverRoadName, "Main Street")})) ==
        Iap2Status::kOk);

  const Iap2Maneuver* man = m.FindManeuver(7);
  CHECK(man != nullptr);
  CHECK_EQ(man->type, 1);

  Iap2WidgetUpdate u;
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK(u.valid);
  CHECK(u.guidance_active);
  CHECK_EQ(u.pictogram, 6);  // left turn
  CHECK(u.has_instruction_distance);
  CHECK_EQ(u.instruction_distance_m, 150u);
  CHECK(u.has_distance_to_destination);
  CHECK_EQ(u.distance_to_destination_m, 9000u);
  CHECK(u.has_time_remaining);
  CHECK_EQ((long long)u.time_remaining_seconds, 480ll);
  CHECK(u.has_street_name);
  CHECK(std::strcmp(u.street_name, "Main Street") == 0);
  CHECK(u.has_driving_side);
  CHECK_EQ(u.driving_side, (uint8_t)kIap2RightHandTraffic);
}

static void TestFallbackCurrentManeuver() {
  RouteGuidanceModel m;
  // No current-maneuver list: fall back to the lowest known index.
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U32Param(rg::kDistanceToNextManeuver, 100)})) ==
        Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 9), U8Param(rgm::kManeuverType, 2)})) ==
        Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 4), U8Param(rgm::kManeuverType, 3)})) ==
        Iap2Status::kOk);
  uint16_t idx = 0;
  CHECK(m.CurrentManeuverIndex(&idx));
  CHECK_EQ(idx, 4);

  Iap2WidgetUpdate u;
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK_EQ(u.pictogram, 0);  // straight
}

static void TestArrival() {
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate, {U8Param(rg::kState, kIap2Arrived)})) ==
        Iap2Status::kOk);
  Iap2WidgetUpdate u;
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK(u.arrived);
  CHECK_EQ(u.pictogram, 24);  // destination
}

static void TestUnknownMessageIgnored() {
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(0x5203, {})) == Iap2Status::kIgnored);
  CHECK(Feed(&m, Message(0x1D01, {U8Param(1, 2)})) == Iap2Status::kIgnored);
}

static void TestMalformedFraming() {
  RouteGuidanceModel m;
  // Bad start bytes.
  CHECK(m.FeedMessage(reinterpret_cast<const uint8_t*>("\x41\x40\x00\x06\x52\x01"), 6) ==
        Iap2Status::kMalformed);
  // Declared length disagreeing with the buffer.
  Bytes ok = Message(kIap2RouteGuidanceUpdate, {U8Param(rg::kState, 1)});
  ok[3] = (uint8_t)(ok[3] + 1);  // bump the low length byte
  CHECK(m.FeedMessage(ok.data(), ok.size()) == Iap2Status::kMalformed);
  // Shorter than a header.
  CHECK(m.FeedMessage(reinterpret_cast<const uint8_t*>("\x40\x40\x00"), 3) ==
        Iap2Status::kMalformed);
  // Null pointer.
  CHECK(m.FeedMessage(nullptr, 0) == Iap2Status::kMalformed);
}

static void TestMalformedTlvIsAtomic() {
  RouteGuidanceModel m;
  // A good baseline.
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          StrParam(rg::kCurrentRoadName, "A")})) == Iap2Status::kOk);
  CHECK(std::strcmp(m.route().current_road, "A") == 0);

  // The same message, but the first TLV claims a length that overruns the
  // message. A "state=2, road=B" update must NOT partially apply.
  Bytes bad = Message(kIap2RouteGuidanceUpdate,
                      {U8Param(rg::kState, kIap2Arrived),
                       StrParam(rg::kCurrentRoadName, "B")});
  // The first parameter starts at offset 6; make its length huge.
  bad[6] = 0x7f;
  bad[7] = 0xff;
  CHECK(m.FeedMessage(bad.data(), bad.size()) == Iap2Status::kMalformed);

  // Nothing changed.
  CHECK_EQ(m.route().state, (uint8_t)kIap2RouteSet);
  CHECK(!m.route().arrived);
  CHECK(std::strcmp(m.route().current_road, "A") == 0);
}

static void TestManeuverMalformedAtomic() {
  RouteGuidanceModel m;
  CHECK_EQ(m.maneuver_count(), 0u);
  // No index parameter at all: the maneuver cannot be keyed -> malformed.
  Bytes bad = Message(kIap2RouteGuidanceManeuverUpdate, {U8Param(rgm::kManeuverType, 1)});
  CHECK(m.FeedMessage(bad.data(), bad.size()) == Iap2Status::kMalformed);
  CHECK_EQ(m.maneuver_count(), 0u);
}

static void TestWrongWidthRejected() {
  RouteGuidanceModel m;
  // RouteState is one byte; a two-byte value is a structural error.
  Bytes bad = Message(kIap2RouteGuidanceUpdate, {U16Param(rg::kState, 1)});
  CHECK(m.FeedMessage(bad.data(), bad.size()) == Iap2Status::kMalformed);
}

static void TestLaneGuidance() {
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U32Param(rg::kDistanceToNextManeuver, 120),
                          U16Param(rg::kLaneGuidanceIndex, 3),
                          U16Param(rg::kCurrentManeuverList, 1),
                          U8Param(rg::kLaneGuidanceShowing, 1)})) == Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 1), U8Param(rgm::kManeuverType, 3)})) ==
        Iap2Status::kOk);

  // Two lanes: left one allows straight-left, right one is the recommended
  // straight lane.
  Bytes lane0;
  Append(&lane0, U16Param(lg::la::kPosition, 0));
  Append(&lane0, U8Param(lg::la::kStatus, 1));
  Append(&lane0, I16Param(lg::la::kDirection, -45));
  Bytes lane1;
  Append(&lane1, U16Param(lg::la::kPosition, 1));
  Append(&lane1, U8Param(lg::la::kStatus, 2));
  Append(&lane1, I16Param(lg::la::kDirection, 0));
  Append(&lane1, I16Param(lg::la::kHighlightDirection, 0));

  Bytes msg = Message(kIap2LaneGuidanceInformation,
                      {U16Param(lg::kIndex, 3),
                       Param(lg::kLaneInformation, lane0),
                       Param(lg::kLaneInformation, lane1),
                       StrParam(lg::kDescription, "Avenue")});
  CHECK(m.FeedMessage(msg.data(), msg.size()) == Iap2Status::kOk);

  const Iap2LaneGuidance* g = m.FindLaneGuidance(3);
  CHECK(g != nullptr);
  CHECK_EQ(g->lane_count, 2);
  CHECK_EQ(g->lanes[0].position, 0);
  CHECK_EQ(g->lanes[0].status, 1);
  CHECK_EQ(g->lanes[0].direction_count, 1);
  CHECK_EQ(g->lanes[0].directions[0], -45);
  CHECK_EQ(g->lanes[1].position, 1);
  CHECK_EQ(g->lanes[1].status, 2);
  CHECK(g->lanes[1].has_highlight);
  CHECK_EQ(g->lanes[1].highlight, 0);
  CHECK(std::strcmp(g->description, "Avenue") == 0);

  Iap2WidgetUpdate u;
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK(u.has_lane_guidance);
  CHECK_EQ(u.lane_guidance->index, 3);
}

static void TestLaneGuidanceMalformedAtomic() {
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(kIap2LaneGuidanceInformation,
                         {U16Param(lg::kIndex, 1), StrParam(lg::kDescription, "x")})) ==
        Iap2Status::kOk);
  // A lane sub-group whose inner TLV overruns the group.
  Bytes lane = I16Param(lg::la::kDirection, 10);
  lane[0] = 0x7f;
  lane[1] = 0xff;
  Bytes bad = Message(kIap2LaneGuidanceInformation,
                      {U16Param(lg::kIndex, 2), Param(lg::kLaneInformation, lane)});
  CHECK(m.FeedMessage(bad.data(), bad.size()) == Iap2Status::kMalformed);
  CHECK(m.FindLaneGuidance(2) == nullptr);
  CHECK(m.FindLaneGuidance(1) != nullptr);  // untouched
}

static void TestResetAndNoRoute() {
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U32Param(rg::kDistanceToNextManeuver, 80),
                          StrParam(rg::kCurrentRoadName, "X"),
                          U16Param(rg::kCurrentManeuverList, 1)})) == Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 1), U8Param(rgm::kManeuverType, 3)})) ==
        Iap2Status::kOk);
  Iap2WidgetUpdate u;
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK(u.valid);
  CHECK(u.has_street_name);
  CHECK(std::strcmp(u.street_name, "X") == 0);

  m.Reset();
  CHECK(!m.route().route_present);
  CHECK(!BuildWidgetUpdate(m, &u));
  CHECK(!u.valid);

  // A message that reports no route also yields no widget update.
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate, {U8Param(rg::kState, kIap2NoRoute)})) ==
        Iap2Status::kOk);
  CHECK(!BuildWidgetUpdate(m, &u));
}

static void TestCurrentManeuverListIsAuthoritative() {
  RouteGuidanceModel m;
  // Route active, two maneuvers known, but the phone's list is empty:
  // nothing should be shown (never fall through to a prefetched maneuver).
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U32Param(rg::kDistanceToNextManeuver, 90),
                          U16Param(rg::kCurrentManeuverList, 0)})) == Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 1), U8Param(rgm::kManeuverType, 1)})) ==
        Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 2), U8Param(rgm::kManeuverType, 2)})) ==
        Iap2Status::kOk);
  Iap2WidgetUpdate u;
  CHECK(!BuildWidgetUpdate(m, &u));
  CHECK(!u.valid);

  // The list names an index we do not have yet: still nothing.
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U16Param(rg::kCurrentManeuverList, 99)})) == Iap2Status::kOk);
  CHECK(!BuildWidgetUpdate(m, &u));

  // Once that maneuver arrives, it shows.
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 99), U8Param(rgm::kManeuverType, 2)})) ==
        Iap2Status::kOk);
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK_EQ(u.pictogram, 7);  // right turn
}

static void TestTimezoneOffset() {
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U32Param(rg::kDistanceToNextManeuver, 75),
                          U64Param(rg::kEstimatedTimeOfArrival, 1800000000ull),
                          I16Param(rg::kDestinationTimezoneOffsetMinutes, 120),
                          U16Param(rg::kCurrentManeuverList, 1)})) == Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 1), U8Param(rgm::kManeuverType, 3)})) ==
        Iap2Status::kOk);
  CHECK(m.route().has_tz_offset);
  CHECK_EQ(m.route().tz_offset_minutes, 120);

  Iap2WidgetUpdate u;
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK(u.has_eta);
  CHECK(u.has_tz_offset);
  CHECK_EQ(u.tz_offset_minutes, 120);
}

static void TestStartRouteGuidanceBuilder() {
  uint8_t buf[32];
  size_t n = BuildStartRouteGuidanceUpdates(0x0010, buf, sizeof(buf));
  CHECK_EQ(n, 28u);
  // Byte-for-byte the request: the component id, then the four empty request
  // flags (source name, supports route guidance, exit info, time-zone offset).
  static const uint8_t expected[] = {0x40, 0x40, 0x00, 0x1C, 0x52, 0x00, 0x00, 0x06,
                                     0x00, 0x00, 0x00, 0x10, 0x00, 0x04, 0x00, 0x01,
                                     0x00, 0x04, 0x00, 0x02, 0x00, 0x04, 0x00, 0x03,
                                     0x00, 0x04, 0x00, 0x04};
  CHECK(n == sizeof(expected));
  CHECK(std::memcmp(buf, expected, sizeof(expected)) == 0);
  // Too small a buffer is refused, not truncated.
  CHECK_EQ(BuildStartRouteGuidanceUpdates(0x0010, buf, 27), 0u);
  CHECK_EQ(BuildStartRouteGuidanceUpdates(0x0010, buf, 10), 0u);
  // The builder's own output parses back as a well-framed message.
  RouteGuidanceModel m;
  CHECK(m.FeedMessage(buf, n) == Iap2Status::kIgnored);  // 0x5200 is not decoded, but framed
}

static void TestManeuverDetails() {
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U32Param(rg::kDistanceToNextManeuver, 180),
                          U16Param(rg::kCurrentManeuverList, 2)})) == Iap2Status::kOk);

  // Roundabout exit 3 (maneuver type 30) with junction geometry: one repeated
  // angle parameter (entry 180, road 90) and one exit angle, plus the exit
  // number string and the maneuver's description.
  Bytes angles;
  PutU16(&angles, 180);
  PutU16(&angles, 90);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 2),
                          U8Param(rgm::kManeuverType, 30),
                          StrParam(rgm::kExitInfo, "12"),
                          StrParam(rgm::kDescription, "Exit 3"),
                          Param(rgm::kJunctionElementAngle, angles),
                          I16Param(rgm::kJunctionElementExitAngle, -45)})) ==
        Iap2Status::kOk);

  const Iap2Maneuver* man = m.FindManeuver(2);
  CHECK(man != nullptr);
  CHECK(man->has_junction_elements);
  CHECK_EQ(man->junction_element_count, 2);
  CHECK_EQ(man->junction_elements[0], 180);
  CHECK_EQ(man->junction_elements[1], 90);
  CHECK(man->has_junction_exit_angle);
  CHECK_EQ(man->junction_exit_angle, -45);

  Iap2WidgetUpdate u;
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK_EQ(u.pictogram, 5);  // roundabout
  CHECK(u.has_roundabout_exit);
  CHECK_EQ(u.roundabout_exit, 3);
  CHECK(u.has_exit_info);
  CHECK(std::strcmp(u.exit_info, "12") == 0);
  CHECK(u.has_maneuver_description);
  CHECK(std::strcmp(u.maneuver_description, "Exit 3") == 0);
  CHECK(u.has_junction);
  CHECK_EQ(u.junction_element_count, 2);
  CHECK_EQ(u.junction_elements[1], 90);
  CHECK(u.has_junction_exit_angle);
  CHECK_EQ(u.junction_exit_angle, -45);

  // A maneuver that is not a roundabout exit carries no exit number.
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 3), U8Param(rgm::kManeuverType, 1)})) ==
        Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U32Param(rg::kDistanceToNextManeuver, 60),
                          U16Param(rg::kCurrentManeuverList, 3)})) == Iap2Status::kOk);
  Iap2WidgetUpdate u2;
  CHECK(BuildWidgetUpdate(m, &u2));
  CHECK(!u2.has_roundabout_exit);
  CHECK(!u2.has_junction);

  // An odd-length junction-angle array is a structural error, so nothing of
  // that message is merged.
  RouteGuidanceModel m2;
  CHECK(Feed(&m2, Message(kIap2RouteGuidanceUpdate, {U8Param(rg::kState, kIap2RouteSet)})) ==
        Iap2Status::kOk);
  CHECK(Feed(&m2, Message(kIap2RouteGuidanceManeuverUpdate,
                          {U16Param(rgm::kIndex, 1), U8Param(rgm::kManeuverType, 1),
                           Param(rgm::kJunctionElementAngle, Bytes{0x00, 0x01, 0x02})})) ==
        Iap2Status::kMalformed);
  CHECK(m2.FindManeuver(1) == nullptr);

  // The maneuver-state enumeration includes Initial.
  CHECK_EQ((int)kIap2ManeuverInitial, 1);
}

static void TestMissingDistanceAndUnsupportedSource() {
  // A maneuver announced before its distance is not shown.
  RouteGuidanceModel m;
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kState, kIap2RouteSet),
                          U16Param(rg::kCurrentManeuverList, 1)})) == Iap2Status::kOk);
  CHECK(Feed(&m, Message(kIap2RouteGuidanceManeuverUpdate,
                         {U16Param(rgm::kIndex, 1), U8Param(rgm::kManeuverType, 1)})) ==
        Iap2Status::kOk);
  Iap2WidgetUpdate u;
  CHECK(!BuildWidgetUpdate(m, &u));
  CHECK(!u.valid);

  // Once the distance arrives the same maneuver is shown.
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U32Param(rg::kDistanceToNextManeuver, 250)})) == Iap2Status::kOk);
  CHECK(BuildWidgetUpdate(m, &u));
  CHECK(u.has_instruction_distance);
  CHECK_EQ(u.instruction_distance_m, 250u);

  // An app that reports it gives no route guidance shows nothing, even with
  // a maneuver already stored from a previous app.
  CHECK(Feed(&m, Message(kIap2RouteGuidanceUpdate,
                         {U8Param(rg::kSourceSupportsRouteGuidance, 0)})) == Iap2Status::kOk);
  CHECK(!BuildWidgetUpdate(m, &u));
  CHECK(!u.valid);
}

// --- control-message reassembly ----------------------------------------

struct Collect {
  Bytes messages[8];
  size_t count = 0;
};

static void CollectMessage(void* opaque, const uint8_t* msg, size_t len) {
  Collect* c = static_cast<Collect*>(opaque);
  if (c->count < 8) c->messages[c->count++] = Bytes(msg, msg + len);
}

static void TestAssembler() {
  Bytes a = Message(kIap2RouteGuidanceUpdate, {U8Param(rg::kState, kIap2RouteSet)});
  Bytes b = Message(kIap2RouteGuidanceManeuverUpdate,
                    {U16Param(rgm::kIndex, 1), U8Param(rgm::kManeuverType, 2)});

  // Both messages in one chunk.
  Collect c;
  Iap2ControlAssembler asm_;
  asm_.Feed(a.data(), a.size(), CollectMessage, &c);
  asm_.Feed(b.data(), b.size(), CollectMessage, &c);
  CHECK_EQ(c.count, 2u);
  CHECK(c.messages[0] == a);
  CHECK(c.messages[1] == b);

  // The same, delivered one byte at a time, with garbage and a false
  // start marker in front.
  Collect c2;
  Iap2ControlAssembler asm2;
  Bytes stream;
  stream.push_back(0x00);
  stream.push_back(0x40);  // lone 0x40: not a start marker
  stream.push_back(0x11);
  stream.insert(stream.end(), a.begin(), a.end());
  stream.push_back(0x40);  // false marker with a nonsense length
  stream.push_back(0x40);
  stream.push_back(0x00);
  stream.push_back(0x02);
  stream.insert(stream.end(), b.begin(), b.end());
  for (uint8_t byte : stream) {
    asm2.Feed(&byte, 1, CollectMessage, &c2);
  }
  CHECK_EQ(c2.count, 2u);
  CHECK(c2.messages[0] == a);
  CHECK(c2.messages[1] == b);
}


// --- lane guidance -> cluster lane types -------------------------------

static void TestLaneClassification() {
  CHECK(ClassifyLaneAngle(0) == Iap2LaneKind::kStraight);
  CHECK(ClassifyLaneAngle(15) == Iap2LaneKind::kStraight);
  CHECK(ClassifyLaneAngle(-15) == Iap2LaneKind::kStraight);
  CHECK(ClassifyLaneAngle(45) == Iap2LaneKind::kExitRight);
  CHECK(ClassifyLaneAngle(-45) == Iap2LaneKind::kExitLeft);
  CHECK(ClassifyLaneAngle(90) == Iap2LaneKind::kExitRight);
  CHECK(ClassifyLaneAngle(-90) == Iap2LaneKind::kExitLeft);
  CHECK(ClassifyLaneAngle(170) == Iap2LaneKind::kUturnRight);
  CHECK(ClassifyLaneAngle(-170) == Iap2LaneKind::kUturnLeft);
  CHECK(ClassifyLaneAngle(180) == Iap2LaneKind::kUturnRight);
  CHECK(ClassifyLaneAngle(190) == Iap2LaneKind::kUturnLeft);  // wraps to -170

  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kStraight, false), 1);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kStraight, true), 2);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kExitLeft, false), 3);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kExitLeft, true), 4);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kExitRight, false), 5);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kExitRight, true), 6);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kUturnRight, false), 7);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kUturnLeft, true), 8);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kUturnLeft, false), 9);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kUturnRight, true), 10);
  CHECK_EQ(LaneWidgetType(Iap2LaneKind::kUnknown, false), 0);
}

static void TestBuildLaneTypes() {
  RouteGuidanceModel m;
  // Three lanes, sent out of order (2,0,1); the recommended one (status 2)
  // is the right lane. Directions: left, straight, right.
  auto lane = [](uint16_t pos, uint8_t status, int16_t dir) {
    Bytes b;
    Append(&b, U16Param(lg::la::kPosition, pos));
    Append(&b, U8Param(lg::la::kStatus, status));
    Append(&b, I16Param(lg::la::kDirection, dir));
    return Param(lg::kLaneInformation, b);
  };
  Bytes msg = Message(kIap2LaneGuidanceInformation,
                      {U16Param(lg::kIndex, 1),
                       lane(2, 2, 90),    // rightmost, recommended
                       lane(0, 1, -90),   // leftmost
                       lane(1, 1, 0)});   // middle
  CHECK(m.FeedMessage(msg.data(), msg.size()) == Iap2Status::kOk);
  const Iap2LaneGuidance* g = m.FindLaneGuidance(1);
  CHECK(g != nullptr);

  uint8_t types[8] = {0};
  size_t n = BuildLaneTypes(*g, types, 8);
  CHECK_EQ(n, 3u);
  CHECK_EQ(types[0], 3);   // exit left, not recommended
  CHECK_EQ(types[1], 1);   // straight, not recommended
  CHECK_EQ(types[2], 6);   // exit right, recommended

  // Capacity is respected.
  CHECK_EQ(BuildLaneTypes(*g, types, 2), 2u);
  CHECK_EQ(BuildLaneTypes(*g, nullptr, 8), 0u);
}


int main() {
  TestManeuverMapping();
  TestRouteUpdateMerge();
  TestManeuverAndSnapshot();
  TestFallbackCurrentManeuver();
  TestArrival();
  TestUnknownMessageIgnored();
  TestMalformedFraming();
  TestMalformedTlvIsAtomic();
  TestManeuverMalformedAtomic();
  TestWrongWidthRejected();
  TestLaneGuidance();
  TestLaneGuidanceMalformedAtomic();
  TestResetAndNoRoute();
  TestCurrentManeuverListIsAuthoritative();
  TestTimezoneOffset();
  TestMissingDistanceAndUnsupportedSource();
  TestStartRouteGuidanceBuilder();
  TestManeuverDetails();
  TestAssembler();
  TestLaneClassification();
  TestBuildLaneTypes();

  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
