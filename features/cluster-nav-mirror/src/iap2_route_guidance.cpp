// iap2_route_guidance — implementation. See the header for the protocol
// framing and the safety rules. Nothing here allocates, opens a file, or
// writes to disk: it only ever touches its own in-memory model.

#include "iap2_route_guidance.h"

#include <string.h>

namespace cluster_nav_mirror {
namespace {

// --- big-endian readers -------------------------------------------------
// The iAP2 wire format is big-endian throughout.

uint16_t ReadBe16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }

uint32_t ReadBe32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

int16_t ReadBeI16(const uint8_t* p) { return (int16_t)ReadBe16(p); }

// Copies a UTF-8 string that need not be terminated, always NUL-terminating
// and truncating if it does not fit.
void CopyString(char* dst, size_t cap, const uint8_t* src, size_t len) {
  if (cap == 0) return;
  size_t n = len < (cap - 1) ? len : (cap - 1);
  if (n > 0) memcpy(dst, src, n);
  dst[n] = '\0';
}

// --- TLV iteration ------------------------------------------------------
// A parameter is `length(2) | id(2) | data`, length counting its own
// 4-byte header. Iteration stops exactly at the end of the buffer.

struct Tlv {
  uint16_t id = 0;
  const uint8_t* data = nullptr;
  size_t len = 0;
};

// Advances *off to the next parameter. Returns false on any structural
// error (fewer than 4 bytes left, or a length that underruns its header or
// overruns the buffer).
bool NextTlv(const uint8_t* buf, size_t len, size_t* off, Tlv* out) {
  if (*off > len || len - *off < 4) return false;
  size_t plen = ReadBe16(buf + *off);
  if (plen < 4) return false;
  if (plen > len - *off) return false;
  out->id = ReadBe16(buf + *off + 2);
  out->data = buf + *off + 4;
  out->len = plen - 4;
  *off += plen;
  return true;
}

// Fixed-width field readers that reject a wrong-sized value outright.
bool AsU8(const Tlv& t, uint8_t* out) {
  if (t.len != 1) return false;
  *out = t.data[0];
  return true;
}

bool AsBool(const Tlv& t, bool* out) {
  if (t.len != 1 || t.data[0] > 1) return false;
  *out = t.data[0] != 0;
  return true;
}

bool AsU16(const Tlv& t, uint16_t* out) {
  if (t.len != 2) return false;
  *out = ReadBe16(t.data);
  return true;
}

bool AsU32(const Tlv& t, uint32_t* out) {
  if (t.len != 4) return false;
  *out = ReadBe32(t.data);
  return true;
}

bool AsU64(const Tlv& t, uint64_t* out) {
  if (t.len != 8) return false;
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v = (v << 8) | t.data[i];
  *out = v;
  return true;
}

bool AsI16(const Tlv& t, int16_t* out) {
  if (t.len != 2) return false;
  *out = ReadBeI16(t.data);
  return true;
}

// --- RouteGuidanceUpdate (0x5201) --------------------------------------
// Accumulated in a local struct first, then merged only once the whole
// message parsed cleanly (all-or-nothing).

struct RouteDelta {
  bool has_state = false;
  uint8_t state = 0;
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
  bool has_current_maneuver_list = false;
  uint16_t current_maneuver_count = 0;
  uint16_t current_maneuver_list[kIap2MaxCurrentManeuvers] = {0};
};

bool ParseRouteUpdate(const uint8_t* body, size_t len, RouteDelta* d) {
  size_t off = 0;
  Tlv t;
  while (off < len) {
    if (!NextTlv(body, len, &off, &t)) return false;
    switch (t.id) {
      case rg::kState:
        if (!AsU8(t, &d->state)) return false;
        d->has_state = true;
        break;
      case rg::kManeuverState:
        if (!AsU8(t, &d->maneuver_state)) return false;
        d->has_maneuver_state = true;
        break;
      case rg::kCurrentRoadName:
        CopyString(d->current_road, sizeof(d->current_road), t.data, t.len);
        d->has_current_road = true;
        break;
      case rg::kDestinationName:
        CopyString(d->destination, sizeof(d->destination), t.data, t.len);
        d->has_destination = true;
        break;
      case rg::kEstimatedTimeOfArrival:
        if (!AsU64(t, &d->eta_unix_seconds)) return false;
        d->has_eta = true;
        break;
      case rg::kTimeRemainingToDestination:
        if (!AsU64(t, &d->time_remaining_seconds)) return false;
        d->has_time_remaining = true;
        break;
      case rg::kDestinationTimezoneOffsetMinutes:
        if (!AsI16(t, &d->tz_offset_minutes)) return false;
        d->has_tz_offset = true;
        break;
      case rg::kDistanceRemaining:
        if (!AsU32(t, &d->distance_remaining_m)) return false;
        d->has_distance_remaining = true;
        break;
      case rg::kDistanceToNextManeuver:
        if (!AsU32(t, &d->distance_to_maneuver_m)) return false;
        d->has_distance_to_maneuver = true;
        break;
      case rg::kLaneGuidanceShowing:
        if (!AsBool(t, &d->lane_guidance_showing)) return false;
        d->has_lane_guidance_showing = true;
        break;
      case rg::kLaneGuidanceIndex:
        if (!AsU16(t, &d->lane_guidance_index)) return false;
        d->has_lane_guidance_index = true;
        break;
      case rg::kSourceSupportsRouteGuidance:
        if (!AsBool(t, &d->source_supports_route_guidance)) return false;
        d->has_source_supports = true;
        break;
      case rg::kCurrentManeuverList: {
        if (t.len % 2 != 0) return false;
        size_t n = t.len / 2;
        if (n > kIap2MaxCurrentManeuvers) n = kIap2MaxCurrentManeuvers;
        d->current_maneuver_count = (uint16_t)n;
        for (size_t i = 0; i < n; ++i) {
          d->current_maneuver_list[i] = ReadBe16(t.data + i * 2);
        }
        d->has_current_maneuver_list = true;
        break;
      }
      default:
        break;  // forward-compatible: unknown ids are skipped
    }
  }
  return true;
}

// --- RouteGuidanceManeuverUpdate (0x5202) ------------------------------

bool ParseManeuverUpdate(const uint8_t* body, size_t len, Iap2Maneuver* m) {
  bool have_index = false;
  size_t off = 0;
  Tlv t;
  while (off < len) {
    if (!NextTlv(body, len, &off, &t)) return false;
    switch (t.id) {
      case rgm::kIndex:
        if (!AsU16(t, &m->index)) return false;
        have_index = true;
        break;
      case rgm::kManeuverType:
        if (!AsU8(t, &m->type)) return false;
        break;
      case rgm::kAfterManeuverRoadName:
        CopyString(m->after_road, sizeof(m->after_road), t.data, t.len);
        break;
      case rgm::kDescription:
        CopyString(m->description, sizeof(m->description), t.data, t.len);
        break;
      case rgm::kExitInfo:
        CopyString(m->exit_info, sizeof(m->exit_info), t.data, t.len);
        break;
      case rgm::kDistanceBetweenManeuver:
        if (!AsU32(t, &m->distance_between_m)) return false;
        m->has_distance_between = true;
        break;
      case rgm::kDrivingSide:
        if (!AsU8(t, &m->driving_side)) return false;
        m->has_driving_side = true;
        break;
      case rgm::kJunctionType:
        if (!AsU8(t, &m->junction_type)) return false;
        m->has_junction_type = true;
        break;
      case rgm::kJunctionElementAngle: {
        // A repeated i16 (zero or more). An odd byte count is a structural
        // error; the whole message then fails and nothing is merged.
        if ((t.len % 2) != 0) return false;
        size_t n = t.len / 2;
        m->has_junction_elements = true;
        m->junction_element_count = 0;
        for (size_t i = 0; i < n && i < kIap2MaxJunctionElements; ++i) {
          m->junction_elements[i] = ReadBeI16(t.data + i * 2);
          ++m->junction_element_count;
        }
        break;
      }
      case rgm::kJunctionElementExitAngle:
        if (!AsI16(t, &m->junction_exit_angle)) return false;
        m->has_junction_exit_angle = true;
        break;
      case rgm::kLinkedLaneGuidanceInformation:
        if (!AsU16(t, &m->linked_lane_index)) return false;
        m->has_linked_lane = true;
        break;
      default:
        break;
    }
  }
  // A maneuver with no index cannot be keyed; treat that as malformed.
  if (!have_index) return false;
  return true;
}

// --- LaneGuidanceInformation (0x5204) ----------------------------------

bool ParseLaneGroup(const uint8_t* body, size_t len, Iap2Lane* lane) {
  size_t off = 0;
  Tlv t;
  while (off < len) {
    if (!NextTlv(body, len, &off, &t)) return false;
    switch (t.id) {
      case lg::la::kPosition:
        if (!AsU16(t, &lane->position)) return false;
        break;
      case lg::la::kStatus:
        if (!AsU8(t, &lane->status)) return false;
        break;
      case lg::la::kDirection:
        if (lane->direction_count < kIap2MaxLaneDirections) {
          int16_t v;
          if (!AsI16(t, &v)) return false;
          lane->directions[lane->direction_count++] = v;
        } else {
          if (t.len != 2) return false;  // still validate width
        }
        break;
      case lg::la::kHighlightDirection:
        if (!AsI16(t, &lane->highlight)) return false;
        lane->has_highlight = true;
        break;
      default:
        break;
    }
  }
  return true;
}

bool ParseLaneGuidance(const uint8_t* body, size_t len, Iap2LaneGuidance* g) {
  bool have_index = false;
  size_t off = 0;
  Tlv t;
  while (off < len) {
    if (!NextTlv(body, len, &off, &t)) return false;
    switch (t.id) {
      case lg::kIndex:
        if (!AsU16(t, &g->index)) return false;
        have_index = true;
        break;
      case lg::kDescription:
        CopyString(g->description, sizeof(g->description), t.data, t.len);
        break;
      case lg::kLaneInformation: {
        if (g->lane_count >= kIap2MaxLanesPerGuidance) {
          // Still parse it so a structural error is caught, but drop it.
          Iap2Lane scratch;
          if (!ParseLaneGroup(t.data, t.len, &scratch)) return false;
        } else {
          Iap2Lane* lane = &g->lanes[g->lane_count];
          memset(lane, 0, sizeof(*lane));
          if (!ParseLaneGroup(t.data, t.len, lane)) return false;
          ++g->lane_count;
        }
        break;
      }
      default:
        break;
    }
  }
  if (!have_index) return false;
  return true;
}

// --- Epictogram translation --------------------------------------------
// The stock navigation logic turns each of its own maneuver kinds into one
// of a small set of instrument-cluster pictograms; these are the pictogram
// values it uses for each kind, matching the icons the cluster knows:
//   straight ahead, slight/fork left & right, full turn left & right,
//   U-turn left & right, roundabout, roundabout with a U-turn, destination.
// The iAP2 maneuver types are mapped onto that same set.

enum StockPictogram : uint8_t {
  kPictStraight = 0,
  kPictSlightLeft = 1,        // gentle / keep / fork left
  kPictSlightRight = 2,       // gentle / keep / fork right
  kPictUturnLeft = 3,
  kPictUturnRight = 4,
  kPictRoundabout = 5,
  kPictTurnLeft = 6,          // full turn left
  kPictTurnRight = 7,         // full turn right
  kPictDestination = 24,      // arrived / destination flag
  kPictRoundaboutUturn = 37,  // roundabout taken with a U-turn
};

}  // namespace

