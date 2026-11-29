#include "DysonCore.h"

#include <stdio.h>
#include <string.h>

#include "DysonMqtt.h"

namespace dysonfan {

uint8_t pctToStage(uint8_t pct) {
  if (pct == 0) return 0;
  const unsigned s = (pct + 9u) / 10u;
  return static_cast<uint8_t>(s > 10 ? 10 : s);
}

size_t buildStateSet(char* out, size_t cap, uint8_t stage, bool powerOnly) {
  // `time` is not checked by the TP09; a fixed placeholder avoids an SNTP dependency.
  static const char kHead[] =
      "{\"msg\":\"STATE-SET\",\"time\":\"2026-01-01T00:00:00Z\","
      "\"mode-reason\":\"LAPP\",\"data\":{";
  int n;
  if (stage == 0) {
    n = snprintf(out, cap, "%s\"fpwr\":\"OFF\",\"auto\":\"OFF\"}}", kHead);
  } else if (powerOnly) {
    n = snprintf(out, cap, "%s\"fpwr\":\"ON\",\"auto\":\"OFF\",\"oson\":\"OFF\"}}", kHead);
  } else {
    n = snprintf(out, cap, "%s\"fpwr\":\"ON\",\"auto\":\"OFF\",\"oson\":\"OFF\",\"fnsp\":\"%04u\"}}", kHead,
                 static_cast<unsigned>(stage));
  }
  return (n > 0 && static_cast<size_t>(n) < cap) ? static_cast<size_t>(n) : 0;
}

namespace {

void copyStr(char* dst, size_t cap, const char* src) {
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = '\0';
}

bool fits(const char* s, size_t cap) {
  return s && s[0] && strlen(s) < cap;
}

}  // namespace

void Core::begin(Transport* transport, const char* clientPrefix) {
  _tx = transport;
  if (clientPrefix && clientPrefix[0]) copyStr(_clientPrefix, sizeof(_clientPrefix), clientPrefix);
  _groups[kPower].kind = CmdKind::POWER;
  _groups[kSpeed].kind = CmdKind::SPEED;
}

void Core::update(uint32_t nowMs) {
  _now = nowMs;
  if (_tx) _tx->pump(*this);
  tickSlots();
  advanceOp();
  advanceGroup(_groups[kPower], DYSONFAN_POWER_COOLDOWN_MS);
  advanceGroup(_groups[kSpeed], DYSONFAN_SPEED_COOLDOWN_MS);
  while (_evCount > 0) {
    const EventInfo ev = _events[_evHead];
    _evHead = static_cast<uint8_t>((_evHead + 1) % kEventDepth);
    _evCount--;
    if (_cb) _cb(ev);
  }
}

uint8_t Core::allocSeq() {
  if (++_seq == 0) _seq = 1;
  return _seq;
}

uint16_t Core::allocPacketId() {
  if (++_packetId == 0) _packetId = 1;
  return _packetId;
}

EventInfo Core::baseEvent(EventType t, int8_t fan) const {
  EventInfo ev{};
  ev.type = t;
  ev.fanIndex = fan;
  ev.error = FanErr::OK;
  ev.kind = CmdKind::NONE;
  return ev;
}

void Core::emit(const EventInfo& ev) {
  if (_evCount >= kEventDepth) {  // drop the oldest
    _evHead = static_cast<uint8_t>((_evHead + 1) % kEventDepth);
    _evCount--;
  }
  _events[(_evHead + _evCount) % kEventDepth] = ev;
  _evCount++;
}

// ---------------------------------------------------------------- slots

void Core::clear() {
  prepareForSleep();
  for (Slot& s : _slots) s = Slot{};
}

bool Core::add(uint8_t i, uint32_t ip, uint16_t port, const char* serial,
               const char* product, const char* cred) {
  if (i >= FAN_MAX_SLOTS || !fits(serial, kSerialMax) || !fits(product, kProductMax) ||
      !fits(cred, kCredMax)) {
    return false;
  }
  if (_slots[i].used) remove(i);
  Slot& s = _slots[i];
  s = Slot{};
  s.used = true;
  s.enabled = true;
  s.lastError = FanErr::OK;
  s.ip = ip;
  s.port = port ? port : 1883;
  copyStr(s.serial, sizeof(s.serial), serial);
  copyStr(s.product, sizeof(s.product), product);
  copyStr(s.cred, sizeof(s.cred), cred);
  s.lastStage = kStageUnknown;
  s.lastPower = kStageUnknown;
  return true;
}

bool Core::remove(uint8_t i) {
  if (i >= FAN_MAX_SLOTS || !_slots[i].used) return false;
  if (_slots[i].conn == Conn::Ready) {
    uint8_t pkt[2];
    sendRaw(i, pkt, dysonmqtt::buildDisconnect(pkt, sizeof(pkt)));
  }
  closeSlot(i, FanErr::OK, false);
  _slots[i] = Slot{};
  return true;
}

bool Core::setIp(uint8_t i, uint32_t ip) {
  if (i >= FAN_MAX_SLOTS || !_slots[i].used || ip == 0) return false;
  Slot& s = _slots[i];
  if (s.ip == ip) return true;
  if (s.conn == Conn::Ready) {
    uint8_t pkt[2];
    sendRaw(i, pkt, dysonmqtt::buildDisconnect(pkt, sizeof(pkt)));
  }
  closeSlot(i, s.lastError, false);
  s.ip = ip;
  return true;
}

FanMask Core::used() const {
  FanMask m = 0;
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    if (_slots[i].used) m = static_cast<FanMask>(m | slotBit(i));
  }
  return m;
}

