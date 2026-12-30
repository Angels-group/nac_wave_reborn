// Host-side unit tests for the iAP2 link layer (src/iap2_link.*).
//
// They run on the development machine and cover the packet framing, both
// checksums, the control session's discovery, the sequence handling, the
// session state the subscription waits for, the identification rewrite and
// the outgoing packet builder. Build and run with:
//
//   c++ -std=c++17 -Wall -Wextra -O2 \
//     features/cluster-nav-mirror/src/iap2_link.cpp \
//     features/cluster-nav-mirror/tests/iap2_link_test.cpp \
//     -o /tmp/iap2_link_test && /tmp/iap2_link_test
//
// Deliberately framework-free, like the Route Guidance tests.

#include "../src/iap2_link.h"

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
    const long long va = (long long)(a);                                        \
    const long long vb = (long long)(b);                                        \
    if (va != vb) {                                                             \
      ++g_failures;                                                             \
      std::printf("FAIL %s:%d: %s == %s (%lld != %lld)\n", __FILE__, __LINE__,  \
                  #a, #b, va, vb);                                              \
    }                                                                           \
  } while (0)

using Bytes = std::vector<uint8_t>;

static void PutU16(Bytes* b, uint16_t v) {
  b->push_back((uint8_t)(v >> 8));
  b->push_back((uint8_t)v);
}

// One control-message parameter: length | id | value.
static Bytes Param(uint16_t id, const Bytes& value) {
  Bytes b;
  PutU16(&b, (uint16_t)(value.size() + 4));
  PutU16(&b, id);
  b.insert(b.end(), value.begin(), value.end());
  return b;
}

static Bytes U16Param(uint16_t id, uint16_t value) {
  Bytes v;
  PutU16(&v, value);
  return Param(id, v);
}

static Bytes StrParam(uint16_t id, const char* text) {
  Bytes v(text, text + std::strlen(text));
  return Param(id, v);
}

// One complete iAP2 control message.
static Bytes Message(uint16_t message_id, const std::vector<Bytes>& params) {
  Bytes body;
  for (const Bytes& p : params) body.insert(body.end(), p.begin(), p.end());
  Bytes m;
  m.push_back(0x40);
  m.push_back(0x40);
  PutU16(&m, (uint16_t)(body.size() + 6));
  PutU16(&m, message_id);
  m.insert(m.end(), body.begin(), body.end());
  return m;
}

// --- what the monitor hands up ---------------------------------------------

struct Collected {
  Bytes payload;
  int resets = 0;
};

static void OnPayload(void* opaque, const uint8_t* data, size_t len) {
  Collected* c = static_cast<Collected*>(opaque);
  c->payload.insert(c->payload.end(), data, data + len);
}

static void OnReset(void* opaque) { static_cast<Collected*>(opaque)->resets++; }

// One link packet carrying `payload`, with valid checksums (through the
// production builder, so the test also covers it).
static Bytes Packet(uint8_t control, uint8_t sequence, uint8_t session,
                    const Bytes& payload) {
  Bytes out(9 + payload.size() + 1);
  const size_t n = Iap2BuildLinkPacket(payload.empty() ? nullptr : payload.data(),
                                       payload.size(), control, sequence, 0, session,
                                       out.data(), out.size());
  out.resize(n);
  return out;
}

// The SYN packet that names the link's sessions: one byte of version, nine
// bytes of link parameters, then three bytes per session. A session whose
// second byte is zero is the control session.
static Bytes SynPacket(uint8_t control_session, uint8_t data_session) {
  Bytes payload;
  payload.push_back(1);
  for (int i = 0; i < 9; ++i) payload.push_back(0);
  payload.push_back(data_session);
  payload.push_back(1);
  payload.push_back(0);
  payload.push_back(control_session);
  payload.push_back(0);
  payload.push_back(0);
  return Packet(kIap2LinkSyn, 0, 0, payload);
}

