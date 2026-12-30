#include "../src/cpw/iap2_wireless.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using nwr_carplay_wireless::WifiConfig;

static int g_checks;
static int g_failed;

#define CHECK(cond)                                                       \
  do {                                                                    \
    ++g_checks;                                                           \
    if (!(cond)) {                                                        \
      ++g_failed;                                                         \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
    }                                                                     \
  } while (0)

static uint16_t Be16(const uint8_t* p) {
  return (uint16_t)((p[0] << 8) | p[1]);
}

static std::vector<uint8_t> Message(uint16_t id, const std::vector<uint8_t>& params) {
  std::vector<uint8_t> m;
  m.push_back(0x40);
  m.push_back(0x40);
  m.push_back((uint8_t)((params.size() + 6) >> 8));
  m.push_back((uint8_t)(params.size() + 6));
  m.push_back((uint8_t)(id >> 8));
  m.push_back((uint8_t)id);
  m.insert(m.end(), params.begin(), params.end());
  return m;
}

static std::vector<uint8_t> Tlv(uint16_t id, const std::vector<uint8_t>& data) {
  std::vector<uint8_t> p;
  p.push_back((uint8_t)((data.size() + 4) >> 8));
  p.push_back((uint8_t)(data.size() + 4));
  p.push_back((uint8_t)(id >> 8));
  p.push_back((uint8_t)id);
  p.insert(p.end(), data.begin(), data.end());
  return p;
}

static void Append(std::vector<uint8_t>* dst, const std::vector<uint8_t>& src) {
  dst->insert(dst->end(), src.begin(), src.end());
}

static void TestConfigFile() {
  const std::string text =
      "# hotspot\r\nssid=My Car\r\npassword=p=a s s\r\nchannel=11\r\n"
      "security=2\r\n";
  WifiConfig cfg;
  CHECK(nwr_carplay_wireless::ParseWifiConfigText(text, &cfg));
  CHECK(cfg.ssid == "My Car");
  CHECK(cfg.passphrase == "p=a s s");
  CHECK(cfg.channel == 11);
  CHECK(cfg.security == 2);

  WifiConfig defaults;
  CHECK(nwr_carplay_wireless::ParseWifiConfigText("ssid=X\npassword=Y\n", &defaults));
  CHECK(defaults.channel == 6);
  CHECK(defaults.security == 2);

  CHECK(!nwr_carplay_wireless::ParseWifiConfigText("password=Y\n", &cfg));
  CHECK(!nwr_carplay_wireless::ParseWifiConfigText("ssid=X\n", &cfg));
}

static void TestWifiConfigMessage() {
  WifiConfig cfg;
  cfg.ssid = "LIVI";
  cfg.passphrase = "secret123";
  cfg.channel = 36;
  cfg.security = 3;
  std::vector<uint8_t> msg = nwr_carplay_wireless::BuildWifiConfigMessage(cfg);
  CHECK(msg.size() > 6);
  CHECK(msg[0] == 0x40 && msg[1] == 0x40);
  CHECK(Be16(msg.data() + 2) == msg.size());
  CHECK(Be16(msg.data() + 4) == 0x5703);

  size_t off = 6;
  std::vector<std::vector<uint8_t>> values;
  std::vector<uint16_t> ids;
  while (off + 4 <= msg.size()) {
    size_t plen = Be16(msg.data() + off);
    CHECK(plen >= 4 && off + plen <= msg.size());
    if (plen < 4 || off + plen > msg.size()) break;
    ids.push_back(Be16(msg.data() + off + 2));
    values.emplace_back(msg.begin() + off + 4, msg.begin() + off + plen);
    off += plen;
  }
  CHECK(off == msg.size());
  CHECK(ids.size() == 4);
  if (ids.size() == 4) {
    CHECK(ids[0] == 1 && ids[1] == 2 && ids[2] == 3 && ids[3] == 4);
    CHECK(values[0].size() == 5 && std::memcmp(values[0].data(), "LIVI\0", 5) == 0);
    CHECK(values[1].size() == 10 &&
          std::memcmp(values[1].data(), "secret123\0", 10) == 0);
    CHECK(values[2].size() == 1 && values[2][0] == 3);
    CHECK(values[3].size() == 1 && values[3][0] == 36);
  }

  std::vector<uint8_t> req = nwr_carplay_wireless::BuildWifiConfigRequest();
  CHECK(req.size() == 6);
  CHECK(Be16(req.data() + 4) == 0x5702);
}

