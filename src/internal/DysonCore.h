// Transport-independent Dyson fan manager (slots, MQTT sessions, groups, events).
// Runs only in the caller's loop context; host-portable (no Arduino.h).

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <FanCommon.h>

#ifndef DYSONFAN_CONNECT_TIMEOUT_MS
#define DYSONFAN_CONNECT_TIMEOUT_MS 5000
#endif
#ifndef DYSONFAN_CMD_TIMEOUT_MS
#define DYSONFAN_CMD_TIMEOUT_MS 3000
#endif
#ifndef DYSONFAN_KEEPALIVE_S
#define DYSONFAN_KEEPALIVE_S 30
#endif
#ifndef DYSONFAN_SPEED_COOLDOWN_MS
#define DYSONFAN_SPEED_COOLDOWN_MS 1000
#endif
#ifndef DYSONFAN_POWER_COOLDOWN_MS
#define DYSONFAN_POWER_COOLDOWN_MS 100
#endif

namespace dysonfan {

constexpr size_t kSerialMax = 24;    // incl. NUL
constexpr size_t kProductMax = 8;    // e.g. "438E"
constexpr size_t kCredMax = 96;      // 88-char local password + NUL
constexpr size_t kClientIdMax = 24;  // MQTT 3.1 limit 23 + NUL
constexpr size_t kRxMax = 32;        // we only receive CONNACK / PUBACK / PINGRESP
constexpr uint8_t kStageUnknown = 255;
constexpr size_t kEventDepth = 16;

uint8_t pctToStage(uint8_t pct);
/** STATE-SET JSON for stage 0 (off) .. 10; `powerOnly` sends fpwr without fnsp. */
size_t buildStateSet(char* out, size_t cap, uint8_t stage, bool powerOnly);

class Core;

/** Byte transport per slot. pump() delivers queued input via Core::on*(). */
class Transport {
 public:
  virtual bool open(uint8_t slot, uint32_t ip, uint16_t port) = 0;
  virtual bool send(uint8_t slot, const uint8_t* data, size_t len) = 0;
  virtual void close(uint8_t slot) = 0;
  virtual void pump(Core& core) = 0;

 protected:
  ~Transport() = default;
};

struct SlotInfo {
  uint32_t ip;
  uint16_t port;
  char serial[kSerialMax];
  char product[kProductMax];
  bool used;
  bool ready;
  bool userEnabled;
  bool softActive;
  FanErr lastError;
  FanParticipationState participation;
  uint8_t lastStage;
};

class Core {
 public:
  void begin(Transport* transport, const char* clientPrefix);
  void update(uint32_t nowMs);
  void setEventCallback(FanEventCallback cb) { _cb = cb; }

  void clear();
  bool add(uint8_t i, uint32_t ip, uint16_t port, const char* serial,
           const char* product, const char* cred);
  bool remove(uint8_t i);
  /** New address for a used slot (credentials kept); an open session is closed first. */
  bool setIp(uint8_t i, uint32_t ip);
  FanMask used() const;
  bool info(uint8_t i, SlotInfo& out) const;

  bool connect(uint32_t durationMs);
  bool discover(FanMask slots, uint32_t durationMs);
  void cancel();
  bool connecting() const { return _op.active && !_op.discovery; }
  bool discovering() const { return _op.active && _op.discovery; }

  void setEnabled(uint8_t i, bool enabled);
  void setSoftActive(uint8_t i, bool soft);
  FanParticipationState participation(uint8_t i) const;
  FanMask participating() const;

  CmdResult setPower(uint8_t i, bool on);
  CmdResult setSpeed(uint8_t i, uint8_t pct);
  CmdResult handshake(uint8_t i);
  CmdAccept setPowerAll(bool on, Scope scope);
  CmdAccept setSpeedAll(uint8_t pct, Scope scope);
  bool commandPending() const;
  bool commandPending(CmdKind kind) const;

  void prepareForSleep();

  // Transport input (loop context, from Transport::pump).
  void onOpened(uint8_t i);
  void onBytes(uint8_t i, const uint8_t* data, size_t len);
  void onClosed(uint8_t i);

 private:
  enum class Conn : uint8_t { Idle, Opening, WaitConnack, Ready };
  enum : uint8_t { kPower = 0, kSpeed = 1, kKinds = 2 };

  struct Pending {
    uint16_t id;     // 0 = none
    bool group;
    uint8_t value;   // stage (speed) or 0/1 (power)
    uint32_t sentMs;
  };

  struct Slot {
    bool used;
    bool enabled;
    bool softActive;
    bool handshakePending;
    Conn conn;
    FanErr lastError;
    uint32_t ip;
    uint16_t port;
    char serial[kSerialMax];
    char product[kProductMax];
    char cred[kCredMax];
    uint8_t lastStage;
    uint8_t lastPower;  // 0 off, 1 on, kStageUnknown
    uint32_t connStartMs;
    uint32_t lastRxMs;
    uint32_t lastTxMs;
    Pending pend[kKinds];
    uint8_t rx[kRxMax];
    uint8_t rxLen;
  };

  struct Group {
    bool active;
    bool started;
    bool hasNext;
    CmdKind kind;
    uint8_t value;
    uint8_t nextValue;
    Scope nextScope;
    uint8_t seq;
    uint8_t nextSeq;
    uint32_t lastStartMs;
    FanMask ok;
    FanMask fail;
    FanMask pending;
  };

  struct Op {
    bool active;
    bool discovery;
    FanMask mask;
    uint32_t startMs;
    uint32_t durationMs;
  };

  static uint8_t kindIdx(CmdKind k) { return k == CmdKind::POWER ? kPower : kSpeed; }
  static FanMask slotBit(uint8_t i) { return static_cast<FanMask>(1u << i); }

  uint8_t allocSeq();
  uint16_t allocPacketId();
  void emit(const EventInfo& ev);
  EventInfo baseEvent(EventType t, int8_t fan) const;

  FanMask scopeMask(Scope scope) const;
  bool startOpen(uint8_t i);
  void closeSlot(uint8_t i, FanErr err, bool notify);
  void failPending(uint8_t i);
  bool sendRaw(uint8_t i, const uint8_t* data, size_t len);
  /** 1 = published, 0 = skipped (already in that state), -1 = failed. */
  int publish(uint8_t i, uint8_t k, uint8_t value, bool group);
  void resolve(uint8_t i, uint8_t k, bool ok);
  void handlePacket(uint8_t i, const uint8_t* pkt, size_t len);

  CmdAccept queueGroup(Group& g, CmdKind kind, uint8_t value, Scope scope);
  void startGroup(Group& g, uint8_t value, Scope scope, uint8_t seq);
  void advanceGroup(Group& g, uint32_t cooldownMs);
  bool beginOp(FanMask mask, bool discovery, uint32_t durationMs);
  void advanceOp();
  void tickSlots();

  Transport* _tx = nullptr;
  FanEventCallback _cb = nullptr;
  char _clientPrefix[kClientIdMax - 2] = "hw-dyson";
  uint32_t _now = 0;
  uint8_t _seq = 0;
  uint16_t _packetId = 0;
  Slot _slots[FAN_MAX_SLOTS] = {};
  Group _groups[kKinds] = {};
  Op _op = {};
  EventInfo _events[kEventDepth] = {};
  uint8_t _evHead = 0;
  uint8_t _evCount = 0;
};

}  // namespace dysonfan