static Bytes WithJunk(const Bytes& packet, const char* junk) {
  Bytes out(junk, junk + std::strlen(junk));
  out.insert(out.end(), packet.begin(), packet.end());
  return out;
}

// --- the tests -------------------------------------------------------------

static void TestPacketAndPayload() {
  const Bytes message = Message(0x5201, {U16Param(1, 1)});
  const Bytes packet = Packet(0x00, 7, 3, message);

  Iap2LinkMonitor monitor;
  Collected c;
  // A SYN packet first, so the control session is known deterministically.
  const Bytes syn = SynPacket(3, 9);
  monitor.Feed(syn.data(), syn.size(), OnPayload, OnReset, &c);
  CHECK(monitor.control_session_known());
  CHECK_EQ(monitor.control_session(), 3);
  CHECK(c.payload.empty());

  monitor.Feed(packet.data(), packet.size(), OnPayload, OnReset, &c);
  CHECK_EQ(c.payload.size(), message.size());
  CHECK(std::memcmp(c.payload.data(), message.data(), message.size()) == 0);
  CHECK_EQ(monitor.packets(), 2u);
  CHECK_EQ(monitor.bad_packets(), 0u);
  CHECK_EQ(c.resets, 0);

  // Byte by byte, the same stream yields the same payload: the framing does
  // not depend on where the transfer boundaries fall.
  Iap2LinkMonitor split;
  Collected c2;
  const Bytes stream = WithJunk(syn, "noise");
  for (uint8_t byte : stream) split.Feed(&byte, 1, OnPayload, OnReset, &c2);
  for (uint8_t byte : packet) split.Feed(&byte, 1, OnPayload, OnReset, &c2);
  CHECK_EQ(c2.payload.size(), message.size());
  CHECK(std::memcmp(c2.payload.data(), message.data(), message.size()) == 0);
}

static void TestControlSessionFilter() {
  Iap2LinkMonitor monitor;
  Collected c;
  const Bytes syn = SynPacket(3, 9);
  monitor.Feed(syn.data(), syn.size(), OnPayload, OnReset, &c);
  CHECK_EQ(monitor.control_session(), 3);

  // Another session's payload is not the control stream and is skipped.
  const Bytes other = Packet(0x00, 0, 9, Bytes{1, 2, 3, 4});
  monitor.Feed(other.data(), other.size(), OnPayload, OnReset, &c);
  CHECK(c.payload.empty());

  // The control session's payload comes through.
  const Bytes mine = Packet(0x00, 1, 3, Bytes{0x40, 0x40, 0, 6, 0x1d, 0x02});
  monitor.Feed(mine.data(), mine.size(), OnPayload, OnReset, &c);
  CHECK_EQ(c.payload.size(), 6u);
}

static void TestControlSessionFallback() {
  // No SYN packet (attached late): the session that opens a control message
  // is adopted.
  Iap2LinkMonitor monitor;
  Collected c;
  const Bytes mine = Packet(0x00, 0, 5, Bytes{0x40, 0x40, 0, 6, 0x1d, 0x02});
  monitor.Feed(mine.data(), mine.size(), OnPayload, OnReset, &c);
  CHECK(monitor.control_session_known());
  CHECK_EQ(monitor.control_session(), 5);
  CHECK_EQ(c.payload.size(), 6u);
}

