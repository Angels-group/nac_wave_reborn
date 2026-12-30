// The iAP2 link layer, as it crosses the USB HID pipe of the head unit's
// accessory session.
//
// Below the control messages the Route Guidance decoder handles sits a link
// layer: the accessory and the device exchange 0xFF 0x5A packets over the
// HID interrupt endpoint, and one of the link's sessions carries the iAP2
// control stream — the 0x40 0x40 messages the decoder reads. Anything that
// watches the USB transfers therefore sees link packets, not control
// messages, and has to reassemble one into the other. This file does that,
// plus the two messages the feature needs in the other direction: the
// identification declaration that makes the phone willing to send Route
// Guidance at all, and the subscription request that starts it.
//
// Packet layout (both checksums sum to zero over the bytes they cover):
//
//   offset  size  meaning
//   0       1     0xFF, start of packet
//   1       1     0x5A
//   2       2     length, big-endian, the whole packet including this header
//   4       1     control byte: SYN 0x80, ACK 0x40, EAK 0x20, RST 0x10
//   5       1     sequence number
//   6       1     acknowledgement number
//   7       1     session id
//   8       1     checksum of bytes 0..8
//   9       ...   payload
//   last    1     checksum of bytes 9..last
//
// Only data packets (none of the control bits above) carry a session's
// payload; the session that carries the control stream is learned from the
// SYN packet, which lists the link's sessions.

#ifndef NAC_WAVE_REBORN_IAP2_LINK_H
#define NAC_WAVE_REBORN_IAP2_LINK_H

#include <cstddef>
#include <cstdint>

namespace cluster_nav_mirror {

// --- the link packet -------------------------------------------------------

constexpr uint8_t kIap2Sof0 = 0xFF;
constexpr uint8_t kIap2Sof1 = 0x5A;
constexpr size_t kIap2LinkHeaderSize = 9;
constexpr size_t kIap2LinkMaxPacket = 0xFFFF;

constexpr uint8_t kIap2LinkSyn = 0x80;
constexpr uint8_t kIap2LinkAck = 0x40;
constexpr uint8_t kIap2LinkEak = 0x20;
constexpr uint8_t kIap2LinkRst = 0x10;

// --- the control messages this feature needs -------------------------------

constexpr uint16_t kIap2IdentificationInformation = 0x1D01;
constexpr uint16_t kIap2IdentificationAccepted = 0x1D02;
constexpr uint16_t kIap2IdentificationRejected = 0x1D03;
constexpr uint16_t kIap2AuthenticationSucceeded = 0xAA05;
constexpr uint16_t kIap2AuthenticationFailed = 0xAA04;

// The identification parameters that decide whether the phone will send
// Route Guidance at all: what this accessory sends, what it expects to
// receive, and the display component the guidance is addressed to.
constexpr uint16_t kIap2IdentifyMessagesSent = 6;              // array of u16 ids
constexpr uint16_t kIap2IdentifyMessagesReceived = 7;          // array of u16 ids
constexpr uint16_t kIap2IdentifyRouteGuidanceComponent = 30;   // group, zero or more

// RouteGuidanceDisplayComponent sub-parameters, inside parameter 30.
constexpr uint16_t kIap2RgdIdentifier = 0;                    // u16
constexpr uint16_t kIap2RgdName = 1;                          // string
constexpr uint16_t kIap2RgdMaxCurrentRoadName = 2;            // u16, characters
constexpr uint16_t kIap2RgdMaxDestinationName = 3;            // u16, characters
constexpr uint16_t kIap2RgdMaxAfterManeuverRoadName = 4;      // u16, characters
constexpr uint16_t kIap2RgdMaxManeuverDescription = 5;        // u16, characters
constexpr uint16_t kIap2RgdMaxManeuverStorage = 6;            // u16, maneuvers
constexpr uint16_t kIap2RgdMaxLaneGuidanceDescription = 7;    // u16, characters
constexpr uint16_t kIap2RgdMaxLaneGuidanceStorage = 8;        // u16, lane guidances

// The component this feature declares, and subscribes with. One is enough:
// the cluster shows one maneuver at a time.
constexpr uint16_t kIap2RouteGuidanceComponentId = 16;

// What the declaration promises the phone. The text lengths cover the
// cluster widget's own field sizes; the two storage capacities are how many
// maneuvers and lane instructions we are willing to hold at once.
constexpr uint16_t kIap2RgdTextLength = 96;
constexpr uint16_t kIap2RgdManeuverCapacity = 16;
constexpr uint16_t kIap2RgdLaneCapacity = 16;

// --- reassembling the link -------------------------------------------------

// Feeds a byte stream — whatever an observer of the HID transfers sees —
// and hands up the payload bytes of the control session, in order, so the
// control-message assembler can turn them into whole messages.
//
// A packet that fails either checksum, or whose length is impossible, is
// dropped and the scanner resynchronises on the next 0xFF 0x5A, so a
// partial packet can never be mistaken for data. A sequence gap or a reset
// packet calls the reset callback: the missing bytes would otherwise be
// spliced into the next message.
class Iap2LinkMonitor {
 public:
  using PayloadCallback = void (*)(void *opaque, const uint8_t *data, size_t len);
  // The reassembly must not continue from where it is.
  using ResetCallback = void (*)(void *opaque);