bool Core::info(uint8_t i, SlotInfo& out) const {
  if (i >= FAN_MAX_SLOTS) return false;
  const Slot& s = _slots[i];
  out = SlotInfo{};
  out.ip = s.ip;
  out.port = s.port;
  copyStr(out.serial, sizeof(out.serial), s.serial);
  copyStr(out.product, sizeof(out.product), s.product);
  out.used = s.used;
  out.ready = s.conn == Conn::Ready;
  out.userEnabled = s.enabled;
  out.softActive = s.softActive;
  out.lastError = s.lastError;
  out.participation = participation(i);
  out.lastStage = s.lastStage;
  return true;
}

void Core::setEnabled(uint8_t i, bool enabled) {
  if (i < FAN_MAX_SLOTS && _slots[i].used) _slots[i].enabled = enabled;
}

void Core::setSoftActive(uint8_t i, bool soft) {
  if (i < FAN_MAX_SLOTS) _slots[i].softActive = soft;
}

FanParticipationState Core::participation(uint8_t i) const {
  if (i >= FAN_MAX_SLOTS || !_slots[i].used || !_slots[i].enabled) {
    return FanParticipationState::INACTIVE;
  }
  const Slot& s = _slots[i];
  if (s.lastError != FanErr::OK && !s.softActive) return FanParticipationState::ERROR;
  return FanParticipationState::ACTIVE;
}

FanMask Core::participating() const {
  FanMask m = 0;
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    if (participation(i) == FanParticipationState::ACTIVE) m = static_cast<FanMask>(m | slotBit(i));
  }
  return m;
}

FanMask Core::scopeMask(Scope scope) const {
  return scope == Scope::ALL ? used() : participating();
}

// ---------------------------------------------------------------- connection

bool Core::startOpen(uint8_t i) {
  Slot& s = _slots[i];
  if (!s.used || s.ip == 0 || !_tx) {
    s.lastError = FanErr::UNREACHABLE;
    return false;
  }
  if (s.conn != Conn::Idle) return true;
  s.rxLen = 0;
  s.conn = Conn::Opening;
  s.connStartMs = _now;
  if (!_tx->open(i, s.ip, s.port)) {
    s.conn = Conn::Idle;
    s.lastError = FanErr::UNREACHABLE;
    return false;
  }
  return true;
}