static void TestIdentificationRewrite() {
  std::vector<uint8_t> params;
  Append(&params, Tlv(0, {'N', 'A', 'C'}));
  std::vector<uint8_t> sent = {0x50, 0x00, 0x52, 0x00};
  std::vector<uint8_t> recv = {0x50, 0x01};
  Append(&params, Tlv(6, sent));
  Append(&params, Tlv(7, recv));
  std::vector<uint8_t> id = Message(0x1D01, params);
  std::vector<uint8_t> out;
  CHECK(nwr_carplay_wireless::RewriteIdentificationPayload(id.data(), id.size(),
                                                   "Car Wi-Fi", &out));
  CHECK(out.size() > id.size());
  CHECK(Be16(out.data() + 2) == out.size());
  CHECK(Be16(out.data() + 4) == 0x1D01);

  bool saw_sent = false, saw_recv = false, saw_comp = false;
  size_t off = 6;
  while (off + 4 <= out.size()) {
    size_t plen = Be16(out.data() + off);
    if (plen < 4 || off + plen > out.size()) break;
    uint16_t idn = Be16(out.data() + off + 2);
    const uint8_t* v = out.data() + off + 4;
    size_t vlen = plen - 4;
    if (idn == 6) {
      saw_sent = true;
      bool has5703 = false, has4e0e = false, has5000 = false;
      for (size_t i = 0; i + 1 < vlen; i += 2) {
        uint16_t x = Be16(v + i);
        if (x == 0x5703) has5703 = true;
        if (x == 0x4E0E) has4e0e = true;
        if (x == 0x5000) has5000 = true;
      }
      CHECK(has5703 && has4e0e && has5000);
    } else if (idn == 7) {
      saw_recv = true;
      bool has5702 = false, has5001 = false;
      for (size_t i = 0; i + 1 < vlen; i += 2) {
        uint16_t x = Be16(v + i);
        if (x == 0x5702) has5702 = true;
        if (x == 0x5001) has5001 = true;
      }
      CHECK(has5702 && has5001);
    } else if (idn == 24) {
      saw_comp = true;
      bool has_carplay = false;
      size_t sub = 0;
      while (sub + 4 <= vlen) {
        size_t sl = Be16(v + sub);
        if (sl < 4 || sub + sl > vlen) break;
        if (Be16(v + sub + 2) == 4 && sl == 5 && v[sub + 4] == 1)
          has_carplay = true;
        sub += sl;
      }
      CHECK(has_carplay);
      CHECK(sub == vlen);
    }
    off += plen;
  }
  CHECK(off == out.size());
  CHECK(saw_sent && saw_recv && saw_comp);

  std::vector<uint8_t> out2;
  CHECK(!nwr_carplay_wireless::RewriteIdentificationPayload(out.data(), out.size(),
                                                    "Car Wi-Fi", &out2));
}

static void TestAckToWifiConfig() {
  WifiConfig cfg;
  cfg.ssid = "NAC";
  cfg.passphrase = "12345678";
  cfg.channel = 6;
  cfg.security = 2;

  uint8_t ack[9] = {0xFF, 0x5A, 0x00, 0x09, 0x40, 7, 42, 0, 0};
  unsigned sum = 0;
  for (int i = 0; i < 8; ++i) sum += ack[i];
  ack[8] = (uint8_t)((0u - sum) & 0xFFu);

  std::vector<uint8_t> packet;
  CHECK(nwr_carplay_wireless::AckToWifiConfigPacket(ack, sizeof(ack), cfg, 3, &packet));
  CHECK(packet.size() > sizeof(ack));
  size_t total = 0, payload_len = 0;
  uint8_t control = 0, seq = 0, a = 0, session = 0;
  CHECK(nwr_carplay_wireless::LinkParseHeader(packet.data(), packet.size(), &total,
                                      &control, &seq, &a, &session,
                                      &payload_len));
  CHECK(total == packet.size());
  CHECK(control == 0x40);
  CHECK(seq == 8);
  CHECK(a == 42);
  CHECK(session == 3);
  CHECK(payload_len > 6);
  CHECK(nwr_carplay_wireless::PayloadContainsMessage(packet.data() + 9, payload_len,
                                             0x5703));
  CHECK(!nwr_carplay_wireless::AckToWifiConfigPacket(packet.data(), packet.size(), cfg,
                                             3, &packet));
}

static void TestAppendToPayload() {
  WifiConfig cfg;
  cfg.ssid = "NAC";
  cfg.passphrase = "12345678";
  std::vector<uint8_t> accepted = Message(0x1D02, {});
  std::vector<uint8_t> out;
  CHECK(nwr_carplay_wireless::AppendWifiConfigToPayload(accepted.data(), accepted.size(),
                                                cfg, &out));
  CHECK(out.size() > accepted.size());
  CHECK(nwr_carplay_wireless::PayloadContainsMessage(out.data(), out.size(), 0x1D02));
  CHECK(nwr_carplay_wireless::PayloadContainsMessage(out.data(), out.size(), 0x5703));

  const uint8_t *data = accepted.data();
  std::vector<uint8_t> bad(data, data + 3);
  CHECK(!nwr_carplay_wireless::AppendWifiConfigToPayload(bad.data(), bad.size(), cfg,
                                                 &out));
}

static void TestControlSession() {
  uint8_t syn[16] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                     0x04, 0x01, 0, 0x0A, 0x00, 0x01};
  uint8_t session = 0;
  CHECK(nwr_carplay_wireless::LinkParseControlSession(syn, sizeof(syn), &session));
  CHECK(session == 0x0A);
  CHECK(!nwr_carplay_wireless::LinkParseControlSession(syn, 8, &session));
}

int main() {
  TestConfigFile();
  TestWifiConfigMessage();
  TestIdentificationRewrite();
  TestAckToWifiConfig();
  TestAppendToPayload();
  TestControlSession();
  std::printf("%d checks, %d failures\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