// --- public API --------------------------------------------------------

Iap2Status RouteGuidanceModel::FeedMessage(const uint8_t* data, size_t len) {
  if (data == nullptr || len < 6) return Iap2Status::kMalformed;
  if (data[0] != 0x40 || data[1] != 0x40) return Iap2Status::kMalformed;

  size_t declared = ReadBe16(data + 2);
  if (declared != len) return Iap2Status::kMalformed;

  uint16_t msgid = ReadBe16(data + 4);
  const uint8_t* body = data + 6;
  size_t body_len = len - 6;

  switch (msgid) {
    case kIap2RouteGuidanceUpdate: {
      RouteDelta d;
      if (!ParseRouteUpdate(body, body_len, &d)) return Iap2Status::kMalformed;

      // Everything below is the merge, reached only after a clean parse.
      if (d.has_state) {
        route_.state = d.state;
        // "Route present" means guidance is actually running. Loading,
        // locating and arrived mean there is no maneuver to drive the widget
        // with, so the update path treats them as nothing-to-show (arrival is
        // handled separately as the destination flag).
        route_.route_present = (d.state == kIap2RouteSet || d.state == kIap2Rerouting ||
                                d.state == kIap2Proceed);
        route_.arrived = (d.state == kIap2Arrived);
      }
      if (d.has_maneuver_state) {
        route_.maneuver_state = d.maneuver_state;
        route_.has_maneuver_state = true;
      }
      if (d.has_current_road) {
        memcpy(route_.current_road, d.current_road, sizeof(route_.current_road));
        route_.has_current_road = true;
      }
      if (d.has_destination) {
        memcpy(route_.destination, d.destination, sizeof(route_.destination));
        route_.has_destination = true;
      }
      if (d.has_eta) {
        route_.eta_unix_seconds = d.eta_unix_seconds;
        route_.has_eta = true;
      }
      if (d.has_time_remaining) {
        route_.time_remaining_seconds = d.time_remaining_seconds;
        route_.has_time_remaining = true;
      }
      if (d.has_tz_offset) {
        route_.tz_offset_minutes = d.tz_offset_minutes;
        route_.has_tz_offset = true;
      }
      if (d.has_distance_remaining) {
        route_.distance_remaining_m = d.distance_remaining_m;
        route_.has_distance_remaining = true;
      }
      if (d.has_distance_to_maneuver) {
        route_.distance_to_maneuver_m = d.distance_to_maneuver_m;
        route_.has_distance_to_maneuver = true;
      }
      if (d.has_lane_guidance_showing) {
        route_.lane_guidance_showing = d.lane_guidance_showing;
        route_.has_lane_guidance_showing = true;
      }
      if (d.has_lane_guidance_index) {
        route_.lane_guidance_index = d.lane_guidance_index;
        route_.has_lane_guidance_index = true;
      }
      if (d.has_source_supports) {
        route_.source_supports_route_guidance = d.source_supports_route_guidance;
        route_.has_source_supports = true;
      }
      if (d.has_current_maneuver_list) {
        route_.current_maneuver_count = d.current_maneuver_count;
        for (size_t i = 0; i < kIap2MaxCurrentManeuvers; ++i) {
          route_.current_maneuver_list[i] = d.current_maneuver_list[i];
        }
        route_.current_maneuver_list_known = true;
      }
      return Iap2Status::kOk;
    }

    case kIap2RouteGuidanceManeuverUpdate: {
      Iap2Maneuver m;
      if (!ParseManeuverUpdate(body, body_len, &m)) return Iap2Status::kMalformed;
      m.present = true;

      // Merge into the existing slot with this index, or add a new one.
      Iap2Maneuver* slot = nullptr;
      for (size_t i = 0; i < maneuver_count_; ++i) {
        if (maneuvers_[i].index == m.index) {
          slot = &maneuvers_[i];
          break;
        }
      }
      if (slot == nullptr) {
        if (maneuver_count_ >= kIap2MaxManeuvers) return Iap2Status::kOk;  // full: ignored
        slot = &maneuvers_[maneuver_count_++];
        memset(slot, 0, sizeof(*slot));
        slot->index = m.index;
      }
      // Keep the previous value of any field this update did not carry, but
      // always take the fields it did carry.
      slot->type = m.type;
      if (m.has_driving_side) {
        slot->driving_side = m.driving_side;
        slot->has_driving_side = true;
      }
      if (m.has_junction_type) {
        slot->junction_type = m.junction_type;
        slot->has_junction_type = true;
      }
      if (m.has_distance_between) {
        slot->distance_between_m = m.distance_between_m;
        slot->has_distance_between = true;
      }
      if (m.has_linked_lane) {
        slot->linked_lane_index = m.linked_lane_index;
        slot->has_linked_lane = true;
      }
      if (m.has_junction_elements) {
        slot->junction_element_count = m.junction_element_count;
        for (size_t i = 0; i < kIap2MaxJunctionElements; ++i) {
          slot->junction_elements[i] = m.junction_elements[i];
        }
        slot->has_junction_elements = true;
      }
      if (m.has_junction_exit_angle) {
        slot->junction_exit_angle = m.junction_exit_angle;
        slot->has_junction_exit_angle = true;
      }
      if (m.after_road[0] != '\0') memcpy(slot->after_road, m.after_road, sizeof(slot->after_road));
      if (m.description[0] != '\0') memcpy(slot->description, m.description, sizeof(slot->description));
      if (m.exit_info[0] != '\0') memcpy(slot->exit_info, m.exit_info, sizeof(slot->exit_info));
      slot->present = true;
      return Iap2Status::kOk;
    }

    case kIap2LaneGuidanceInformation: {
      Iap2LaneGuidance g;
      if (!ParseLaneGuidance(body, body_len, &g)) return Iap2Status::kMalformed;
      g.present = true;

      Iap2LaneGuidance* slot = nullptr;
      for (size_t i = 0; i < lane_guidance_count_; ++i) {
        if (lane_guidances_[i].index == g.index) {
          slot = &lane_guidances_[i];
          break;
        }
      }
      if (slot == nullptr) {
        if (lane_guidance_count_ >= kIap2MaxLaneGuidances) return Iap2Status::kOk;
        slot = &lane_guidances_[lane_guidance_count_++];
      }
      *slot = g;  // lane guidance replaces wholesale (it is a full snapshot)
      return Iap2Status::kOk;
    }

    default:
      return Iap2Status::kIgnored;
  }
}

