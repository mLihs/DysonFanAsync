// Host test for DysonCore (no Arduino). Build:
//   c++ -std=c++17 -Wall -Wextra -Werror -I../../FanCommon/src -I../src/internal \
//       dyson_core_test.cpp ../src/internal/DysonCore.cpp -o /tmp/dyson_core_test

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "DysonCore.h"
#include "DysonMqtt.h"

#define CHECK(c)                                                       \
  do {                                                                 \
    if (!(c)) {                                                        \
      std::fprintf(stderr, "%s:%d CHECK failed: %s\n", __FILE__, __LINE__, #c); \
      std::exit(1);                                                    \
    }                                                                  \
  } while (0)

using namespace dysonfan;

namespace {

const char* kSerial = "K3G-EU-TEST0001";
const char* kCred =
    "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz0123456789==";

struct FakeTransport : Transport {
  std::vector<std::vector<uint8_t>> sent[FAN_MAX_SLOTS];
  int opens[FAN_MAX_SLOTS] = {};
  int closes[FAN_MAX_SLOTS] = {};
  bool openOk = true;

  bool open(uint8_t slot, uint32_t, uint16_t) override {
    opens[slot]++;
    return openOk;
  }
  bool send(uint8_t slot, const uint8_t* d, size_t n) override {
    sent[slot].emplace_back(d, d + n);
    return true;
  }
  void close(uint8_t slot) override { closes[slot]++; }
  void pump(Core&) override {}
};

std::vector<EventInfo> gEvents;
void onEvent(const EventInfo& ev) { gEvents.push_back(ev); }

int countEvents(EventType t) {
  int n = 0;
  for (const auto& e : gEvents) n += e.type == t;
  return n;
}

const EventInfo* lastEvent(EventType t) {
  for (auto it = gEvents.rbegin(); it != gEvents.rend(); ++it) {
    if (it->type == t) return &*it;
  }
  return nullptr;
}

uint16_t publishId(const std::vector<uint8_t>& p) {
  CHECK(p[0] == 0x32);
  size_t rem = 0, pos = 0;
  CHECK(dysonmqtt::decodeRemainingLength(p.data(), p.size(), 1, rem, pos));
  const size_t tlen = (p[pos] << 8) | p[pos + 1];
  return static_cast<uint16_t>((p[pos + 2 + tlen] << 8) | p[pos + 3 + tlen]);
}

std::string publishText(const std::vector<uint8_t>& p) {
  return std::string(p.begin(), p.end());
}

void puback(Core& c, uint8_t slot, uint16_t id) {
  const uint8_t a[4] = {0x40, 0x02, static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id)};
  c.onBytes(slot, a, sizeof(a));
}

struct Rig {
  FakeTransport t;
  Core c;
  uint32_t now = 1000;

  Rig() {
    gEvents.clear();
    c.begin(&t, "hw-test");
    c.setEventCallback(onEvent);
    c.update(now);
  }
  void tick(uint32_t ms) {
    now += ms;
    c.update(now);
  }
  void addAndConnect(uint8_t slot) {
    CHECK(c.add(slot, 0x0100A8C0u + slot, 1883, kSerial, "438E", kCred));
    CHECK(c.connect(5000));
    CHECK(t.opens[slot] == 1);
    c.onOpened(slot);
    const uint8_t ack[4] = {0x20, 0x02, 0x00, 0x00};
    c.onBytes(slot, ack, sizeof(ack));
    tick(1);
  }
};

void testCodecAndMapping() {
  uint8_t pkt[256];
  const size_t n = dysonmqtt::buildConnect(pkt, sizeof(pkt), "hw-test-0", kSerial, kCred, 30);
  CHECK(n > 0);
  size_t rem = 0, pos = 0;
  CHECK(dysonmqtt::decodeRemainingLength(pkt, n, 1, rem, pos));
  CHECK(rem > 127 && pos == 3);
  CHECK(pkt[pos + 6] == 4);
  CHECK(pkt[pos + 7] == 0xC2);

  CHECK(pctToStage(0) == 0);
  CHECK(pctToStage(1) == 1);
  CHECK(pctToStage(10) == 1);
  CHECK(pctToStage(11) == 2);
  CHECK(pctToStage(95) == 10);
  CHECK(pctToStage(100) == 10);
  CHECK(pctToStage(255) == 10);

  char js[192];
  CHECK(buildStateSet(js, sizeof(js), 5, false));
  CHECK(std::strstr(js, "\"fpwr\":\"ON\",\"auto\":\"OFF\",\"oson\":\"OFF\",\"fnsp\":\"0005\"}}"));
  CHECK(buildStateSet(js, sizeof(js), 0, false));
  CHECK(std::strstr(js, "\"fpwr\":\"OFF\""));
  CHECK(!std::strstr(js, "oson"));
  CHECK(buildStateSet(js, sizeof(js), 1, true));
  CHECK(!std::strstr(js, "fnsp") && std::strstr(js, "\"oson\":\"OFF\""));
  CHECK(buildStateSet(js, 20, 5, false) == 0);
}

void testConnectOk() {
  Rig r;
  r.addAndConnect(0);
  CHECK(r.t.sent[0].size() == 1);
  CHECK(r.t.sent[0][0][0] == 0x10);
  CHECK(publishText(r.t.sent[0][0]).find("hw-test-0") != std::string::npos);
  CHECK(countEvents(EventType::FAN_READY) == 1);
  const EventInfo* done = lastEvent(EventType::CONNECT_DONE);
  CHECK(done && done->okMask == 0x01 && done->allOk);
  SlotInfo si;
  CHECK(r.c.info(0, si) && si.ready && si.lastError == FanErr::OK);
  CHECK(std::strcmp(si.product, "438E") == 0);
  CHECK(r.c.participation(0) == FanParticipationState::ACTIVE);
}

void testConnectAuthFail() {
  Rig r;
  CHECK(r.c.add(1, 0x0100A8C0u, 1883, kSerial, "438E", kCred));
  CHECK(r.c.connect(5000));
  r.c.onOpened(1);
  const uint8_t nak[4] = {0x20, 0x02, 0x00, 0x05};
  r.c.onBytes(1, nak, sizeof(nak));
  r.tick(1);
  CHECK(r.t.closes[1] == 1);
  const EventInfo* e = lastEvent(EventType::FAN_ERROR);
  CHECK(e && e->fanIndex == 1 && e->error == FanErr::AUTH);
  const EventInfo* done = lastEvent(EventType::CONNECT_DONE);
  CHECK(done && done->failMask == 0x02 && !done->anyOk);
  CHECK(r.c.participation(1) == FanParticipationState::ERROR);
}

void testConnectTimeoutAndNoIp() {
  Rig r;
  CHECK(r.c.add(0, 0x0100A8C0u, 1883, kSerial, "438E", kCred));
  CHECK(r.c.add(1, 0, 1883, kSerial, "438E", kCred));  // no IP yet
  CHECK(r.c.connect(8000));
  CHECK(r.t.opens[1] == 0);
  CHECK(r.c.connecting());
  r.tick(DYSONFAN_CONNECT_TIMEOUT_MS);
  CHECK(!r.c.connecting());
  const EventInfo* done = lastEvent(EventType::CONNECT_DONE);
  CHECK(done && done->failMask == 0x03 && done->okMask == 0);
  SlotInfo si;
  r.c.info(0, si);
  CHECK(si.lastError == FanErr::UNREACHABLE);
}

void testSpeedGroupAckSkipAndCooldown() {
  Rig r;
  r.addAndConnect(0);
  r.t.sent[0].clear();

  CmdAccept a = r.c.setSpeedAll(50, Scope::PARTICIPATING);
  CHECK(a.result == CmdResult::STARTED && a.seq != 0);
  CHECK(r.t.sent[0].size() == 1);
  const std::string txt = publishText(r.t.sent[0][0]);
  CHECK(txt.find("438E/K3G-EU-TEST0001/command") != std::string::npos);
  CHECK(txt.find("\"fnsp\":\"0005\"") != std::string::npos);
  CHECK(r.c.commandPending(CmdKind::SPEED));
  r.tick(10);
  CHECK(countEvents(EventType::GROUP_DONE) == 0);
  puback(r.c, 0, publishId(r.t.sent[0][0]));
  r.tick(1);
  const EventInfo* g = lastEvent(EventType::GROUP_DONE);
  CHECK(g && g->seq == a.seq && g->okMask == 0x01 && g->allOk && g->kind == CmdKind::SPEED);
  CHECK(!r.c.commandPending());

  // Within cooldown: queued, values coalesce, starts once cooldown passes.
  CmdAccept q1 = r.c.setSpeedAll(70, Scope::PARTICIPATING);
  CmdAccept q2 = r.c.setSpeedAll(51, Scope::PARTICIPATING);
  CHECK(q1.result == CmdResult::QUEUED && q2.seq == q1.seq);
  CHECK(r.t.sent[0].size() == 1);
  r.tick(DYSONFAN_SPEED_COOLDOWN_MS);
  // 51 % -> stage 6, differs from 5 -> published
  CHECK(r.t.sent[0].size() == 2);
  CHECK(publishText(r.t.sent[0][1]).find("\"fnsp\":\"0006\"") != std::string::npos);
  puback(r.c, 0, publishId(r.t.sent[0][1]));
  r.tick(1);
  CHECK(lastEvent(EventType::GROUP_DONE)->seq == q1.seq);

  // Same stage again: no publish, okMask immediately.
  r.tick(DYSONFAN_SPEED_COOLDOWN_MS);
  const size_t before = r.t.sent[0].size();
  CmdAccept s = r.c.setSpeedAll(60, Scope::PARTICIPATING);
  CHECK(s.result == CmdResult::STARTED);
  r.tick(1);
  CHECK(r.t.sent[0].size() == before);
  g = lastEvent(EventType::GROUP_DONE);
  CHECK(g->seq == s.seq && g->okMask == 0x01);
}

void testPowerOffThenSameStagePublishes() {
  Rig r;
  r.addAndConnect(0);
  r.c.setSpeedAll(30, Scope::ALL);
  puback(r.c, 0, publishId(r.t.sent[0].back()));
  r.tick(1);
  CmdAccept p = r.c.setPowerAll(false, Scope::ALL);
  CHECK(p.result == CmdResult::STARTED);
  CHECK(publishText(r.t.sent[0].back()).find("\"fpwr\":\"OFF\"") != std::string::npos);
  puback(r.c, 0, publishId(r.t.sent[0].back()));
  r.tick(DYSONFAN_SPEED_COOLDOWN_MS);
  const size_t before = r.t.sent[0].size();
  r.c.setSpeedAll(30, Scope::ALL);
  CHECK(r.t.sent[0].size() == before + 1);  // fan is off -> must resend
}

void testAckTimeoutFailsAndCloses() {
  Rig r;
  r.addAndConnect(0);
  CmdAccept a = r.c.setSpeedAll(40, Scope::PARTICIPATING);
  r.tick(DYSONFAN_CMD_TIMEOUT_MS);
  const EventInfo* g = lastEvent(EventType::GROUP_DONE);
  CHECK(g && g->seq == a.seq && g->failMask == 0x01 && !g->allOk);
  const EventInfo* e = lastEvent(EventType::FAN_ERROR);
  CHECK(e && e->error == FanErr::TIMEOUT);
  CHECK(r.t.closes[0] == 1);
  CHECK(r.c.participation(0) == FanParticipationState::ERROR);
  r.c.setSoftActive(0, true);
  CHECK(r.c.participation(0) == FanParticipationState::ACTIVE);
}

void testNotReadyFailsImmediately() {
  Rig r;
  CHECK(r.c.add(2, 0x0100A8C0u, 1883, kSerial, "438E", kCred));
  CmdAccept a = r.c.setPowerAll(true, Scope::ALL);
  CHECK(a.result == CmdResult::STARTED);
  r.tick(1);
  const EventInfo* g = lastEvent(EventType::GROUP_DONE);
  CHECK(g && g->failMask == 0x04);
  CHECK(r.c.setSpeed(2, 50) == CmdResult::QUEUED);
  r.tick(1);
  const EventInfo* d = lastEvent(EventType::CMD_DONE);
  CHECK(d && d->fanIndex == 2 && !d->ok);
}

void testPeerCloseThenDiscoverResetsStage() {
  Rig r;
  r.addAndConnect(0);
  r.c.setSpeedAll(50, Scope::ALL);
  puback(r.c, 0, publishId(r.t.sent[0].back()));
  r.tick(1);
  r.c.onClosed(0);
  r.tick(1);
  const EventInfo* e = lastEvent(EventType::FAN_ERROR);
  CHECK(e && e->error == FanErr::UNREACHABLE);

  CHECK(r.c.discover(0x01, 5000));
  CHECK(r.c.discovering());
  CHECK(r.t.opens[0] == 2);
  r.c.onOpened(0);
  const uint8_t ack[4] = {0x20, 0x02, 0x00, 0x00};
  r.c.onBytes(0, ack, sizeof(ack));
  r.tick(1);
  const EventInfo* d = lastEvent(EventType::DISCOVERY_DONE);
  CHECK(d && d->okMask == 0x01);

  // Stage memory was reset by the reconnect -> same stage publishes again.
  r.tick(DYSONFAN_SPEED_COOLDOWN_MS);
  const size_t before = r.t.sent[0].size();
  r.c.setSpeedAll(50, Scope::ALL);
  CHECK(r.t.sent[0].size() == before + 1);
}

void testHandshakeConnects() {
  Rig r;
  CHECK(r.c.add(0, 0x0100A8C0u, 1883, kSerial, "438E", kCred));
  CHECK(r.c.handshake(0) == CmdResult::QUEUED);
  CHECK(r.t.opens[0] == 1);
  CHECK(r.c.commandPending(CmdKind::HANDSHAKE));
  r.c.onOpened(0);
  const uint8_t ack[4] = {0x20, 0x02, 0x00, 0x00};
  r.c.onBytes(0, ack, sizeof(ack));
  r.tick(1);
  const EventInfo* d = lastEvent(EventType::CMD_DONE);
  CHECK(d && d->kind == CmdKind::HANDSHAKE && d->ok);
  CHECK(!r.c.commandPending());
}

void testKeepalive() {
  Rig r;
  r.addAndConnect(0);
  r.t.sent[0].clear();
  r.tick(DYSONFAN_KEEPALIVE_S * 1000u * 5 / 6);
  CHECK(r.t.sent[0].size() == 1 && r.t.sent[0][0][0] == 0xC0);
  const uint8_t resp[2] = {0xD0, 0x00};
  r.c.onBytes(0, resp, sizeof(resp));
  r.tick(DYSONFAN_KEEPALIVE_S * 1000u);  // no rx for 1x keepalive: still up
  SlotInfo si;
  r.c.info(0, si);
  CHECK(si.ready);
  r.tick(DYSONFAN_KEEPALIVE_S * 1000u / 2);  // 1.5x without rx -> closed
  r.c.info(0, si);
  CHECK(!si.ready && si.lastError == FanErr::TIMEOUT);
}

void testSleepAndRemoveSendDisconnect() {
  Rig r;
  r.addAndConnect(0);
  r.addAndConnect(1);
  r.c.prepareForSleep();
  CHECK(r.t.sent[0].back()[0] == 0xE0 && r.t.sent[1].back()[0] == 0xE0);
  CHECK(r.t.closes[0] == 1 && r.t.closes[1] == 1);
  CHECK(countEvents(EventType::FAN_ERROR) == 0);

  Rig r2;
  r2.addAndConnect(3);
  CHECK(r2.c.remove(3));
  CHECK(r2.t.sent[3].back()[0] == 0xE0);
  CHECK(r2.c.used() == 0);
}

void testAddValidation() {
  Rig r;
  CHECK(!r.c.add(FAN_MAX_SLOTS, 1, 1883, kSerial, "438E", kCred));
  CHECK(!r.c.add(0, 1, 1883, "", "438E", kCred));
  CHECK(!r.c.add(0, 1, 1883, kSerial, "438EXXXXX", kCred));
  CHECK(!r.c.add(0, 1, 1883, kSerial, "438E", nullptr));
  CHECK(r.c.add(0, 1, 0, kSerial, "438E", kCred));
  SlotInfo si;
  r.c.info(0, si);
  CHECK(si.port == 1883);
}

void testSetIp() {
  Rig r;
  r.addAndConnect(0);
  const size_t sentBefore = r.t.sent[0].size();
  CHECK(r.c.setIp(0, 0x0100A8C0u));  // same address: no-op
  CHECK(r.t.closes[0] == 0);
  CHECK(r.c.setIp(0, 0x0200A8C0u));
  CHECK(r.t.sent[0].size() == sentBefore + 1 && r.t.sent[0].back()[0] == 0xE0);  // DISCONNECT
  CHECK(r.t.closes[0] == 1);
  SlotInfo si;
  CHECK(r.c.info(0, si) && !si.ready && si.ip == 0x0200A8C0u);
  CHECK(std::strcmp(si.serial, kSerial) == 0 && std::strcmp(si.product, "438E") == 0);
  CHECK(!r.c.setIp(0, 0));
  CHECK(!r.c.setIp(1, 0x0300A8C0u));  // unused slot
  CHECK(r.c.discover(0x01, 5000));
  CHECK(r.t.opens[0] == 2);
}

}  // namespace

int main() {
  testCodecAndMapping();
  testConnectOk();
  testConnectAuthFail();
  testConnectTimeoutAndNoIp();
  testSpeedGroupAckSkipAndCooldown();
  testPowerOffThenSameStagePublishes();
  testAckTimeoutFailsAndCloses();
  testNotReadyFailsImmediately();
  testPeerCloseThenDiscoverResetsStage();
  testHandshakeConnects();
  testKeepalive();
  testSleepAndRemoveSendDisconnect();
  testAddValidation();
  testSetIp();
  std::puts("dyson_core_test: ok");
  return 0;
}