static void TestBadPacketIsDropped() {
  Iap2LinkMonitor monitor;
  Collected c;
  const Bytes syn = SynPacket(3, 9);
  monitor.Feed(syn.data(), syn.size(), OnPayload, OnReset, &c);

  // Break the header checksum: the packet is refused and the scanner
  // resynchronises on what follows.
  Bytes packet = Packet(0x00, 1, 3, Bytes{0x40, 0x40, 0, 6, 0x1d, 0x02});
  packet[5] ^= 0xFF;  // the sequence byte, covered by the header checksum
  monitor.Feed(packet.data(), packet.size(), OnPayload, OnReset, &c);
  CHECK(c.payload.empty());
  CHECK_EQ(monitor.bad_packets(), 1u);
  CHECK_EQ(c.resets, 1);

  // The same for a broken payload checksum: the packet is whole, but what it
  // carries cannot be trusted.
  Bytes payload_bad = Packet(0x00, 2, 3, Bytes{0x40, 0x40, 0, 6, 0x1d, 0x02});
  payload_bad.back() ^= 0xFF;
  monitor.Feed(payload_bad.data(), payload_bad.size(), OnPayload, OnReset, &c);
  CHECK(c.payload.empty());
  CHECK_EQ(monitor.bad_packets(), 2u);
  CHECK_EQ(c.resets, 2);

  // The next good packet still gets through: the scanner resynchronised.
  const Bytes good = Packet(0x00, 1, 3, Bytes{0x40, 0x40, 0, 6, 0x1d, 0x02});
  monitor.Feed(good.data(), good.size(), OnPayload, OnReset, &c);
  CHECK_EQ(c.payload.size(), 6u);
}

static void TestSequenceHandling() {
  Iap2LinkMonitor monitor;
  Collected c;
  const Bytes syn = SynPacket(3, 9);
  monitor.Feed(syn.data(), syn.size(), OnPayload, OnReset, &c);

  const Bytes one = Packet(0x00, 10, 3, Bytes{0x40, 0x40, 0, 6, 0x52, 0x01});
  const Bytes two = Packet(0x00, 11, 3, Bytes{0x40, 0x40, 0, 6, 0x52, 0x02});
  monitor.Feed(one.data(), one.size(), OnPayload, OnReset, &c);
  CHECK_EQ(c.payload.size(), 6u);
  CHECK_EQ(c.resets, 0);

  // A repeat of the same sequence is not delivered twice.
  monitor.Feed(one.data(), one.size(), OnPayload, OnReset, &c);
  CHECK_EQ(c.payload.size(), 6u);

  // A gap means the message in flight lost bytes: the assembler is told, but
  // the packet that arrives is itself whole and its payload is still good.
  const Bytes four = Packet(0x00, 13, 3, Bytes{0x40, 0x40, 0, 6, 0x52, 0x04});
  monitor.Feed(four.data(), four.size(), OnPayload, OnReset, &c);
  CHECK_EQ(monitor.gaps(), 1u);
  CHECK_EQ(c.resets, 1);
  CHECK_EQ(c.payload.size(), 12u);

  // In order again: no further gap, and the payload keeps arriving.
  const Bytes five = Packet(0x00, 14, 3, Bytes{0x40, 0x40, 0, 6, 0x52, 0x05});
  monitor.Feed(five.data(), five.size(), OnPayload, OnReset, &c);
  CHECK_EQ(monitor.gaps(), 1u);
  CHECK_EQ(c.payload.size(), 18u);
  (void)two;
}

static void TestResetPacket() {
  Iap2LinkMonitor monitor;
  Collected c;
  const Bytes syn = SynPacket(3, 9);
  monitor.Feed(syn.data(), syn.size(), OnPayload, OnReset, &c);
  CHECK(monitor.control_session_known());

  const Bytes rst = Packet(kIap2LinkRst, 0, 0, Bytes{});
  monitor.Feed(rst.data(), rst.size(), OnPayload, OnReset, &c);
  CHECK(!monitor.control_session_known());
  CHECK_EQ(c.resets, 1);
  CHECK_EQ(monitor.resets(), 1u);
}

