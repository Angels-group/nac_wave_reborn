#include "iap2_wireless.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace nwr_carplay_wireless {
namespace {

constexpr uint8_t kSof0 = 0xFF;
constexpr uint8_t kSof1 = 0x5A;
constexpr size_t kLinkHeader = 9;

void PutBe16(std::vector<uint8_t>* out, uint16_t value) {
  out->push_back(static_cast<uint8_t>(value >> 8));
  out->push_back(static_cast<uint8_t>(value));
}

uint16_t GetBe16(const uint8_t* p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

void PutTlv(std::vector<uint8_t>* out, uint16_t id,
            const std::vector<uint8_t>& value) {
  if (out == nullptr || value.size() > 0xFFFF - 4) return;
  PutBe16(out, static_cast<uint16_t>(value.size() + 4));
  PutBe16(out, id);
  out->insert(out->end(), value.begin(), value.end());
}

void PutStringTlv(std::vector<uint8_t>* out, uint16_t id,
                  const std::string& text) {
  std::vector<uint8_t> value(text.begin(), text.end());
  value.push_back(0); /* iAP2 strings are NUL-terminated in the TLV */
  PutTlv(out, id, value);
}

void PutU8Tlv(std::vector<uint8_t>* out, uint16_t id, uint8_t value) {
  PutTlv(out, id, std::vector<uint8_t>{value});
}

void PutU16Tlv(std::vector<uint8_t>* out, uint16_t id, uint16_t value) {
  std::vector<uint8_t> v;
  PutBe16(&v, value);
  PutTlv(out, id, v);
}

uint8_t Checksum(const uint8_t* p, size_t len) {
  unsigned sum = 0;
  for (size_t i = 0; i < len; ++i) sum += p[i];
  return static_cast<uint8_t>((0u - sum) & 0xFFu);
}

bool ChecksumZero(const uint8_t* p, size_t len) {
  unsigned sum = 0;
  for (size_t i = 0; i < len; ++i) sum += p[i];
  return (sum & 0xFFu) == 0;
}

std::vector<uint8_t> BuildMessage(uint16_t id,
                                  const std::vector<uint8_t>& params) {
  std::vector<uint8_t> out;
  if (params.size() + 6 > 0xFFFF) return out;
  out.reserve(params.size() + 6);
  out.push_back(0x40);
  out.push_back(0x40);
  PutBe16(&out, static_cast<uint16_t>(params.size() + 6));
  PutBe16(&out, id);
  out.insert(out.end(), params.begin(), params.end());
  return out;
}

std::vector<uint8_t> BuildWirelessComponent(const std::string& ssid) {
  std::vector<uint8_t> value;
  PutU16Tlv(&value, 0, 1); /* component id */
  PutStringTlv(&value, 1, ssid.empty() ? std::string("NAC Wi-Fi") : ssid);
  PutU8Tlv(&value, 2, 1);  /* supports iAP2 connection */
  PutU16Tlv(&value, 3, 1); /* id again, transport component layout */
  PutU8Tlv(&value, 4, 1);  /* supports CarPlay */
  PutU8Tlv(&value, 5, 1);  /* supports iAP2 connection again */
  std::vector<uint8_t> param;
  PutTlv(&param, 24, value);
  return param;
}

bool ListHas(const std::vector<uint8_t>& data, uint16_t id) {
  if ((data.size() % 2) != 0) return false;
  for (size_t i = 0; i + 1 < data.size(); i += 2) {
    if (GetBe16(data.data() + i) == id) return true;
  }
  return false;
}

void ListAppend(std::vector<uint8_t>* data, uint16_t id) {
  if (ListHas(*data, id)) return;
  PutBe16(data, id);
}

struct RawParam {
  uint16_t id = 0;
  std::vector<uint8_t> data;
};

bool ParseParams(const uint8_t* p, size_t len, std::vector<RawParam>* out) {
  size_t off = 0;
  while (off < len) {
    if (len - off < 4) return false;
    const size_t plen = GetBe16(p + off);
    if (plen < 4 || plen > len - off) return false;
    RawParam param;
    param.id = GetBe16(p + off + 2);
    param.data.assign(p + off + 4, p + off + plen);
    out->push_back(param);
    off += plen;
  }
  return off == len;
}


std::vector<uint8_t> BuildLinkPacket(const std::vector<uint8_t>& payload,
                                     uint8_t control, uint8_t seq, uint8_t ack,
                                     uint8_t session) {
  std::vector<uint8_t> out;
  if (payload.size() + kLinkHeader + 1 > 0xFFFF) return out;
  out.reserve(kLinkHeader + payload.size() + 1);
  out.push_back(kSof0);
  out.push_back(kSof1);
  PutBe16(&out, static_cast<uint16_t>(kLinkHeader + payload.size() + 1));
  out.push_back(control);
  out.push_back(seq);
  out.push_back(ack);
  out.push_back(session);
  out.push_back(Checksum(out.data(), 8));
  out.insert(out.end(), payload.begin(), payload.end());
  out.push_back(Checksum(payload.empty() ? nullptr : payload.data(),
                         payload.size()));
  return out;
}


}  // namespace

bool WifiConfig::valid() const {
  return !ssid.empty() && !passphrase.empty() && channel >= 0 &&
         channel <= 255 && security >= 0 && security <= 255;
}

bool ParseWifiConfigText(const std::string& text, WifiConfig* out) {
  if (out == nullptr) return false;
  WifiConfig cfg;
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t end = text.find('\n', pos);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(pos, end - pos);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    pos = end + 1;
    const size_t hash = line.find('#');
    if (hash != std::string::npos) line.resize(hash);
    const size_t first = line.find_first_not_of(" \t");
    if (first == std::string::npos) {
      if (end == text.size()) break;
      continue;
    }
    const size_t eq = line.find('=', first);
    if (eq == std::string::npos) continue;
    std::string key = line.substr(first, eq - first);
    std::string value = line.substr(eq + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
      value.erase(value.begin());
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
      value.pop_back();
    if (key == "ssid") {
      cfg.ssid = value;
    } else if (key == "password" || key == "passphrase") {
      cfg.passphrase = value;
    } else if (key == "channel") {
      char* endp = nullptr;
      long v = std::strtol(value.c_str(), &endp, 10);
      if (endp != value.c_str() && *endp == '\0' && v >= 0 && v <= 255)
        cfg.channel = static_cast<int>(v);
    } else if (key == "security") {
      char* endp = nullptr;
      long v = std::strtol(value.c_str(), &endp, 10);
      if (endp != value.c_str() && *endp == '\0' && v >= 0 && v <= 255)
        cfg.security = static_cast<int>(v);
    }
    if (end == text.size()) break;
  }
  if (!cfg.valid()) return false;
  *out = cfg;
  return true;
}

bool ParseWifiConfigFile(const char* path, WifiConfig* out) {
  if (path == nullptr || out == nullptr) return false;
  FILE* f = std::fopen(path, "rb");
  if (f == nullptr) return false;
  std::string text;
  char buf[512];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
    if (text.size() + n > 4096) {
      std::fclose(f);
      return false;
    }
    text.append(buf, n);
  }
  std::fclose(f);
  return ParseWifiConfigText(text, out);
}