void Core::onOpened(uint8_t i) {
  if (i >= FAN_MAX_SLOTS || _slots[i].conn != Conn::Opening) return;
  Slot& s = _slots[i];
  char clientId[kClientIdMax];
  snprintf(clientId, sizeof(clientId), "%s-%u", _clientPrefix, static_cast<unsigned>(i));
  uint8_t pkt[200];
  const size_t n =
      dysonmqtt::buildConnect(pkt, sizeof(pkt), clientId, s.serial, s.cred, DYSONFAN_KEEPALIVE_S);
  s.lastRxMs = _now;
  if (!n || !sendRaw(i, pkt, n)) {
    closeSlot(i, FanErr::PROTOCOL, true);
    return;
  }
  s.conn = Conn::WaitConnack;
}

void Core::onBytes(uint8_t i, const uint8_t* data, size_t len) {
  if (i >= FAN_MAX_SLOTS || _slots[i].conn == Conn::Idle) return;
  Slot& s = _slots[i];
  size_t off = 0;
  while (off < len) {
    const size_t room = kRxMax - s.rxLen;
    if (room == 0) {
      closeSlot(i, FanErr::PROTOCOL, true);
      return;
    }
    const size_t n = (len - off < room) ? len - off : room;
    memcpy(s.rx + s.rxLen, data + off, n);
    s.rxLen = static_cast<uint8_t>(s.rxLen + n);
    off += n;
    for (;;) {
      dysonmqtt::RxEvent ev;
      const size_t used = dysonmqtt::poll(s.rx, s.rxLen, ev);
      if (!used) break;
      s.lastRxMs = _now;
      uint8_t pkt[kRxMax];
      memcpy(pkt, s.rx, used);
      memmove(s.rx, s.rx + used, s.rxLen - used);
      s.rxLen = static_cast<uint8_t>(s.rxLen - used);
      handlePacket(i, pkt, used);
      if (s.conn == Conn::Idle) return;
    }
  }
}

void Core::handlePacket(uint8_t i, const uint8_t* pkt, size_t len) {
  Slot& s = _slots[i];
  dysonmqtt::RxEvent ev;
  dysonmqtt::poll(pkt, len, ev);
  if (ev.kind == dysonmqtt::RxKind::ConnAck) {
    if (s.conn != Conn::WaitConnack) return;
    if (ev.connackCode != 0) {
      const bool auth = ev.connackCode == 4 || ev.connackCode == 5;
      closeSlot(i, auth ? FanErr::AUTH : FanErr::PROTOCOL, true);
      return;
    }
    s.conn = Conn::Ready;
    s.lastError = FanErr::OK;
    s.lastStage = kStageUnknown;
    s.lastPower = kStageUnknown;
    s.lastTxMs = _now;
    EventInfo r = baseEvent(EventType::FAN_READY, static_cast<int8_t>(i));
    r.ok = true;
    emit(r);
    if (s.handshakePending) {
      s.handshakePending = false;
      EventInfo h = baseEvent(EventType::CMD_DONE, static_cast<int8_t>(i));
      h.kind = CmdKind::HANDSHAKE;
      h.ok = true;
      emit(h);
    }
  } else if (ev.kind == dysonmqtt::RxKind::PubAck) {
    for (uint8_t k = 0; k < kKinds; ++k) {
      if (s.pend[k].id != 0 && s.pend[k].id == ev.packetId) resolve(i, k, true);
    }
  }
}

void Core::onClosed(uint8_t i) {
  if (i >= FAN_MAX_SLOTS || _slots[i].conn == Conn::Idle) return;
  closeSlot(i, FanErr::UNREACHABLE, true);
}

void Core::closeSlot(uint8_t i, FanErr err, bool notify) {
  Slot& s = _slots[i];
  const bool wasReady = s.conn == Conn::Ready;
  if (s.conn != Conn::Idle && _tx) _tx->close(i);
  s.conn = Conn::Idle;
  s.rxLen = 0;
  s.lastError = err;
  failPending(i);
  if (s.handshakePending) {
    s.handshakePending = false;
    EventInfo h = baseEvent(EventType::CMD_DONE, static_cast<int8_t>(i));
    h.kind = CmdKind::HANDSHAKE;
    h.error = err;
    emit(h);
  }
  if (notify && (wasReady || err != FanErr::OK)) {
    EventInfo e = baseEvent(EventType::FAN_ERROR, static_cast<int8_t>(i));
    e.error = err;
    emit(e);
  }
}