void RouteGuidanceModel::Reset() {
  route_ = Iap2RouteState{};
  for (size_t i = 0; i < kIap2MaxManeuvers; ++i) maneuvers_[i] = Iap2Maneuver{};
  maneuver_count_ = 0;
  for (size_t i = 0; i < kIap2MaxLaneGuidances; ++i) lane_guidances_[i] = Iap2LaneGuidance{};
  lane_guidance_count_ = 0;
}

const Iap2Maneuver* RouteGuidanceModel::FindManeuver(uint16_t index) const {
  for (size_t i = 0; i < maneuver_count_; ++i) {
    if (maneuvers_[i].index == index) return &maneuvers_[i];
  }
  return nullptr;
}

const Iap2LaneGuidance* RouteGuidanceModel::FindLaneGuidance(uint16_t index) const {
  for (size_t i = 0; i < lane_guidance_count_; ++i) {
    if (lane_guidances_[i].index == index) return &lane_guidances_[i];
  }
  return nullptr;
}

bool RouteGuidanceModel::CurrentManeuverIndex(uint16_t* out) const {
  if (route_.current_maneuver_list_known) {
    // The phone has told us exactly what to show. An empty list means "show
    // nothing" — never fall through to a later, prefetched maneuver.
    if (route_.current_maneuver_count == 0) return false;
    *out = route_.current_maneuver_list[0];
    return true;
  }
  // The phone has never sent the list: fall back to the lowest known index.
  if (maneuver_count_ == 0) return false;
  uint16_t lowest = maneuvers_[0].index;
  for (size_t i = 1; i < maneuver_count_; ++i) {
    if (maneuvers_[i].index < lowest) lowest = maneuvers_[i].index;
  }
  *out = lowest;
  return true;
}

