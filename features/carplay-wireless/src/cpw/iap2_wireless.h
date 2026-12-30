/*
 * iAP2 wireless CarPlay handover pieces.
 *
 * Pure protocol functions, independent of sockets and of the head unit's
 * libiap.  They are used by the Bluetooth ipod-player hook and exercised by
 * the host test.
 */

#ifndef NWR_IAP2_WIRELESS_H
#define NWR_IAP2_WIRELESS_H

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace nwr_carplay_wireless {

struct WifiConfig {
    std::string ssid;
    std::string passphrase;
    int channel = 6;
    int security = 2; /* 2 = WPA/WPA2-PSK */

    bool valid() const;
};

bool ParseWifiConfigText(const std::string& text, WifiConfig* out);
bool ParseWifiConfigFile(const char* path, WifiConfig* out);

/* Complete iAP2 control message AccessoryWiFiConfigurationInformation 0x5703. */
std::vector<uint8_t> BuildWifiConfigMessage(const WifiConfig& config);

/* Complete iAP2 control message RequestAccessoryWiFiConfigurationInformation
 * 0x5702 (used by tests and diagnostics). */
std::vector<uint8_t> BuildWifiConfigRequest();

/* True when one of the complete control messages in payload has message id. */
bool PayloadContainsMessage(const uint8_t* payload, size_t len, uint16_t id);

/* Rewrites an IdentificationInformation 0x1D01 payload: adds the wireless
 * message ids to the two capability lists and appends the CarPlay wireless
 * transport component (parameter 24).  Other messages and parameters are kept
 * unchanged.  Returns true when out differs from the input. */
bool RewriteIdentificationPayload(const uint8_t* payload, size_t len,
                                  const std::string& ssid,
                                  std::vector<uint8_t>* out);

/* Rewrites a pure link ACK packet into an ACK+data packet carrying 0x5703.
 * The packet acquires the next outgoing data sequence number (ack seq + 1),
 * keeps the acknowledge number and the control-session id. */
bool AckToWifiConfigPacket(const uint8_t* ack_packet, size_t len,
                           const WifiConfig& config,
                           uint8_t control_session,
                           std::vector<uint8_t>* out);

/* Appends 0x5703 to an outgoing data packet payload (at a message boundary)
 * without adding a link packet. */
bool AppendWifiConfigToPayload(const uint8_t* payload, size_t len,
                               const WifiConfig& config,
                               std::vector<uint8_t>* out);

/* Link packet helpers shared with the hook. */
bool LinkParseHeader(const uint8_t* data, size_t len, size_t* total,
                     uint8_t* control, uint8_t* seq, uint8_t* ack,
                     uint8_t* session, size_t* payload_len);
bool LinkParseControlSession(const uint8_t* payload, size_t len,
                             uint8_t* session);

}  // namespace nwr_carplay_wireless

#endif