void Core::failPending(uint8_t i) {
  for (uint8_t k = 0; k < kKinds; ++k) {
    if (_slots[i].pend[k].id != 0) resolve(i, k, false);
  }
}

bool Core::sendRaw(uint8_t i, const uint8_t* data, size_t len) {
  if (!_tx || len == 0 || !_tx->send(i, data, len)) return false;
  _slots[i].lastTxMs = _now;
  return true;
}

void Core::tickSlots() {
  const uint32_t keepaliveMs = static_cast<uint32_t>(DYSONFAN_KEEPALIVE_S) * 1000u;
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    Slot& s = _slots[i];
    if (!s.used || s.conn == Conn::Idle) continue;
    if (s.conn != Conn::Ready) {
      if (_now - s.connStartMs >= DYSONFAN_CONNECT_TIMEOUT_MS) {
        closeSlot(i, s.conn == Conn::Opening ? FanErr::UNREACHABLE : FanErr::TIMEOUT, true);
      }
      continue;
    }
    bool ackLate = false;
    for (const Pending& p : s.pend) {
      if (p.id != 0 && _now - p.sentMs >= DYSONFAN_CMD_TIMEOUT_MS) ackLate = true;
    }
    if (ackLate || _now - s.lastRxMs >= keepaliveMs + keepaliveMs / 2) {
      closeSlot(i, FanErr::TIMEOUT, true);
      continue;
    }
    if (_now - s.lastTxMs >= keepaliveMs - keepaliveMs / 6) {
      uint8_t pkt[2];
      if (!sendRaw(i, pkt, dysonmqtt::buildPingReq(pkt, sizeof(pkt)))) {
        closeSlot(i, FanErr::UNREACHABLE, true);
      }
    }
  }
}

// ---------------------------------------------------------------- commands

int Core::publish(uint8_t i, uint8_t k, uint8_t value, bool group) {
  Slot& s = _slots[i];
  if (s.conn != Conn::Ready || s.pend[k].id != 0) return -1;
  if (k == kSpeed && value != 0 && s.lastPower == 1 && s.lastStage == value) return 0;
  char topic[kProductMax + kSerialMax + 10];
  snprintf(topic, sizeof(topic), "%s/%s/command", s.product, s.serial);
  char payload[192];
  const bool on = value != 0;
  const size_t pn = (k == kPower) ? buildStateSet(payload, sizeof(payload), on ? 1 : 0, on)
                                  : buildStateSet(payload, sizeof(payload), value, false);
  if (!pn) return -1;
  const uint16_t id = allocPacketId();
  uint8_t pkt[256];
  const size_t n = dysonmqtt::buildPublishQos1(pkt, sizeof(pkt), topic, payload, id);
  if (!n) return -1;
  if (!sendRaw(i, pkt, n)) {
    closeSlot(i, FanErr::UNREACHABLE, true);
    return -1;
  }
  s.pend[k] = Pending{id, group, value, _now};
  return 1;
}

void Core::resolve(uint8_t i, uint8_t k, bool ok) {
  Slot& s = _slots[i];
  const Pending p = s.pend[k];
  s.pend[k] = Pending{};
  if (ok) {
    s.lastError = FanErr::OK;
    if (k == kPower || p.value == 0) {
      s.lastPower = p.value != 0 ? 1 : 0;
    } else {
      s.lastPower = 1;
      s.lastStage = p.value;
    }
  }
  if (p.group) {
    Group& g = _groups[k];
    if (g.active && (g.pending & slotBit(i))) {
      g.pending = static_cast<FanMask>(g.pending & ~slotBit(i));
      if (ok) g.ok = static_cast<FanMask>(g.ok | slotBit(i));
      else g.fail = static_cast<FanMask>(g.fail | slotBit(i));
    }
    return;
  }
  EventInfo ev = baseEvent(EventType::CMD_DONE, static_cast<int8_t>(i));
  ev.kind = k == kPower ? CmdKind::POWER : CmdKind::SPEED;
  ev.ok = ok;
  ev.error = ok ? FanErr::OK : s.lastError;
  emit(ev);
}

