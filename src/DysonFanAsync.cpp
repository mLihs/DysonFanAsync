#include "DysonFanAsync.h"

#include <AsyncTCP.h>
#include <new>
#include <string.h>

#include "internal/DysonCore.h"

namespace {

constexpr size_t kRing = 128;

struct Link {
  AsyncClient client;
  portMUX_TYPE mux;
  uint8_t ring[kRing];
  uint16_t head;
  uint16_t tail;
  bool opened;
  bool closed;
};

// AsyncTCP callbacks run in the async_tcp task: they only touch the ring/flags.
class AsyncTransport : public dysonfan::Transport {
 public:
  AsyncTransport() {
    for (Link& l : _links) {
      l.mux = portMUX_INITIALIZER_UNLOCKED;
      l.head = l.tail = 0;
      l.opened = l.closed = false;
      l.client.onConnect([](void* arg, AsyncClient*) { setFlag(arg, true); }, &l);
      l.client.onDisconnect([](void* arg, AsyncClient*) { setFlag(arg, false); }, &l);
      l.client.onError([](void* arg, AsyncClient*, int8_t) { setFlag(arg, false); }, &l);
      l.client.onData(
          [](void* arg, AsyncClient*, void* data, size_t len) {
            push(static_cast<Link*>(arg), static_cast<const uint8_t*>(data), len);
          },
          &l);
      l.client.setNoDelay(true);
    }
  }

  bool open(uint8_t slot, uint32_t ip, uint16_t port) override {
    Link& l = _links[slot];
    portENTER_CRITICAL(&l.mux);
    l.head = l.tail = 0;
    l.opened = l.closed = false;
    portEXIT_CRITICAL(&l.mux);
    return l.client.connect(IPAddress(ip), port);
  }

  bool send(uint8_t slot, const uint8_t* data, size_t len) override {
    AsyncClient& c = _links[slot].client;
    if (!c.connected() || c.space() < len) return false;
    const size_t n = c.add(reinterpret_cast<const char*>(data), len);
    c.send();
    return n == len;
  }

  void close(uint8_t slot) override { _links[slot].client.close(); }

  void pump(dysonfan::Core& core) override {
    for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
      Link& l = _links[i];
      uint8_t buf[kRing];
      size_t n = 0;
      portENTER_CRITICAL(&l.mux);
      const bool opened = l.opened;
      const bool closed = l.closed;
      l.opened = l.closed = false;
      while (l.tail != l.head && n < sizeof(buf)) {
        buf[n++] = l.ring[l.tail];
        l.tail = static_cast<uint16_t>((l.tail + 1) % kRing);
      }
      portEXIT_CRITICAL(&l.mux);
      if (opened) core.onOpened(i);
      if (n) core.onBytes(i, buf, n);
      if (closed) core.onClosed(i);
    }
  }

 private:
  static void setFlag(void* arg, bool opened) {
    Link* l = static_cast<Link*>(arg);
    portENTER_CRITICAL(&l->mux);
    if (opened) l->opened = true;
    else l->closed = true;
    portEXIT_CRITICAL(&l->mux);
  }

  static void push(Link* l, const uint8_t* data, size_t len) {
    portENTER_CRITICAL(&l->mux);
    for (size_t k = 0; k < len; ++k) {
      const uint16_t next = static_cast<uint16_t>((l->head + 1) % kRing);
      if (next == l->tail) {  // overflow: we only expect a few bytes of acks
        l->closed = true;
        break;
      }
      l->ring[l->head] = data[k];
      l->head = next;
    }
    portEXIT_CRITICAL(&l->mux);
  }

  Link _links[FAN_MAX_SLOTS];
};

constexpr size_t alignUp(size_t n) { return (n + 7u) & ~size_t(7u); }

dysonfan::Core* gCore = nullptr;
AsyncTransport* gTx = nullptr;
FanEventCallback gCb = nullptr;

}  // namespace