// Maps an iAP2 ManeuverType (0..53) onto the instrument-cluster pictogram
// the stock navigation logic uses for the same kind of maneuver. The full
// type table is Apple's iAP2 maneuver enumeration; the pictograms are the
// stock cluster's own set (see the header and docs/DESIGN_NOTES.md).
uint8_t CarPlayManeuverToPictogram(uint8_t maneuver_type, bool has_driving_side,
                                   uint8_t driving_side) {
  const bool left_traffic = has_driving_side && driving_side == kIap2LeftHandTraffic;
  switch (maneuver_type) {
    // Full turns.
    case 1:   // Left
    case 20:  // LeftAtEnd
      return kPictTurnLeft;
    case 2:   // Right
    case 21:  // RightAtEnd
      return kPictTurnRight;
    // Straight on / follow the road / just starting.
    case 0:   // NoTurn
    case 3:   // Straight
    case 5:   // FollowRoad
    case 11:  // StartRoute
      return kPictStraight;
    // U-turns: the icon side follows which way a U-turn goes in this traffic.
    case 4:   // UTurn
    case 18:  // StartRouteWithUTurn
    case 26:  // UTurnWhenPossible
      return left_traffic ? kPictUturnRight : kPictUturnLeft;
    // Roundabouts (including every numbered exit).
    case 6:   // EnterRoundabout
    case 7:   // ExitRoundabout
    case 19:  // UTurnAtRoundabout
      return kPictRoundabout;
    // A side-agnostic ramp: the side comes from the traffic side.
    case 8:   // OffRamp
    case 9:   // OnRamp
      return left_traffic ? kPictSlightLeft : kPictSlightRight;
    // Ferries and highway changes with no dedicated stock icon.
    case 15:  // EnterFerry
    case 16:  // ExitFerry
    case 17:  // ChangeFerry
    case 51:  // ChangeHighway
      return kPictStraight;
    // Arrival, in every form the phone can send it.
    case 10:  // ArriveEndOfNavigation
    case 12:  // Arrive
    case 24:  // ArriveLeft
    case 25:  // ArriveRight
    case 27:  // ArriveEndOfDirections
      return kPictDestination;
    // Keep / slight / gentle left and right, and their highway variants.
    case 13:  // KeepLeft
    case 22:  // OffRampLeft
    case 52:  // ChangeHighwayLeft
      return kPictSlightLeft;
    case 14:  // KeepRight
    case 23:  // OffRampRight
    case 53:  // ChangeHighwayRight
      return kPictSlightRight;
    // Sharp turns degrade to the full-turn icon; stock has no sharper one.
    case 47:  // SharpLeft
      return kPictTurnLeft;
    case 48:  // SharpRight
      return kPictTurnRight;
    case 49:  // SlightLeft
      return kPictSlightLeft;
    case 50:  // SlightRight
      return kPictSlightRight;
    default:
      if (maneuver_type >= 28 && maneuver_type <= 46) {
        return kPictRoundabout;  // RoundaboutExit(1..19)
      }
      return kPictStraight;  // anything unnamed
  }
}

