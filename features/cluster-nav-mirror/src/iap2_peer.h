// The hand-off between the two processes that make up the CarPlay input path:
// the session process, which owns the USB link and is the only place the
// phone's Route Guidance can be seen, and the navigation process, which owns
// the cluster's own maneuver widget.

#ifndef NAC_WAVE_REBORN_IAP2_PEER_H
#define NAC_WAVE_REBORN_IAP2_PEER_H

#include <cstdint>

namespace cluster_nav_mirror {

// The datagram socket the navigation process binds and the session process
// sends to. It is an abstract name on Linux, so nothing is created on disk
// and the NAND never sees a write.
constexpr char kIap2PeerSocketName[] = "nwr-iap2-route-guidance";

// One datagram carries one complete control message, exactly as it came off
// the wire:
//
//   0x5201, 0x5202, 0x5204  the phone's Route Guidance, for the decoder, and
//   0x5203                  StopRouteGuidanceUpdates, sent when the link is
//                           reset: the session is gone, so whatever we put on
//                           the cluster must stop being shown.
constexpr uint16_t kIap2PeerGuidanceStopped = 0x5203;

}  // namespace cluster_nav_mirror

#endif  // NAC_WAVE_REBORN_IAP2_PEER_H