  void Reset();

  void Feed(const uint8_t *data, size_t len, PayloadCallback payload,
            ResetCallback reset, void *opaque);

  // True once the control session's id is known (from the SYN packet).
  bool control_session_known() const { return control_session_known_; }
  uint8_t control_session() const { return control_session_; }

  // Counters for the diagnostics channel.
  unsigned packets() const { return packets_; }
  unsigned bad_packets() const { return bad_packets_; }
  unsigned gaps() const { return gaps_; }
  unsigned resets() const { return resets_; }

 private:
  void OnPacket(PayloadCallback payload, ResetCallback reset, void *opaque);

  uint8_t packet_[kIap2LinkMaxPacket];
  size_t used_ = 0;
  size_t wanted_ = 0;
  bool control_session_known_ = false;
  uint8_t control_session_ = 0;
  bool sequence_known_ = false;
  uint8_t sequence_ = 0;
  unsigned packets_ = 0;
  unsigned bad_packets_ = 0;
  unsigned gaps_ = 0;
  unsigned resets_ = 0;
};

// --- the session state the subscription waits for ---------------------------

// The phone sends Route Guidance only inside a session that has been
// identified and authenticated, so the subscription has to wait for both.
// Only the four messages that decide it are looked at; everything else is
// ignored.
class Iap2SessionState {
 public:
  void Reset() { *this = Iap2SessionState(); }

  // One complete control message (not link bytes). ObserveAt takes the
  // monotonic clock in milliseconds so the subscription delay is testable.
  void Observe(const uint8_t *message, size_t len);
  void ObserveAt(const uint8_t *message, size_t len, uint64_t now_ms);

  bool identified() const { return identified_; }
  bool rejected() const { return rejected_; }
  bool authenticated() const { return authenticated_; }
  // Identification accepted, authentication passed, and the optional delay
  // after 0x1D02 has elapsed: the phone accepts a subscription now.  The
  // outgoing stream is rewritten only when the application sends the next
  // control data packet, so the default stays 0 and a longer delay can be
  // requested with CLUSTER_NAV_MIRROR_SUBSCRIPTION_DELAY_MS.
  void SetSubscribeDelayMs(uint64_t ms) { subscribe_delay_ms_ = ms; }
  uint64_t subscribe_delay_ms() const { return subscribe_delay_ms_; }
  bool ReadyToSubscribe() const;
  bool ReadyToSubscribeAt(uint64_t now_ms) const;