// --- lane guidance -> instrument-cluster lane types --------------------

Iap2LaneKind ClassifyLaneAngle(int16_t degrees) {
  int a = degrees;
  while (a > 180) a -= 360;
  while (a <= -180) a += 360;
  const int magnitude = a < 0 ? -a : a;
  if (magnitude < 30) return Iap2LaneKind::kStraight;
  if (magnitude > 150) return a > 0 ? Iap2LaneKind::kUturnRight : Iap2LaneKind::kUturnLeft;
  return a > 0 ? Iap2LaneKind::kExitRight : Iap2LaneKind::kExitLeft;
}

// The numeric values are the stock widget's own lane-type enumeration.
// Each was established by composing the stock library's own two tables: the
// widget lane type -> CAN lane code map, and the navigation logic's lane
// direction -> CAN lane code table (whose codes are, for the lane to take,
// 6 straight / 7 left / 8 right / 9 U-turn right / 10 U-turn left, and for
// the other lanes 11 / 12 / 13 / 14 (U-turn left) / 15 (U-turn right)).
// The value 0 means "no lane guidance".
uint8_t LaneWidgetType(Iap2LaneKind kind, bool recommended) {
  switch (kind) {
    case Iap2LaneKind::kStraight:
      return recommended ? 2 : 1;
    case Iap2LaneKind::kExitLeft:
      return recommended ? 4 : 3;
    case Iap2LaneKind::kExitRight:
      return recommended ? 6 : 5;
    case Iap2LaneKind::kUturnLeft:
      return recommended ? 8 : 9;
    case Iap2LaneKind::kUturnRight:
      return recommended ? 10 : 7;
    default:
      return 0;
  }
}