static void TestSessionState() {
  Iap2SessionState s;
  CHECK(!s.ReadyToSubscribe());

  const Bytes accepted = Message(kIap2IdentificationAccepted, {});
  s.Observe(accepted.data(), accepted.size());
  CHECK(s.identified());
  CHECK(!s.ReadyToSubscribe());  // authentication is still outstanding

  const Bytes auth_ok = Message(kIap2AuthenticationSucceeded, {});
  s.Observe(auth_ok.data(), auth_ok.size());
  CHECK(s.ReadyToSubscribe());

  // A rejection takes the readiness back.
  const Bytes rejected = Message(kIap2IdentificationRejected, {});
  s.Observe(rejected.data(), rejected.size());
  CHECK(s.rejected());
  CHECK(!s.identified());
  CHECK(!s.ReadyToSubscribe());

  // Messages that are not part of the decision change nothing.
  s.Reset();
  const Bytes guidance = Message(0x5201, {U16Param(1, 1)});
  s.Observe(guidance.data(), guidance.size());
  CHECK(!s.ReadyToSubscribe());
  CHECK(!s.rejected());

  // A truncated or misframed message is ignored, not believed.
  s.Observe(accepted.data(), 4);
  CHECK(!s.identified());

  // An optional delay after IdentificationAccepted can hold the subscription
  // back; the tap leaves it configurable.
  s.Reset();
  s.SetSubscribeDelayMs(8000);
  s.ObserveAt(accepted.data(), accepted.size(), 1000);
  s.ObserveAt(auth_ok.data(), auth_ok.size(), 2000);
  CHECK(!s.ReadyToSubscribeAt(8999));
  CHECK(s.ReadyToSubscribeAt(9000));
  s.Reset();
  CHECK_EQ(s.subscribe_delay_ms(), 0u);  // Reset also restores the default delay
}