CmdResult Core::setPower(uint8_t i, bool on) {
  if (i >= FAN_MAX_SLOTS || !_slots[i].used || _slots[i].pend[kPower].id != 0) {
    return CmdResult::REJECTED;
  }
  const int r = publish(i, kPower, on ? 1 : 0, false);
  if (r <= 0) {
    EventInfo ev = baseEvent(EventType::CMD_DONE, static_cast<int8_t>(i));
    ev.kind = CmdKind::POWER;
    ev.ok = r == 0;
    ev.error = r == 0 ? FanErr::OK : FanErr::UNREACHABLE;
    emit(ev);
  }
  return CmdResult::QUEUED;
}

CmdResult Core::setSpeed(uint8_t i, uint8_t pct) {
  if (i >= FAN_MAX_SLOTS || !_slots[i].used || _slots[i].pend[kSpeed].id != 0) {
    return CmdResult::REJECTED;
  }
  const int r = publish(i, kSpeed, pctToStage(pct), false);
  if (r <= 0) {
    EventInfo ev = baseEvent(EventType::CMD_DONE, static_cast<int8_t>(i));
    ev.kind = CmdKind::SPEED;
    ev.ok = r == 0;
    ev.error = r == 0 ? FanErr::OK : FanErr::UNREACHABLE;
    emit(ev);
  }
  return CmdResult::QUEUED;
}

CmdResult Core::handshake(uint8_t i) {
  if (i >= FAN_MAX_SLOTS || !_slots[i].used) return CmdResult::REJECTED;
  Slot& s = _slots[i];
  if (s.conn == Conn::Ready) {
    EventInfo ev = baseEvent(EventType::CMD_DONE, static_cast<int8_t>(i));
    ev.kind = CmdKind::HANDSHAKE;
    ev.ok = true;
    emit(ev);
    return CmdResult::QUEUED;
  }
  s.handshakePending = true;
  if (s.conn == Conn::Idle && !startOpen(i)) {
    s.handshakePending = false;
    EventInfo ev = baseEvent(EventType::CMD_DONE, static_cast<int8_t>(i));
    ev.kind = CmdKind::HANDSHAKE;
    ev.error = s.lastError;
    emit(ev);
  }
  return CmdResult::QUEUED;
}

CmdAccept Core::setPowerAll(bool on, Scope scope) {
  return queueGroup(_groups[kPower], CmdKind::POWER, on ? 1 : 0, scope);
}

CmdAccept Core::setSpeedAll(uint8_t pct, Scope scope) {
  return queueGroup(_groups[kSpeed], CmdKind::SPEED, pctToStage(pct), scope);
}

CmdAccept Core::queueGroup(Group& g, CmdKind kind, uint8_t value, Scope scope) {
  CmdAccept acc{CmdResult::REJECTED, 0};
  if (!_tx) return acc;
  const uint32_t cooldown =
      kind == CmdKind::POWER ? DYSONFAN_POWER_COOLDOWN_MS : DYSONFAN_SPEED_COOLDOWN_MS;
  const bool cooling = g.started && _now - g.lastStartMs < cooldown;
  if (g.active || cooling) {
    if (!g.hasNext) {
      g.hasNext = true;
      g.nextSeq = allocSeq();
    }
    g.nextValue = value;
    g.nextScope = scope;
    acc.result = CmdResult::QUEUED;
    acc.seq = g.nextSeq;
    return acc;
  }
  const uint8_t seq = allocSeq();
  startGroup(g, value, scope, seq);
  acc.result = CmdResult::STARTED;
  acc.seq = seq;
  return acc;
}

void Core::startGroup(Group& g, uint8_t value, Scope scope, uint8_t seq) {
  g.active = true;
  g.started = true;
  g.value = value;
  g.seq = seq;
  g.lastStartMs = _now;
  g.ok = g.fail = g.pending = 0;
  const uint8_t k = kindIdx(g.kind);
  const FanMask mask = scopeMask(scope);
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    if (!(mask & slotBit(i))) continue;
    const int r = publish(i, k, value, true);
    if (r > 0) g.pending = static_cast<FanMask>(g.pending | slotBit(i));
    else if (r == 0) g.ok = static_cast<FanMask>(g.ok | slotBit(i));
    else g.fail = static_cast<FanMask>(g.fail | slotBit(i));
  }
}

