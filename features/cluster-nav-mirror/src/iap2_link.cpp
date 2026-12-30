// The iAP2 link layer. See iap2_link.h for the packet layout and why this
// exists at all.

#include "iap2_link.h"

#include <cstring>
#include <time.h>

namespace cluster_nav_mirror {

namespace {

uint16_t ReadBe16(const uint8_t *p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

void WriteBe16(uint8_t *p, uint16_t value) {
  p[0] = static_cast<uint8_t>(value >> 8);
  p[1] = static_cast<uint8_t>(value);
}

// True when the bytes sum to zero modulo 256, which is how both checksums of
// a link packet are built.
bool ChecksumZero(const uint8_t *p, size_t len) {
  unsigned sum = 0;
  for (size_t i = 0; i < len; ++i) sum += p[i];
  return (sum & 0xFFu) == 0;
}

uint8_t ChecksumByte(const uint8_t *p, size_t len) {
  unsigned sum = 0;
  for (size_t i = 0; i < len; ++i) sum += p[i];
  return static_cast<uint8_t>((0u - sum) & 0xFFu);
}

// One control message parameter, as the message walks it.
struct MessageParam {
  uint16_t id = 0;
  const uint8_t *value = nullptr;
  size_t length = 0;
};

// Walks the parameters of a control message body (the bytes after the 6-byte
// header). False as soon as a length does not fit.
bool NextParam(const uint8_t *body, size_t len, size_t *offset, MessageParam *out) {
  if (*offset + 4 > len) return false;
  const size_t total = ReadBe16(body + *offset);
  if (total < 4 || *offset + total > len) return false;
  out->id = ReadBe16(body + *offset + 2);
  out->value = body + *offset + 4;
  out->length = total - 4;
  *offset += total;
  return true;
}

// A list parameter (a packed array of u16 message ids) that already names
// `value`? A list with an odd length cannot be one, and is treated as not
// naming it — the caller then rebuilds the parameter.
bool ListContains(const uint8_t *data, size_t len, uint16_t value) {
  if ((len % 2) != 0) return false;
  for (size_t i = 0; i + 1 < len; i += 2) {
    if (ReadBe16(data + i) == value) return true;
  }
  return false;
}

// --- writing parameters into a bounded output buffer -----------------------

struct Writer {
  uint8_t *out;
  size_t capacity;
  size_t used;
  bool overflowed = false;

  bool Need(size_t n) {
    if (used + n > capacity) {
      overflowed = true;
      return false;
    }
    return true;
  }
  void Bytes(const uint8_t *p, size_t n) {
    if (!Need(n)) return;
    std::memcpy(out + used, p, n);
    used += n;
  }
  void U8(uint8_t v) {
    if (!Need(1)) return;
    out[used++] = v;
  }
  void U16(uint16_t v) {
    if (!Need(2)) return;
    WriteBe16(out + used, v);
    used += 2;
  }
  // A parameter header whose length is filled in by the caller once the
  // parameter's value is written. Returns the offset of the length field.
  size_t BeginParam(uint16_t id) {
    const size_t at = used;
    U16(0);
    U16(id);
    return at;
  }
  void EndParam(size_t at) {
    if (overflowed) return;
    const size_t total = used - at;
    if (total > 0xFFFF) {
      overflowed = true;
      return;
    }
    WriteBe16(out + at, static_cast<uint16_t>(total));
  }
};

// The message ids the accessory has to name in its identification for the
// phone to send Route Guidance: the two it sends to the phone, and the three
// it expects from it.
const uint16_t kRouteGuidanceSentIds[] = {0x5200, 0x5203};
const uint16_t kRouteGuidanceReceivedIds[] = {0x5201, 0x5202, 0x5204};

// The component declaration itself: identifier, name and the capacities.
// Only the capacities the widget actually uses are declared — a text length
// of zero would mean "not displayed", and the phone then leaves that field
// out of the guidance it sends.
void WriteRouteGuidanceComponent(Writer *w) {
  const size_t group = w->BeginParam(kIap2IdentifyRouteGuidanceComponent);
  {
    const size_t p = w->BeginParam(kIap2RgdIdentifier);
    w->U16(kIap2RouteGuidanceComponentId);
    w->EndParam(p);
  }
  {
    static const char kName[] = "NacWave Reborn";
    const size_t p = w->BeginParam(kIap2RgdName);
    w->Bytes(reinterpret_cast<const uint8_t *>(kName), sizeof(kName) - 1);
    w->EndParam(p);
  }
  {
    const size_t p = w->BeginParam(kIap2RgdMaxCurrentRoadName);
    w->U16(kIap2RgdTextLength);
    w->EndParam(p);
  }
  {
    const size_t p = w->BeginParam(kIap2RgdMaxDestinationName);
    w->U16(kIap2RgdTextLength);
    w->EndParam(p);
  }
  {
    const size_t p = w->BeginParam(kIap2RgdMaxAfterManeuverRoadName);
    w->U16(kIap2RgdTextLength);
    w->EndParam(p);
  }
  {
    const size_t p = w->BeginParam(kIap2RgdMaxManeuverDescription);
    w->U16(kIap2RgdTextLength);
    w->EndParam(p);
  }
  {
    const size_t p = w->BeginParam(kIap2RgdMaxManeuverStorage);
    w->U16(kIap2RgdManeuverCapacity);
    w->EndParam(p);
  }
  {
    const size_t p = w->BeginParam(kIap2RgdMaxLaneGuidanceDescription);
    w->U16(kIap2RgdTextLength);
    w->EndParam(p);
  }
  {
    const size_t p = w->BeginParam(kIap2RgdMaxLaneGuidanceStorage);
    w->U16(kIap2RgdLaneCapacity);
    w->EndParam(p);
  }
  w->EndParam(group);
}

// Writes a message-id list parameter, adding the ids the accessory has to
// name and keeping the ones that are already there.
void WriteMessageList(Writer *w, uint16_t id, const uint8_t *value, size_t length,
                      const uint16_t *required, size_t required_count) {
  const size_t p = w->BeginParam(id);
  if (value != nullptr && length > 0) w->Bytes(value, length);
  for (size_t i = 0; i < required_count; ++i) {
    if (ListContains(value, length, required[i])) continue;
    w->U16(required[i]);
  }
  w->EndParam(p);
}

}  // namespace

// --- the link monitor ------------------------------------------------------

void Iap2LinkMonitor::Reset() {
  used_ = 0;
  wanted_ = 0;
  control_session_known_ = false;
  control_session_ = 0;
  sequence_known_ = false;
  sequence_ = 0;
}

void Iap2LinkMonitor::Feed(const uint8_t *data, size_t len, PayloadCallback payload,
                           ResetCallback reset, void *opaque) {
  if (data == nullptr && len != 0) return;
  for (size_t i = 0; i < len; ++i) {
    const uint8_t v = data[i];
    if (used_ == 0) {
      if (v == kIap2Sof0) packet_[used_++] = v;
      continue;
    }
    if (used_ == 1) {
      if (v == kIap2Sof1) {
        packet_[used_++] = v;
      } else {
        // Not a start of packet: this byte may still be one, and a lone
        // 0xFF may be the first half of one.
        used_ = 0;
        if (v == kIap2Sof0) packet_[used_++] = v;
      }
      continue;
    }
    packet_[used_++] = v;
    if (used_ == kIap2LinkHeaderSize) {
      wanted_ = ReadBe16(packet_ + 2);
      if (wanted_ < kIap2LinkHeaderSize || wanted_ > kIap2LinkMaxPacket ||
          !ChecksumZero(packet_, kIap2LinkHeaderSize)) {
        ++bad_packets_;
        used_ = 0;
        wanted_ = 0;
        if (reset != nullptr) reset(opaque);
        // The byte that completed the bad header can itself start a packet.
        if (v == kIap2Sof0) packet_[used_++] = v;
        continue;
      }
    }
    if (wanted_ != 0 && used_ == wanted_) {
      OnPacket(payload, reset, opaque);
      used_ = 0;
      wanted_ = 0;
    }
  }
}

void Iap2LinkMonitor::OnPacket(PayloadCallback payload, ResetCallback reset, void *opaque) {
  const uint8_t *p = packet_;
  const size_t n = wanted_;
  const uint8_t control = p[4];
  const uint8_t sequence = p[5];
  const uint8_t session = p[7];

  if (n > kIap2LinkHeaderSize && !ChecksumZero(p + kIap2LinkHeaderSize, n - kIap2LinkHeaderSize)) {
    ++bad_packets_;
    if (reset != nullptr) reset(opaque);
    return;
  }
  ++packets_;

  if ((control & kIap2LinkRst) != 0) {
    ++resets_;
    control_session_known_ = false;
    control_session_ = 0;
    sequence_known_ = false;
    if (reset != nullptr) reset(opaque);
    return;
  }

  const size_t payload_len = n > kIap2LinkHeaderSize ? n - kIap2LinkHeaderSize - 1 : 0;
  const uint8_t *body = p + kIap2LinkHeaderSize;

  if ((control & kIap2LinkSyn) != 0) {
    // The link's session list: a one-byte version, nine bytes of link
    // parameters, then three bytes per session. The session whose second
    // byte is zero is the control session — the one that carries the iAP2
    // control stream.
    if (payload_len >= 10 && body[0] == 1 && ((payload_len - 10) % 3) == 0) {
      for (size_t off = 10; off + 1 < payload_len; off += 3) {
        if (body[off + 1] == 0) {
          control_session_ = body[off];
          control_session_known_ = true;
          break;
        }
      }
    }
    return;
  }

  if ((control & kIap2LinkEak) != 0) return;  // link management, no payload

  if (payload_len == 0) return;

  if (sequence_known_) {
    if (sequence == sequence_) return;  // a repeat: its payload was delivered already
    if (sequence != static_cast<uint8_t>(sequence_ + 1)) {
      ++gaps_;
      if (reset != nullptr) reset(opaque);
    }
  }
  sequence_known_ = true;
  sequence_ = sequence;

  if (!control_session_known_) {
    // Attached after the SYN packet, or the SYN was missed: adopt the
    // session whose payload opens a control message.
    if (payload_len >= 2 && body[0] == 0x40 && body[1] == 0x40) {
      control_session_ = session;
      control_session_known_ = true;
    } else {
      return;
    }
  }
  if (session != control_session_) return;

  if (payload != nullptr) payload(opaque, body, payload_len);
}

// --- the session state ------------------------------------------------------

namespace {

uint64_t MonotonicMs() {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return static_cast<uint64_t>(ts.tv_sec) * 1000u +
         static_cast<uint64_t>(ts.tv_nsec) / 1000000u;
}

}  // namespace

void Iap2SessionState::ObserveAt(const uint8_t *message, size_t len,
                                 uint64_t now_ms) {
  if (message == nullptr || len < 6) return;
  if (message[0] != 0x40 || message[1] != 0x40) return;
  if (ReadBe16(message + 2) != len) return;
  switch (ReadBe16(message + 4)) {
    case kIap2IdentificationAccepted:
      identified_ = true;
      rejected_ = false;
      identified_at_ms_ = now_ms;
      break;
    case kIap2IdentificationRejected:
      identified_ = false;
      rejected_ = true;
      break;
    case kIap2AuthenticationSucceeded:
      authenticated_ = true;
      break;
    case kIap2AuthenticationFailed:
      authenticated_ = false;
      break;
    default:
      break;
  }
}

void Iap2SessionState::Observe(const uint8_t *message, size_t len) {
  ObserveAt(message, len, MonotonicMs());
}

bool Iap2SessionState::ReadyToSubscribeAt(uint64_t now_ms) const {
  if (!identified_ || !authenticated_) return false;
  if (subscribe_delay_ms_ == 0) return true;
  if (now_ms < identified_at_ms_) return false;
  return now_ms - identified_at_ms_ >= subscribe_delay_ms_;
}

bool Iap2SessionState::ReadyToSubscribe() const {
  return ReadyToSubscribeAt(MonotonicMs());
}

// --- the outgoing direction -------------------------------------------------

bool Iap2IdentificationFindComponent(const uint8_t *message, size_t len, uint16_t *id) {
  if (message == nullptr || len < 6) return false;
  if (message[0] != 0x40 || message[1] != 0x40) return false;
  if (ReadBe16(message + 2) != len) return false;
  if (ReadBe16(message + 4) != kIap2IdentificationInformation) return false;

  const uint8_t *body = message + 6;
  const size_t body_len = len - 6;
  size_t offset = 0;
  MessageParam param;
  while (NextParam(body, body_len, &offset, &param)) {
    if (param.id != kIap2IdentifyRouteGuidanceComponent) continue;
    // Walk the component's own parameters looking for its identifier.
    size_t inner = 0;
    MessageParam sub;
    while (NextParam(param.value, param.length, &inner, &sub)) {
      if (sub.id != kIap2RgdIdentifier || sub.length < 2) continue;
      if (id != nullptr) *id = ReadBe16(sub.value);
      return true;
    }
  }
  return false;
}

size_t Iap2IdentificationAddRouteGuidance(const uint8_t *message, size_t len,
                                          uint8_t *out, size_t capacity) {
  if (message == nullptr || out == nullptr || capacity == 0) return 0;
  if (len < 6 || len > 0xFFFF) return 0;
  if (message[0] != 0x40 || message[1] != 0x40) return 0;
  if (ReadBe16(message + 2) != len) return 0;
  if (ReadBe16(message + 4) != kIap2IdentificationInformation) return 0;

  // An identification that already declares a component is left alone: the
  // caller adopts that component's identifier and subscribes with it.
  uint16_t existing = 0;
  if (Iap2IdentificationFindComponent(message, len, &existing)) return 0;

  const uint8_t *body = message + 6;
  const size_t body_len = len - 6;

  Writer w;
  w.out = out;
  w.capacity = capacity;
  w.used = 0;
  w.Bytes(message, 6);  // the 0x40 0x40 | length | message id header

  bool sent_seen = false;
  bool received_seen = false;
  size_t offset = 0;
  MessageParam param;
  while (NextParam(body, body_len, &offset, &param)) {
    if (param.id == kIap2IdentifyMessagesSent) {
      WriteMessageList(&w, param.id, param.value, param.length, kRouteGuidanceSentIds,
                       sizeof(kRouteGuidanceSentIds) / sizeof(kRouteGuidanceSentIds[0]));
      sent_seen = true;
    } else if (param.id == kIap2IdentifyMessagesReceived) {
      WriteMessageList(&w, param.id, param.value, param.length, kRouteGuidanceReceivedIds,
                       sizeof(kRouteGuidanceReceivedIds) / sizeof(kRouteGuidanceReceivedIds[0]));
      received_seen = true;
    } else {
      const size_t at = w.BeginParam(param.id);
      w.Bytes(param.value, param.length);
      w.EndParam(at);
    }
    if (w.overflowed) return 0;
  }
  if (offset != body_len) return 0;  // a parameter that does not fit: leave it alone

  // The two lists are required by the protocol; create whichever is missing.
  if (!sent_seen) {
    WriteMessageList(&w, kIap2IdentifyMessagesSent, nullptr, 0, kRouteGuidanceSentIds,
                     sizeof(kRouteGuidanceSentIds) / sizeof(kRouteGuidanceSentIds[0]));
  }
  if (!received_seen) {
    WriteMessageList(&w, kIap2IdentifyMessagesReceived, nullptr, 0, kRouteGuidanceReceivedIds,
                     sizeof(kRouteGuidanceReceivedIds) / sizeof(kRouteGuidanceReceivedIds[0]));
  }

  WriteRouteGuidanceComponent(&w);
  if (w.overflowed || w.used > 0xFFFF) return 0;

  WriteBe16(out + 2, static_cast<uint16_t>(w.used));
  return w.used;
}

size_t Iap2BuildLinkPacket(const uint8_t *message, size_t len, uint8_t control,
                           uint8_t sequence, uint8_t acknowledge, uint8_t session,
                           uint8_t *out, size_t capacity) {
  if (out == nullptr || (message == nullptr && len != 0)) return 0;
  const size_t total = kIap2LinkHeaderSize + len + 1;
  if (total > kIap2LinkMaxPacket || total > capacity) return 0;

  out[0] = kIap2Sof0;
  out[1] = kIap2Sof1;
  WriteBe16(out + 2, static_cast<uint16_t>(total));
  out[4] = control;
  out[5] = sequence;
  out[6] = acknowledge;
  out[7] = session;
  out[8] = ChecksumByte(out, 8);
  if (len > 0) std::memcpy(out + kIap2LinkHeaderSize, message, len);
  out[total - 1] = ChecksumByte(out + kIap2LinkHeaderSize, len);
  return total;
}

// --- rewriting the outgoing stream ------------------------------------------

namespace {

// Where the outgoing control stream stands between messages. Appending the
// subscription is only safe on a boundary: in the middle of a message, the
// device would read our bytes as part of that message.
bool AtBoundary(bool *in_message, size_t *remaining, bool *known, const uint8_t *data,
                size_t len) {
  if (!*known) {
    // Resynchronise: a control message starts with 0x40 0x40.
    if (len >= 2 && data[0] == 0x40 && data[1] == 0x40) *known = true;
    return false;
  }
  while (len > 0) {
    if (!*in_message) {
      if (len < 6) {
        // A partial header: the boundary can no longer be judged.
        *known = false;
        return false;
      }
      if (data[0] != 0x40 || data[1] != 0x40) {
        *known = false;
        return false;
      }
      const size_t message_len = ReadBe16(data + 2);
      if (message_len < 6) {
        *known = false;
        return false;
      }
      *in_message = true;
      *remaining = message_len;
    }
    const size_t take = *remaining < len ? *remaining : len;
    *remaining -= take;
    data += take;
    len -= take;
    if (*remaining == 0) *in_message = false;
  }
  return !*in_message && *known;
}

}  // namespace

void Iap2OutStream::Reset() {
  used_ = 0;
  ready_ = 0;
  skip_ = 0;
  declared_component_ = false;
  component_already_declared_ = false;
  declaration_settled_ = false;
  subscription_settled_ = false;
  subscribed_ = false;
  dropped_any_ = false;
  in_message_ = false;
  message_remaining_ = 0;
  boundary_known_ = true;
}

size_t Iap2OutStream::NextStart(size_t from) const {
  for (size_t i = from; i + 1 < used_; ++i) {
    if (queue_[i] == kIap2Sof0 && queue_[i + 1] == kIap2Sof1) return i;
  }
  // Nothing that could start a packet: everything but a trailing 0xFF, which
  // may yet turn out to be one, is safe to send.
  if (used_ > 0 && queue_[used_ - 1] == kIap2Sof0) return used_ - 1;
  return used_;
}

void Iap2OutStream::Feed(const uint8_t *data, size_t len, const Options &options,
                         const Iap2SessionState &session) {
  if (data == nullptr && len != 0) return;

  // Nothing left to change in this stream: hand it straight back, so a
  // session that has already been declared to and subscribed for costs
  // nothing at all from here on.
  const bool may_rewrite = (options.declare_component && !declaration_settled_) ||
                           (options.subscribe && !subscription_settled_);
  if (!may_rewrite) {
    if (used_ + len > kCapacity) {
      dropped_any_ = true;
      len = kCapacity - used_;
    }
    if (len == 0) return;
    std::memcpy(queue_ + used_, data, len);
    used_ += len;
    ready_ = used_;
    return;
  }

  // Bytes belonging to a packet we gave up on go out untouched.
  if (skip_ > 0 && len > 0) {
    size_t take = skip_ < len ? skip_ : len;
    if (used_ + take > kCapacity) take = kCapacity - used_;
    if (take == 0) {
      dropped_any_ = true;
      return;
    }
    std::memcpy(queue_ + used_, data, take);
    used_ += take;
    ready_ = used_;  // already parsed past: safe to send
    skip_ -= take;
    data += take;
    len -= take;
  }
  if (len == 0) return;

  if (used_ + len > kCapacity) {
    // The application wants to send more than we can hold. Passing it through
    // unwritten is the only safe answer; the caller keeps the stream correct.
    dropped_any_ = true;
    len = kCapacity - used_;
    if (len == 0) return;
  }
  std::memcpy(queue_ + used_, data, len);
  used_ += len;

  size_t at = ready_;
  while (at < used_) {
    if (used_ - at < kIap2LinkHeaderSize) break;
    if (queue_[at] != kIap2Sof0 || queue_[at + 1] != kIap2Sof1) {
      at = NextStart(at + 1);
      if (at + kIap2LinkHeaderSize > used_) break;
      continue;
    }
    const size_t total = ReadBe16(queue_ + at + 2);
    if (total < kIap2LinkHeaderSize || total > kIap2LinkMaxPacket) {
      at = NextStart(at + 2);
      if (at + kIap2LinkHeaderSize > used_) break;
      continue;
    }
    if (used_ - at < total) {
      // The packet is still arriving. If it has eaten the buffer, give up on
      // rewriting it and let the rest of it through untouched.
      if (used_ - at > kHighWater) {
        skip_ = total - (used_ - at);
        at = used_;
      }
      break;
    }
    at += RewritePacket(at, options, session);
  }
  ready_ = at;
}

size_t Iap2OutStream::RewritePacket(size_t at, const Options &options,
                                    const Iap2SessionState &session) {
  const size_t total = ReadBe16(queue_ + at + 2);
  uint8_t *packet = queue_ + at;
  const uint8_t control = packet[4];
  const uint8_t session_id = packet[7];

  // Only data packets of the control session carry the control stream.
  if ((control & (kIap2LinkSyn | kIap2LinkRst | kIap2LinkEak)) != 0) return total;
  if (total < kIap2LinkHeaderSize + 1) return total;
  if (!options.control_session_known || session_id != options.control_session) return total;

  const size_t payload_len = total - kIap2LinkHeaderSize - 1;
  uint8_t *payload = packet + kIap2LinkHeaderSize;
  size_t grown = 0;

  // Where the control stream stands after this payload — needed both for the
  // boundary test below and to stay in step with it.
  const bool at_boundary = AtBoundary(&in_message_, &message_remaining_, &boundary_known_, payload,
                                      payload_len);

  if (options.declare_component && !declaration_settled_) {
    uint8_t rewritten[4096];
    const size_t n =
        Iap2IdentificationAddRouteGuidance(payload, payload_len, rewritten, sizeof(rewritten));
    // A complete identification is the one packet that settles the
    // declaration: either it was added, or the message already declares a
    // component of its own — in which case the car owns that path and no
    // subscription of ours is added either.
    if (payload_len >= 6 && payload[0] == 0x40 && payload[1] == 0x40 &&
        ReadBe16(payload + 2) == payload_len &&
        ReadBe16(payload + 4) == kIap2IdentificationInformation) {
      uint16_t existing = 0;
      if (Iap2IdentificationFindComponent(payload, payload_len, &existing)) {
        component_already_declared_ = true;
        subscription_settled_ = true;
      }
      declaration_settled_ = true;
      if (n > payload_len && used_ + (n - payload_len) <= kCapacity) {
        const size_t tail = used_ - (at + total);
        std::memmove(payload + n, queue_ + at + total, tail);
        std::memcpy(payload, rewritten, n);
        grown = n - payload_len;
        declared_component_ = true;
      }
    }
  }
  if (grown == 0 && options.subscribe && !subscription_settled_ && session.ReadyToSubscribe() &&
      at_boundary && options.subscription != nullptr && options.subscription_len > 0) {
    // The subscription goes on the end of a payload that ended a message, so
    // it is itself the next message in the stream.
    const size_t n = options.subscription_len;
    if (used_ + n <= kCapacity) {
      const size_t tail = used_ - (at + total);
      std::memmove(payload + payload_len + n, queue_ + at + total, tail);
      std::memcpy(payload + payload_len, options.subscription, n);
      grown = n;
      subscribed_ = true;
      subscription_settled_ = true;
    }
  }

  const size_t new_total = total + grown;
  if (grown > 0) {
    used_ += grown;
    WriteBe16(packet + 2, static_cast<uint16_t>(new_total));
    packet[8] = ChecksumByte(packet, 8);
    packet[new_total - 1] = ChecksumByte(packet + kIap2LinkHeaderSize, new_total - kIap2LinkHeaderSize - 1);
  }
  return new_total;
}

size_t Iap2OutStream::Take(uint8_t *out, size_t max) {
  if (out == nullptr || max == 0) return 0;
  const size_t n = ready_ < max ? ready_ : max;
  if (n == 0) return 0;
  std::memcpy(out, queue_, n);
  std::memmove(queue_, queue_ + n, used_ - n);
  used_ -= n;
  ready_ -= n;
  return n;
}

}  // namespace cluster_nav_mirror