static void TestIdentificationRewrite() {
  // A stock-looking identification: identity fields, message lists that do
  // not mention Route Guidance, and nothing else.
  Bytes sent;
  PutU16(&sent, 0x5000);
  Bytes received;
  PutU16(&received, 0x5000);
  PutU16(&received, 0x5001);
  const Bytes original =
      Message(kIap2IdentificationInformation,
              {StrParam(0, "NacWave"), StrParam(1, "NAC Wave 2"), StrParam(2, "Continental"),
               Param(kIap2IdentifyMessagesSent, sent), Param(kIap2IdentifyMessagesReceived, received),
               U16Param(8, 0), U16Param(9, 500)});

  // Nothing declares a component yet.
  uint16_t found = 0;
  CHECK(!Iap2IdentificationFindComponent(original.data(), original.size(), &found));

  Bytes out(4096);
  const size_t written = Iap2IdentificationAddRouteGuidance(
      original.data(), original.size(), out.data(), out.size());
  CHECK(written > original.size());
  out.resize(written);

  // The result is a well-formed identification of the same message id.
  CHECK_EQ(out[0], 0x40);
  CHECK_EQ(out[1], 0x40);
  CHECK_EQ((out[2] << 8) | out[3], (int)written);
  CHECK_EQ((out[4] << 8) | out[5], kIap2IdentificationInformation);

  // It now declares the component, with the identifier we subscribe with.
  CHECK(Iap2IdentificationFindComponent(out.data(), out.size(), &found));
  CHECK_EQ(found, kIap2RouteGuidanceComponentId);

  // Walk the rewritten message: the message lists name the Route Guidance
  // ids, the original ids are still there, and the capacities are declared.
  bool saw_sent = false;
  bool saw_received = false;
  bool saw_component = false;
  bool kept_original_id = false;
  size_t offset = 6;
  while (offset + 4 <= out.size()) {
    const size_t total = (out[offset] << 8) | out[offset + 1];
    const uint16_t id = (out[offset + 2] << 8) | out[offset + 3];
    CHECK(total >= 4);
    CHECK(offset + total <= out.size());
    const uint8_t* value = out.data() + offset + 4;
    const size_t length = total - 4;
    if (id == kIap2IdentifyMessagesSent) {
      saw_sent = true;
      Bytes list(value, value + length);
      CHECK_EQ(list.size() % 2, 0u);
      bool has_5200 = false;
      bool has_5203 = false;
      bool has_5000 = false;
      for (size_t i = 0; i + 1 < list.size(); i += 2) {
        const uint16_t v = (uint16_t)((list[i] << 8) | list[i + 1]);
        if (v == 0x5200) has_5200 = true;
        if (v == 0x5203) has_5203 = true;
        if (v == 0x5000) has_5000 = true;
      }
      CHECK(has_5200);
      CHECK(has_5203);
      CHECK(has_5000);  // the stock entry survives
    } else if (id == kIap2IdentifyMessagesReceived) {
      saw_received = true;
      Bytes list(value, value + length);
      bool has[3] = {false, false, false};
      bool has_5001 = false;
      for (size_t i = 0; i + 1 < list.size(); i += 2) {
        const uint16_t v = (uint16_t)((list[i] << 8) | list[i + 1]);
        if (v == 0x5201) has[0] = true;
        if (v == 0x5202) has[1] = true;
        if (v == 0x5204) has[2] = true;
        if (v == 0x5001) has_5001 = true;
      }
      CHECK(has[0]);
      CHECK(has[1]);
      CHECK(has[2]);
      CHECK(has_5001);
    } else if (id == kIap2IdentifyRouteGuidanceComponent) {
      saw_component = true;
      // The component's own parameters: identifier, name, capacities.
      size_t inner = 0;
      uint16_t identifier = 0;
      bool have_name = false;
      bool have_maneuver_capacity = false;
      bool have_lane_capacity = false;
      while (inner + 4 <= length) {
        const size_t sub_total = (value[inner] << 8) | value[inner + 1];
        const uint16_t sub_id = (value[inner + 2] << 8) | value[inner + 3];
        CHECK(sub_total >= 4);
        CHECK(inner + sub_total <= length);
        const uint8_t* sub = value + inner + 4;
        const size_t sub_length = sub_total - 4;
        if (sub_id == kIap2RgdIdentifier && sub_length == 2) {
          identifier = (uint16_t)((sub[0] << 8) | sub[1]);
        } else if (sub_id == kIap2RgdName) {
          have_name = sub_length > 0;
        } else if (sub_id == kIap2RgdMaxManeuverStorage && sub_length == 2) {
          have_maneuver_capacity = ((sub[0] << 8) | sub[1]) == kIap2RgdManeuverCapacity;
        } else if (sub_id == kIap2RgdMaxLaneGuidanceStorage && sub_length == 2) {
          have_lane_capacity = ((sub[0] << 8) | sub[1]) == kIap2RgdLaneCapacity;
        }
        inner += sub_total;
      }
      CHECK_EQ(inner, length);
      CHECK_EQ(identifier, kIap2RouteGuidanceComponentId);
      CHECK(have_name);
      CHECK(have_maneuver_capacity);
      CHECK(have_lane_capacity);
    } else if (id == 0) {
      kept_original_id = true;
    }
    offset += total;
  }
  CHECK_EQ(offset, out.size());
  CHECK(saw_sent);
  CHECK(saw_received);
  CHECK(saw_component);
  CHECK(kept_original_id);

  // Rewriting again does nothing: the component is declared already.
  Bytes again(4096);
  CHECK_EQ(Iap2IdentificationAddRouteGuidance(out.data(), out.size(), again.data(), again.size()), 0u);

  // The rewrite refuses to grow a message that has no room.
  Bytes small(original.size() + 4);
  CHECK_EQ(Iap2IdentificationAddRouteGuidance(original.data(), original.size(), small.data(),
                                              small.size()),
           0u);

  // And it refuses anything that is not an identification.
  const Bytes guidance = Message(0x5201, {U16Param(1, 1)});
  CHECK_EQ(Iap2IdentificationAddRouteGuidance(guidance.data(), guidance.size(), again.data(),
                                              again.size()),
           0u);
}