namespace DysonFan {

bool begin(const char* clientPrefix) {
  if (gCore) return true;
  const size_t coreBytes = alignUp(sizeof(dysonfan::Core));
  if (!FanCommon::arenaClaim(coreBytes + sizeof(AsyncTransport))) return false;
  uint8_t* p = static_cast<uint8_t*>(FanCommon::arenaPtr());
  gCore = new (p) dysonfan::Core();
  gTx = new (p + coreBytes) AsyncTransport();
  gCore->begin(gTx, clientPrefix);
  gCore->setEventCallback(gCb);
  return true;
}

void end() {
  if (!gCore) return;
  gCore->prepareForSleep();
  gTx->~AsyncTransport();
  gCore->~Core();
  gTx = nullptr;
  gCore = nullptr;
  FanCommon::arenaRelease();
}

void update() {
  if (gCore) gCore->update(millis());
}

void clear() {
  if (gCore) gCore->clear();
}

bool add(uint8_t index, const char* ipStr, const char* serial, const char* productType,
         const char* credential, uint16_t port) {
  if (!gCore) return false;
  IPAddress ip(0, 0, 0, 0);
  if (ipStr && ipStr[0] && !ip.fromString(ipStr)) return false;
  return gCore->add(index, static_cast<uint32_t>(ip), port, serial, productType, credential);
}

bool remove(uint8_t index) {
  return gCore && gCore->remove(index);
}
bool setIp(uint8_t index, const char* ipStr) {
  IPAddress ip;
  if (!gCore || !ipStr || !ip.fromString(ipStr)) return false;
  return gCore->setIp(index, static_cast<uint32_t>(ip));
}

FanMask used() {
  return gCore ? gCore->used() : static_cast<FanMask>(0);
}

bool info(uint8_t index, DysonFanInfo& out) {
  dysonfan::SlotInfo si;
  if (!gCore || !gCore->info(index, si)) return false;
  out.ip = IPAddress(si.ip);
  out.port = si.port;
  strncpy(out.serial, si.serial, sizeof(out.serial) - 1);
  out.serial[sizeof(out.serial) - 1] = '\0';
  strncpy(out.product, si.product, sizeof(out.product) - 1);
  out.product[sizeof(out.product) - 1] = '\0';
  out.used = si.used;
  out.ready = si.ready;
  out.userEnabled = si.userEnabled;
  out.softActive = si.softActive;
  out.lastError = si.lastError;
  out.participation = si.participation;
  out.lastStage = si.lastStage;
  return true;
}

bool connect(uint32_t durationMs) {
  return gCore && gCore->connect(durationMs);
}

bool discover(FanMask slots, uint32_t durationMs) {
  return gCore && gCore->discover(slots, durationMs);
}

void cancel() {
  if (gCore) gCore->cancel();
}

bool connecting() {
  return gCore && gCore->connecting();
}

bool discovering() {
  return gCore && gCore->discovering();
}

void setEnabled(uint8_t index, bool enabled) {
  if (gCore) gCore->setEnabled(index, enabled);
}

void setSoftActive(uint8_t index, bool soft) {
  if (gCore) gCore->setSoftActive(index, soft);
}

FanParticipationState participation(uint8_t index) {
  return gCore ? gCore->participation(index) : FanParticipationState::INACTIVE;
}

FanMask participating() {
  return gCore ? gCore->participating() : static_cast<FanMask>(0);
}

CmdResult setPower(uint8_t index, bool on) {
  return gCore ? gCore->setPower(index, on) : CmdResult::REJECTED;
}

CmdResult setSpeed(uint8_t index, uint8_t pct) {
  return gCore ? gCore->setSpeed(index, pct) : CmdResult::REJECTED;
}

CmdResult handshake(uint8_t index) {
  return gCore ? gCore->handshake(index) : CmdResult::REJECTED;
}

CmdAccept setPowerAll(bool on, Scope scope) {
  return gCore ? gCore->setPowerAll(on, scope) : CmdAccept{CmdResult::REJECTED, 0};
}

CmdAccept setSpeedAll(uint8_t pct, Scope scope) {
  return gCore ? gCore->setSpeedAll(pct, scope) : CmdAccept{CmdResult::REJECTED, 0};
}

bool commandPending() {
  return gCore && gCore->commandPending();
}

bool commandPending(CmdKind kind) {
  return gCore && gCore->commandPending(kind);
}

void prepareForSleep(bool closeSocket) {
  (void)closeSocket;
  if (gCore) gCore->prepareForSleep();
}

void wake() {}

void setEventCallback(FanEventCallback cb) {
  gCb = cb;
  if (gCore) gCore->setEventCallback(cb);
}

}  // namespace DysonFan