size_t BuildLaneTypes(const Iap2LaneGuidance& guidance, uint8_t* lane_types, size_t capacity) {
  if (lane_types == nullptr || capacity == 0) return 0;
  const uint8_t n = guidance.lane_count;
  if (n > kIap2MaxLanesPerGuidance) return 0;
  bool used[kIap2MaxLanesPerGuidance] = {false};
  size_t written = 0;
  // The phone's lanes arrive in its own order; the widget wants them left to
  // right, so sort by the position field (small n: a selection sort).
  for (uint8_t rank = 0; rank < n && written < capacity; ++rank) {
    int best = -1;
    for (uint8_t i = 0; i < n; ++i) {
      if (used[i]) continue;
      if (best < 0 || guidance.lanes[i].position < guidance.lanes[best].position) best = i;
    }
    if (best < 0) break;
    used[best] = true;
    const Iap2Lane& lane = guidance.lanes[best];
    Iap2LaneKind kind = Iap2LaneKind::kUnknown;
    if (lane.has_highlight) {
      kind = ClassifyLaneAngle(lane.highlight);
    } else if (lane.direction_count > 0) {
      kind = ClassifyLaneAngle(lane.directions[0]);
    }
    const bool recommended = (lane.status == 2);
    lane_types[written++] = LaneWidgetType(kind, recommended);
  }
  return written;
}