static void TestSubscriptionPacket() {
  // The subscription request the feature sends, wrapped in a link packet.
  const uint8_t request[] = {0x40, 0x40, 0x00, 0x1C, 0x52, 0x00, 0x00, 0x06, 0x00, 0x00,
                             0x00, 0x10, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02,
                             0x00, 0x04, 0x00, 0x03, 0x00, 0x04, 0x00, 0x04};
  Bytes packet(64);
  const size_t n = Iap2BuildLinkPacket(request, sizeof(request), 0x00, 42, 7, 3, packet.data(),
                                       packet.size());
  CHECK_EQ(n, sizeof(request) + 10);
  packet.resize(n);

  // The packet we build is one the monitor accepts and hands back whole —
  // both checksums included.
  Iap2LinkMonitor monitor;
  Collected c;
  const Bytes syn = SynPacket(3, 9);
  monitor.Feed(syn.data(), syn.size(), OnPayload, OnReset, &c);
  monitor.Feed(packet.data(), packet.size(), OnPayload, OnReset, &c);
  CHECK_EQ(c.payload.size(), sizeof(request));
  CHECK(std::memcmp(c.payload.data(), request, sizeof(request)) == 0);
  CHECK_EQ(monitor.bad_packets(), 0u);

  // Too small a buffer is refused, not truncated.
  CHECK_EQ(Iap2BuildLinkPacket(request, sizeof(request), 0, 0, 0, 0, packet.data(), 10), 0u);
}

static void TestOutStreamPassThrough() {
  // With both options off, the stream is exactly what the application sent.
  const Bytes packet = Packet(0x00, 5, 3, Bytes{0x40, 0x40, 0, 6, 0x52, 0x01});
  Iap2OutStream stream;
  Iap2SessionState session;
  Iap2OutStream::Options options;

  Bytes emitted;
  for (size_t i = 0; i < packet.size(); i += 5) {
    size_t chunk = packet.size() - i;
    if (chunk > 5) chunk = 5;
    stream.Feed(packet.data() + i, chunk, options, session);
    uint8_t buf[64];
    size_t n = 0;
    while ((n = stream.Take(buf, sizeof(buf))) > 0) emitted.insert(emitted.end(), buf, buf + n);
  }
  CHECK_EQ(emitted.size(), packet.size());
  CHECK(std::memcmp(emitted.data(), packet.data(), packet.size()) == 0);
  CHECK(!stream.declared_component());
  CHECK(!stream.subscribed());
}

// An identification message that does not mention Route Guidance.
static Bytes StockIdentification() {
  Bytes sent;
  PutU16(&sent, 0x5000);
  Bytes received;
  PutU16(&received, 0x5000);
  PutU16(&received, 0x5001);
  return Message(kIap2IdentificationInformation,
                 {StrParam(0, "NacWave"), StrParam(1, "NAC Wave 2"), StrParam(2, "Continental"),
                  Param(kIap2IdentifyMessagesSent, sent),
                  Param(kIap2IdentifyMessagesReceived, received), U16Param(8, 0),
                  U16Param(9, 500)});
}

static void TestOutStreamDeclaresComponent() {
  const Bytes identification = StockIdentification();
  const Bytes packet = Packet(0x00, 1, 3, identification);

  Iap2OutStream stream;
  Iap2SessionState session;
  Iap2OutStream::Options options;
  options.declare_component = true;
  options.control_session_known = true;
  options.control_session = 3;

  // Fed the way the USB transfers arrive: a few bytes at a time.
  Bytes emitted;
  for (size_t i = 0; i < packet.size(); i += 7) {
    size_t chunk = packet.size() - i;
    if (chunk > 7) chunk = 7;
    stream.Feed(packet.data() + i, chunk, options, session);
    uint8_t buf[256];
    size_t n = 0;
    while ((n = stream.Take(buf, sizeof(buf))) > 0) emitted.insert(emitted.end(), buf, buf + n);
  }

  CHECK(stream.declared_component());
  CHECK(emitted.size() > packet.size());
  // The sequence number is the session's, not ours: the packet grew, but no
  // packet was added.
  CHECK_EQ(emitted[5], 1);

  // What came out is one valid packet whose payload declares the component.
  Iap2LinkMonitor monitor;
  Collected c;
  monitor.Feed(emitted.data(), emitted.size(), OnPayload, OnReset, &c);
  CHECK_EQ(monitor.bad_packets(), 0u);
  CHECK_EQ(monitor.packets(), 1u);
  CHECK_EQ(monitor.gaps(), 0u);
  CHECK_EQ(c.payload.size(), identification.size() + (emitted.size() - packet.size()));
  uint16_t id = 0;
  CHECK(Iap2IdentificationFindComponent(c.payload.data(), c.payload.size(), &id));
  CHECK_EQ(id, kIap2RouteGuidanceComponentId);
}