 private:
  bool identified_ = false;
  bool rejected_ = false;
  bool authenticated_ = false;
  uint64_t identified_at_ms_ = 0;
  uint64_t subscribe_delay_ms_ = 0;
};

// --- the outgoing direction -------------------------------------------------

// The Route Guidance display component an identification message already
// declares (parameter 30, sub-parameter 0). False when it declares none.
bool Iap2IdentificationFindComponent(const uint8_t *message, size_t len, uint16_t *id);

// Adds the Route Guidance display component to an accessory identification
// message: the component declaration itself, plus the two message lists that
// have to name the Route Guidance messages. Returns the new message length,
// or 0 when the message is not an identification, when it already declares a
// component (see Iap2IdentificationFindComponent), or when the result does
// not fit in `capacity` — in which case the caller must send the original
// message unchanged.
size_t Iap2IdentificationAddRouteGuidance(const uint8_t *message, size_t len,
                                          uint8_t *out, size_t capacity);

// Wraps one control message in a link packet. `sequence` and `acknowledge`
// are the link's own counters; both checksums are filled in. Returns the
// packet length, or 0 when it does not fit in `capacity`.
size_t Iap2BuildLinkPacket(const uint8_t *message, size_t len, uint8_t control,
                           uint8_t sequence, uint8_t acknowledge, uint8_t session,
                           uint8_t *out, size_t capacity);

// The subscription request that starts Route Guidance for one component is
// the decoder module's BuildStartRouteGuidanceUpdates(); it is handed to the
// out-stream below rather than rebuilt here.

// --- rewriting the outgoing stream ------------------------------------------

// The outgoing direction, rewritten on its way to the device.
//
// Everything the accessory sends is held until a whole packet is in hand, and
// two changes can then be made inside that packet:
//
//   * the identification can be given the Route Guidance component (and the
//     two message lists that have to name the Route Guidance messages), and
//   * the subscription can be appended, once the session is identified and
//     authenticated, to a packet whose control payload ends on a message
//     boundary.
//
// Both changes only make a packet longer; neither adds a packet, so the
// link's own sequence numbers — which belong to the stock session — are
// never disturbed. The caller simply has to be willing to send a few more
// transfers than the application asked for, which is what the loop around
// Take() does.
//
// Nothing here is ever required: with both options off the stream passes
// through byte for byte.
class Iap2OutStream {
 public:
  struct Options {
    bool declare_component = false;  // add the component to the identification
    bool subscribe = false;          // append the subscription once ready
    // The subscription message to append: a complete control message, built
    // by the caller (BuildStartRouteGuidanceUpdates in the decoder module).
    const uint8_t *subscription = nullptr;
    size_t subscription_len = 0;
    // The control session, as the inbound monitor learned it. Without it the
    // stream is passed through untouched.
    bool control_session_known = false;
    uint8_t control_session = 0;
  };

  void Reset();

  // Adds what the application asked to send, rewriting whole packets where
  // the options allow it.
  void Feed(const uint8_t *data, size_t len, const Options &options,
            const Iap2SessionState &session);

  // How many bytes are ready to be sent now.
  size_t Pending() const { return ready_; }

  // Copies up to `max` bytes out of the front of the stream and returns how
  // many were copied.
  size_t Take(uint8_t *out, size_t max);

  // Diagnostics.
  bool declared_component() const { return declared_component_; }
  bool subscribed() const { return subscribed_; }
  bool dropped_any() const { return dropped_any_; }
  // True once the identification was seen and already declared a route
  // guidance component of its own: the car owns that path then, so no
  // subscription of ours is added.
  bool component_already_declared() const { return component_already_declared_; }

 private:
  // One whole packet is in hand: rewrite it if the options say so. Returns
  // its length after the rewrite.
  size_t RewritePacket(size_t at, const Options &options, const Iap2SessionState &session);
  // Where the next packet could start at or after `from`.
  size_t NextStart(size_t from) const;

  static constexpr size_t kCapacity = 131072;  // a whole packet plus a transfer
  static constexpr size_t kHighWater = 65536;

  uint8_t queue_[kCapacity];
  size_t used_ = 0;   // bytes held
  size_t ready_ = 0;  // bytes at the front that may be sent
  size_t skip_ = 0;   // bytes of a packet we gave up on, still to pass through
  bool declared_component_ = false;
  bool component_already_declared_ = false;
  bool declaration_settled_ = false;
  bool subscription_settled_ = false;
  bool subscribed_ = false;
  bool dropped_any_ = false;
  // The control stream's message boundary, as far as we have sent it.
  bool in_message_ = false;
  size_t message_remaining_ = 0;
  bool boundary_known_ = true;
};

}  // namespace cluster_nav_mirror

#endif  // NAC_WAVE_REBORN_IAP2_LINK_H