std::vector<uint8_t> BuildWifiConfigRequest() {
  return BuildMessage(0x5702, {});
}

std::vector<uint8_t> BuildWifiConfigMessage(const WifiConfig& config) {
  std::vector<uint8_t> params;
  PutStringTlv(&params, 1, config.ssid);
  PutStringTlv(&params, 2, config.passphrase);
  PutU8Tlv(&params, 3, static_cast<uint8_t>(config.security));
  PutU8Tlv(&params, 4, static_cast<uint8_t>(config.channel));
  return BuildMessage(0x5703, params);
}

bool PayloadContainsMessage(const uint8_t* payload, size_t len, uint16_t id) {
  size_t off = 0;
  while (off < len) {
    if (len - off < 6 || payload[off] != 0x40 || payload[off + 1] != 0x40)
      return false;
    const size_t mlen = GetBe16(payload + off + 2);
    if (mlen < 6 || mlen > len - off) return false;
    if (GetBe16(payload + off + 4) == id) return true;
    off += mlen;
  }
  return false;
}

bool RewriteIdentificationPayload(const uint8_t* payload, size_t len,
                                  const std::string& ssid,
                                  std::vector<uint8_t>* out) {
  if (payload == nullptr || out == nullptr) return false;
  out->clear();
  bool changed = false;
  size_t off = 0;
  while (off < len) {
    if (len - off < 6 || payload[off] != 0x40 || payload[off + 1] != 0x40)
      return false;
    const size_t mlen = GetBe16(payload + off + 2);
    if (mlen < 6 || mlen > len - off) return false;
    const uint16_t mid = GetBe16(payload + off + 4);
    const uint8_t* msg = payload + off;
    if (mid != 0x1D01) {
      out->insert(out->end(), msg, msg + mlen);
      off += mlen;
      continue;
    }

    std::vector<RawParam> params;
    if (!ParseParams(msg + 6, mlen - 6, &params)) return false;
    bool have_sent = false;
    bool have_recv = false;
    bool have_component = false;
    std::vector<uint8_t> new_params;
    for (RawParam& p : params) {
      if (p.id == 6) {
        have_sent = true;
        ListAppend(&p.data, 0x5703);
        ListAppend(&p.data, 0x4E0E);
      } else if (p.id == 7) {
        have_recv = true;
        ListAppend(&p.data, 0x5702);
      } else if (p.id == 24) {
        have_component = true;
      }
      PutTlv(&new_params, p.id, p.data);
    }
    if (!have_sent) {
      std::vector<uint8_t> list;
      ListAppend(&list, 0x5703);
      ListAppend(&list, 0x4E0E);
      PutTlv(&new_params, 6, list);
    }
    if (!have_recv) {
      std::vector<uint8_t> list;
      ListAppend(&list, 0x5702);
      PutTlv(&new_params, 7, list);
    }
    if (!have_component) {
      std::vector<uint8_t> comp = BuildWirelessComponent(ssid);
      new_params.insert(new_params.end(), comp.begin(), comp.end());
    }
    std::vector<uint8_t> rewritten = BuildMessage(0x1D01, new_params);
    if (rewritten.empty()) return false;
    const bool same = (rewritten.size() == mlen &&
                       std::memcmp(rewritten.data(), msg, mlen) == 0);
    if (!same) changed = true;
    out->insert(out->end(), rewritten.begin(), rewritten.end());
    off += mlen;
  }
  if (off != len) return false;
  return changed;
}