static Bytes SubscriptionMessage() {
  Bytes m;
  const uint8_t request[] = {0x40, 0x40, 0x00, 0x1C, 0x52, 0x00, 0x00, 0x06, 0x00, 0x00,
                             0x00, 0x10, 0x00, 0x04, 0x00, 0x01, 0x00, 0x04, 0x00, 0x02,
                             0x00, 0x04, 0x00, 0x03, 0x00, 0x04, 0x00, 0x04};
  m.insert(m.end(), request, request + sizeof(request));
  return m;
}

static void TestOutStreamSubscribesOnBoundary() {
  const Bytes other = Message(0x5000, {U16Param(1, 7)});
  const Bytes subscription = SubscriptionMessage();

  Iap2OutStream stream;
  Iap2SessionState session;
  Iap2OutStream::Options options;
  options.subscribe = true;
  options.control_session_known = true;
  options.control_session = 3;
  options.subscription = subscription.data();
  options.subscription_len = subscription.size();

  // Before the session is ready nothing is appended, even on a boundary.
  const Bytes first = Packet(0x00, 8, 3, other);
  stream.Feed(first.data(), first.size(), options, session);
  Bytes emitted(256);
  size_t total = 0;
  size_t n = 0;
  while ((n = stream.Take(emitted.data() + total, 64)) > 0) total += n;
  CHECK_EQ(total, first.size());
  CHECK(!stream.subscribed());

  // Once identified and authenticated, the next boundary carries it.
  const Bytes accepted = Message(kIap2IdentificationAccepted, {});
  const Bytes auth = Message(kIap2AuthenticationSucceeded, {});
  session.Observe(accepted.data(), accepted.size());
  session.Observe(auth.data(), auth.size());
  CHECK(session.ReadyToSubscribe());

  const Bytes second = Packet(0x00, 9, 3, other);
  stream.Feed(second.data(), second.size(), options, session);
  total = 0;
  while ((n = stream.Take(emitted.data() + total, 64)) > 0) total += n;
  CHECK(stream.subscribed());
  CHECK_EQ(total, second.size() + subscription.size());
  CHECK_EQ(emitted[5], 9);  // the session's sequence, untouched

  // The packet is still one valid packet, and its payload now holds both
  // messages in order: the one the session was sending, then ours.
  Iap2LinkMonitor monitor;
  Collected c;
  monitor.Feed(emitted.data(), total, OnPayload, OnReset, &c);
  CHECK_EQ(monitor.bad_packets(), 0u);
  CHECK_EQ(monitor.packets(), 1u);
  CHECK_EQ(c.payload.size(), other.size() + subscription.size());
  CHECK(std::memcmp(c.payload.data(), other.data(), other.size()) == 0);
  CHECK(std::memcmp(c.payload.data() + other.size(), subscription.data(), subscription.size()) == 0);

  // Only once.
  const Bytes third = Packet(0x00, 10, 3, other);
  stream.Feed(third.data(), third.size(), options, session);
  total = 0;
  while ((n = stream.Take(emitted.data() + total, 64)) > 0) total += n;
  CHECK_EQ(total, third.size());
}