bool BuildWidgetUpdate(const RouteGuidanceModel& model, Iap2WidgetUpdate* out) {
  *out = Iap2WidgetUpdate{};

  const Iap2RouteState& r = model.route();
  if (!r.route_present && !r.arrived) return false;
  // An app that reports sourceSupportsRouteGuidance=0 (for example Waze)
  // has nothing to show, even if a stale maneuver from an earlier app is
  // still stored in the model.
  if (r.has_source_supports && !r.source_supports_route_guidance) return false;

  out->guidance_active = true;
  out->arrived = r.arrived;

  // Decide what to draw. On arrival the destination flag wins even if the
  // phone still lists a maneuver. Otherwise the phone must actually name a
  // current maneuver, and must already have sent its distance (0x5201
  // parameter 10): a maneuver announced before its distance is not shown
  // (showing it here would leave the previous distance on the widget, since
  // the distance setter would not be called).
  const Iap2Maneuver* m = nullptr;
  if (r.arrived) {
    out->pictogram = kPictDestination;
  } else {
    if (!r.has_distance_to_maneuver) return false;
    uint16_t idx = 0;
    if (!model.CurrentManeuverIndex(&idx)) return false;
    m = model.FindManeuver(idx);
    if (m == nullptr) return false;
    out->pictogram = CarPlayManeuverToPictogram(m->type, m->has_driving_side, m->driving_side);
    if (m->has_driving_side) {
      out->driving_side = m->driving_side;
      out->has_driving_side = true;
    }
  }

  if (r.has_distance_to_maneuver) {
    out->instruction_distance_m = r.distance_to_maneuver_m;
    out->has_instruction_distance = true;
  }
  if (r.has_distance_remaining) {
    out->distance_to_destination_m = r.distance_remaining_m;
    out->has_distance_to_destination = true;
  }
  if (r.has_eta) {
    out->eta_unix_seconds = r.eta_unix_seconds;
    out->has_eta = true;
  }
  if (r.has_time_remaining) {
    out->time_remaining_seconds = r.time_remaining_seconds;
    out->has_time_remaining = true;
  }
  if (r.has_tz_offset) {
    out->tz_offset_minutes = r.tz_offset_minutes;
    out->has_tz_offset = true;
  }

  // Prefer the maneuver's own "after" road (the road being turned onto) for
  // the street line; fall back to the route's current road.
  if (m != nullptr && m->after_road[0] != '\0') {
    CopyString(out->street_name, sizeof(out->street_name),
               reinterpret_cast<const uint8_t*>(m->after_road), strlen(m->after_road));
    out->has_street_name = true;
  } else if (r.has_current_road && r.current_road[0] != '\0') {
    CopyString(out->street_name, sizeof(out->street_name),
               reinterpret_cast<const uint8_t*>(r.current_road), strlen(r.current_road));
    out->has_street_name = true;
  }

  if (!r.arrived && r.has_lane_guidance_index && r.lane_guidance_showing) {
    const Iap2LaneGuidance* lg = model.FindLaneGuidance(r.lane_guidance_index);
    if (lg != nullptr && lg->lane_count > 0) {
      out->lane_guidance = lg;
      out->has_lane_guidance = true;
    }
  }

  // Details of the maneuver itself that the stock widget can use.
  if (m != nullptr) {
    // RoundaboutExitN is encoded as maneuver type 27 + N.
    if (m->type >= 28 && m->type <= 46) {
      out->roundabout_exit = (uint8_t)(m->type - 27);
      out->has_roundabout_exit = true;
    }
    if (m->exit_info[0] != '\0') {
      CopyString(out->exit_info, sizeof(out->exit_info),
                 reinterpret_cast<const uint8_t*>(m->exit_info),
                 strlen(m->exit_info));
      out->has_exit_info = true;
    }
    if (m->description[0] != '\0') {
      CopyString(out->maneuver_description, sizeof(out->maneuver_description),
                 reinterpret_cast<const uint8_t*>(m->description),
                 strlen(m->description));
      out->has_maneuver_description = true;
    }
    if (m->has_junction_elements) {
      out->junction_element_count = m->junction_element_count;
      for (size_t i = 0; i < kIap2MaxJunctionElements; ++i) {
        out->junction_elements[i] = m->junction_elements[i];
      }
      out->has_junction = true;
    }
    if (m->has_junction_exit_angle) {
      out->junction_exit_angle = m->junction_exit_angle;
      out->has_junction_exit_angle = true;
    }
  }

  out->valid = true;
  return true;
}