bool AckToWifiConfigPacket(const uint8_t* ack_packet, size_t len,
                           const WifiConfig& config,
                           uint8_t control_session,
                           std::vector<uint8_t>* out) {
  if (ack_packet == nullptr || out == nullptr || len < kLinkHeader ||
      ack_packet[0] != kSof0 || ack_packet[1] != kSof1 || !config.valid())
    return false;
  const size_t total = GetBe16(ack_packet + 2);
  if (total != len) return false;
  const uint8_t control = ack_packet[4];
  if ((control & ~0x40) != 0) return false; /* must be ACK-only control */
  if (total > kLinkHeader + 1) return false; /* pure ACK, no payload */
  const uint8_t seq = static_cast<uint8_t>(ack_packet[5] + 1);
  const uint8_t ack = ack_packet[6];
  std::vector<uint8_t> message = BuildWifiConfigMessage(config);
  if (message.empty()) return false;
  *out = BuildLinkPacket(message, 0x40, seq, ack, control_session);
  return !out->empty();
}

bool AppendWifiConfigToPayload(const uint8_t* payload, size_t len,
                               const WifiConfig& config,
                               std::vector<uint8_t>* out) {
  if (out == nullptr || !config.valid()) return false;
  if (payload == nullptr && len != 0) return false;
  if (len != 0 && !PayloadContainsMessage(payload, len, 0xFFFF)) {
    /* Parse without requiring a particular id: validate message framing. */
    size_t off = 0;
    while (off < len) {
      if (len - off < 6 || payload[off] != 0x40 || payload[off + 1] != 0x40)
        return false;
      const size_t mlen = GetBe16(payload + off + 2);
      if (mlen < 6 || mlen > len - off) return false;
      off += mlen;
    }
    if (off != len) return false;
  }
  std::vector<uint8_t> message = BuildWifiConfigMessage(config);
  if (message.empty()) return false;
  out->assign(payload, payload + len);
  out->insert(out->end(), message.begin(), message.end());
  return true;
}

bool LinkParseHeader(const uint8_t* data, size_t len, size_t* total,
                     uint8_t* control, uint8_t* seq, uint8_t* ack,
                     uint8_t* session, size_t* payload_len) {
  if (data == nullptr || len < kLinkHeader || data[0] != kSof0 ||
      data[1] != kSof1)
    return false;
  const size_t n = GetBe16(data + 2);
  if (n < kLinkHeader || n > len) return false;
  if (!ChecksumZero(data, 9)) return false;
  if (n > kLinkHeader && !ChecksumZero(data + kLinkHeader, n - kLinkHeader))
    return false;
  if (total != nullptr) *total = n;
  if (control != nullptr) *control = data[4];
  if (seq != nullptr) *seq = data[5];
  if (ack != nullptr) *ack = data[6];
  if (session != nullptr) *session = data[7];
  if (payload_len != nullptr) {
    *payload_len = n > kLinkHeader ? n - kLinkHeader - 1 : 0;
  }
  return true;
}

bool LinkParseControlSession(const uint8_t* payload, size_t len,
                             uint8_t* session) {
  if (payload == nullptr || session == nullptr || len < 10 || payload[0] != 1)
    return false;
  if (((len - 10) % 3) != 0) return false;
  for (size_t off = 10; off + 2 < len; off += 3) {
    if (payload[off + 1] == 0) {
      *session = payload[off];
      return true;
    }
  }
  return false;
}

}  // namespace nwr_carplay_wireless