static void TestOutStreamWaitsForMessageBoundary() {
  // A payload that ends in the middle of a message: appending there would
  // make the device read our bytes as part of that message.
  Bytes fragment;
  fragment.push_back(0x40);
  fragment.push_back(0x40);
  PutU16(&fragment, 40);  // the message claims 40 bytes...
  PutU16(&fragment, 0x5000);
  fragment.push_back(1);
  fragment.push_back(2);  // ...and only 8 have been sent

  Iap2OutStream stream;
  Iap2SessionState session;
  const Bytes accepted = Message(kIap2IdentificationAccepted, {});
  const Bytes auth = Message(kIap2AuthenticationSucceeded, {});
  session.Observe(accepted.data(), accepted.size());
  session.Observe(auth.data(), auth.size());

  Iap2OutStream::Options options;
  options.subscribe = true;
  options.control_session_known = true;
  options.control_session = 3;
  const Bytes subscription = SubscriptionMessage();
  options.subscription = subscription.data();
  options.subscription_len = subscription.size();

  const Bytes packet = Packet(0x00, 3, 3, fragment);
  stream.Feed(packet.data(), packet.size(), options, session);
  Bytes emitted(128);
  size_t total = 0;
  size_t n = 0;
  while ((n = stream.Take(emitted.data() + total, 64)) > 0) total += n;
  CHECK(!stream.subscribed());
  CHECK_EQ(total, packet.size());

  // The rest of that message arrives, and the next message may carry it.
  Bytes rest;
  for (int i = 0; i < 32; ++i) rest.push_back((uint8_t)i);
  const Bytes tail = Packet(0x00, 4, 3, rest);
  stream.Feed(tail.data(), tail.size(), options, session);
  total = 0;
  while ((n = stream.Take(emitted.data() + total, 64)) > 0) total += n;
  CHECK(stream.subscribed());
  CHECK_EQ(total, tail.size() + subscription.size());
}

static void TestOutStreamLeavesAnExistingComponentAlone() {
  // An identification that already declares a route-guidance component: the
  // car owns that path, so nothing is added to it and nothing is subscribed.
  const Bytes identification = Message(
      kIap2IdentificationInformation,
      {StrParam(0, "NacWave"),
       Param(kIap2IdentifyRouteGuidanceComponent, U16Param(kIap2RgdIdentifier, 7))});
  const Bytes packet = Packet(0x00, 2, 3, identification);

  Iap2OutStream stream;
  Iap2SessionState session;
  const Bytes accepted = Message(kIap2IdentificationAccepted, {});
  const Bytes auth = Message(kIap2AuthenticationSucceeded, {});
  session.Observe(accepted.data(), accepted.size());
  session.Observe(auth.data(), auth.size());

  const Bytes subscription = SubscriptionMessage();
  Iap2OutStream::Options options;
  options.declare_component = true;
  options.subscribe = true;
  options.control_session_known = true;
  options.control_session = 3;
  options.subscription = subscription.data();
  options.subscription_len = subscription.size();

  stream.Feed(packet.data(), packet.size(), options, session);
  Bytes emitted(256);
  size_t total = 0;
  size_t n = 0;
  while ((n = stream.Take(emitted.data() + total, 64)) > 0) total += n;
  CHECK(stream.component_already_declared());
  CHECK(!stream.declared_component());
  CHECK(!stream.subscribed());
  CHECK_EQ(total, packet.size());
  CHECK(std::memcmp(emitted.data(), packet.data(), packet.size()) == 0);

  // And from then on the stream passes through untouched.
  const Bytes next = Packet(0x00, 3, 3, Message(0x5000, {U16Param(1, 1)}));
  stream.Feed(next.data(), next.size(), options, session);
  total = 0;
  while ((n = stream.Take(emitted.data() + total, 64)) > 0) total += n;
  CHECK_EQ(total, next.size());
  CHECK(std::memcmp(emitted.data(), next.data(), next.size()) == 0);
}

int main() {
  TestPacketAndPayload();
  TestControlSessionFilter();
  TestControlSessionFallback();
  TestBadPacketIsDropped();
  TestSequenceHandling();
  TestResetPacket();
  TestSessionState();
  TestIdentificationRewrite();
  TestSubscriptionPacket();
  TestOutStreamPassThrough();
  TestOutStreamDeclaresComponent();
  TestOutStreamSubscribesOnBoundary();
  TestOutStreamWaitsForMessageBoundary();
  TestOutStreamLeavesAnExistingComponentAlone();
  std::printf("%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