void Core::advanceGroup(Group& g, uint32_t cooldownMs) {
  if (!g.active) {
    if (g.hasNext && _now - g.lastStartMs >= cooldownMs) {
      g.hasNext = false;
      startGroup(g, g.nextValue, g.nextScope, g.nextSeq);
    }
    return;
  }
  if (g.pending) return;  // per-slot ack timeout closes the slot and fails it
  g.active = false;
  EventInfo ev = baseEvent(EventType::GROUP_DONE, -1);
  ev.kind = g.kind;
  ev.seq = g.seq;
  ev.okMask = g.ok;
  ev.failMask = g.fail;
  ev.allOk = g.fail == 0;
  ev.anyOk = g.ok != 0;
  ev.ok = ev.allOk;
  emit(ev);
}

bool Core::commandPending() const {
  return commandPending(CmdKind::POWER) || commandPending(CmdKind::SPEED) ||
         commandPending(CmdKind::HANDSHAKE);
}

bool Core::commandPending(CmdKind kind) const {
  if (kind == CmdKind::NONE) return false;
  if (kind == CmdKind::HANDSHAKE) {
    for (const Slot& s : _slots) {
      if (s.handshakePending) return true;
    }
    return false;
  }
  const uint8_t k = kindIdx(kind);
  if (_groups[k].active || _groups[k].hasNext) return true;
  for (const Slot& s : _slots) {
    if (s.pend[k].id != 0) return true;
  }
  return false;
}

// ---------------------------------------------------------------- connect ops

bool Core::connect(uint32_t durationMs) {
  FanMask mask = 0;
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    if (_slots[i].used && _slots[i].enabled) mask = static_cast<FanMask>(mask | slotBit(i));
  }
  return beginOp(mask, false, durationMs);
}

bool Core::discover(FanMask slots, uint32_t durationMs) {
  return beginOp(static_cast<FanMask>(slots & used()), true, durationMs);
}

bool Core::beginOp(FanMask mask, bool discovery, uint32_t durationMs) {
  if (_op.active || !_tx) return false;
  _op = Op{true, discovery, mask, _now, durationMs};
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    if (mask & slotBit(i)) startOpen(i);
  }
  return true;
}

void Core::advanceOp() {
  if (!_op.active) return;
  FanMask ok = 0;
  bool busy = false;
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    if (!(_op.mask & slotBit(i))) continue;
    const Conn c = _slots[i].conn;
    if (c == Conn::Ready) ok = static_cast<FanMask>(ok | slotBit(i));
    else if (c != Conn::Idle) busy = true;
  }
  if (busy && _now - _op.startMs < _op.durationMs) return;
  _op.active = false;
  EventInfo ev = baseEvent(_op.discovery ? EventType::DISCOVERY_DONE : EventType::CONNECT_DONE, -1);
  ev.okMask = ok;
  ev.failMask = static_cast<FanMask>(_op.mask & ~ok);
  ev.allOk = ev.failMask == 0;
  ev.anyOk = ok != 0;
  ev.ok = ev.anyOk;
  emit(ev);
}

void Core::cancel() {
  for (Group& g : _groups) {
    g.active = false;
    g.hasNext = false;
    g.pending = 0;
  }
  _op.active = false;
  emit(baseEvent(EventType::CANCELLED, -1));
}

void Core::prepareForSleep() {
  for (Group& g : _groups) {
    g.active = false;
    g.hasNext = false;
    g.pending = 0;
  }
  _op.active = false;
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    if (!_slots[i].used) continue;
    if (_slots[i].conn == Conn::Ready) {
      uint8_t pkt[2];
      sendRaw(i, pkt, dysonmqtt::buildDisconnect(pkt, sizeof(pkt)));
    }
    closeSlot(i, FanErr::OK, false);
  }
}

}  // namespace dysonfan