// --- StartRouteGuidanceUpdates (0x5200) builder ------------------------
// The exact request that makes the phone begin streaming route guidance:
//   header      0x40 0x40 | length | message id
//   param 0     component identifier (u16)
//   params 1..4 empty flags, each enabling one field the phone then sends:
//               1 report the source app's name,
//               2 report whether the source supports route guidance,
//               3 that the head unit shows exit information (0x5202 p13),
//               4 that the head unit wants the destination time-zone offset
//                 (0x5201 p21) — without this flag the phone never sends it.
// This is the head unit -> phone direction; the phone answers with
// 0x5201/0x5202/0x5204, which FeedMessage() decodes.

size_t BuildStartRouteGuidanceUpdates(uint16_t component_id, uint8_t* out, size_t capacity) {
  const size_t total = 6 + 6 + 4 + 4 + 4 + 4;  // = 28 bytes
  if (out == nullptr || capacity < total) return 0;
  size_t at = 0;
  out[at++] = 0x40;
  out[at++] = 0x40;
  out[at++] = (uint8_t)(total >> 8);
  out[at++] = (uint8_t)(total & 0xff);
  out[at++] = (uint8_t)(kIap2StartRouteGuidanceUpdates >> 8);
  out[at++] = (uint8_t)(kIap2StartRouteGuidanceUpdates & 0xff);
  out[at++] = 0x00;  // param 0 length, high
  out[at++] = 0x06;  // param 0 length, low (4-byte header + 2-byte value)
  out[at++] = 0x00;  // param 0 id = component identifier
  out[at++] = 0x00;
  out[at++] = (uint8_t)(component_id >> 8);
  out[at++] = (uint8_t)(component_id & 0xff);
  for (uint8_t id = 1; id <= 4; ++id) {
    out[at++] = 0x00;
    out[at++] = 0x04;  // empty value: just the 4-byte header
    out[at++] = 0x00;
    out[at++] = id;
  }
  return at;
}

// --- control-message reassembly ----------------------------------------

void Iap2ControlAssembler::DropFront(size_t n) {
  if (n >= used_) {
    used_ = 0;
    return;
  }
  memmove(buffer_, buffer_ + n, used_ - n);
  used_ -= n;
}

void Iap2ControlAssembler::Process(MessageCallback callback, void* opaque) {
  for (;;) {
    if (used_ < 2) return;
    if (!(buffer_[0] == 0x40 && buffer_[1] == 0x40)) {
      DropFront(1);  // not a start marker: resynchronise one byte on
      continue;
    }
    if (used_ < 4) return;  // need the length field
    size_t need = ReadBe16(buffer_ + 2);
    if (need < 6 || need > kMaxMessage) {
      DropFront(1);  // impossible length: a false marker
      continue;
    }
    if (used_ < need) return;  // wait for the rest of the message
    if (callback != nullptr) callback(opaque, buffer_, need);
    DropFront(need);
  }
}

void Iap2ControlAssembler::Feed(const uint8_t* data, size_t len, MessageCallback callback,
                                void* opaque) {
  size_t at = 0;
  while (at < len) {
    size_t space = kMaxMessage - used_;
    if (space == 0) {
      DropFront(1);
      space = kMaxMessage - used_;
    }
    size_t take = (len - at) < space ? (len - at) : space;
    memcpy(buffer_ + used_, data + at, take);
    used_ += take;
    at += take;
    Process(callback, opaque);
  }
}

}  // namespace cluster_nav_mirror
