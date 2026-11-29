#pragma once

/**
 * Non-blocking Dyson fan control over the fan's local MQTT broker (TCP 1883).
 *
 * One TCP/MQTT session per slot. AsyncTCP callbacks only queue bytes; all
 * protocol work runs in update(). State lives in FanCommon's arena, claimed in
 * begin() and released in end(). No auto-reconnect: call connect() / discover()
 * / handshake() (Homewind's FanController recovery does this).
 *
 * Credentials: user = serial, password = 88-char local credential, topic
 * prefix = product type from the Dyson account (e.g. "438E"); the prefix in the
 * mDNS name can differ and is not usable.
 */

#include <Arduino.h>
#include <FanCommon.h>

#define DYSON_FAN_ASYNC_VERSION "0.3.0"
#define DYSON_FAN_ASYNC_VERSION_MAJOR 0
#define DYSON_FAN_ASYNC_VERSION_MINOR 3
#define DYSON_FAN_ASYNC_VERSION_PATCH 0

struct DysonFanInfo {
  IPAddress ip;
  uint16_t port;
  char serial[24];
  char product[8];
  bool used;
  bool ready;
  bool userEnabled;
  bool softActive;
  FanErr lastError;
  FanParticipationState participation;
  uint8_t lastStage;  // 0..10, 255 = unknown
};

namespace DysonFan {

/** `clientPrefix` ≤ 21 chars; client id = "<prefix>-<slot>" (e.g. "hw-a1b2c3d4e5f6-0"). */
bool begin(const char* clientPrefix = nullptr);
void end();
void update();

void clear();
bool add(uint8_t index, const char* ipStr, const char* serial, const char* productType,
         const char* credential, uint16_t port = 1883);
bool remove(uint8_t index);
/** New IP for a used slot (serial, product type, credential kept); closes an open session. Then discover(). */
bool setIp(uint8_t index, const char* ipStr);
FanMask used();
bool info(uint8_t index, DysonFanInfo& out);

bool connect(uint32_t durationMs = 5000);
bool discover(FanMask slots, uint32_t durationMs = 5000);
void cancel();
bool connecting();
bool discovering();

void setEnabled(uint8_t index, bool enabled);
void setSoftActive(uint8_t index, bool soft);
FanParticipationState participation(uint8_t index);
FanMask participating();

CmdResult setPower(uint8_t index, bool on);
/** Percent → stage: 0 = off, else ceil(pct/10) clamped to 1..10. */
CmdResult setSpeed(uint8_t index, uint8_t pct);
/** Connects the slot if needed; CMD_DONE(HANDSHAKE) reports the result. */
CmdResult handshake(uint8_t index);
CmdAccept setPowerAll(bool on, Scope scope = Scope::PARTICIPATING);
CmdAccept setSpeedAll(uint8_t pct, Scope scope = Scope::PARTICIPATING);
bool commandPending();
bool commandPending(CmdKind kind);

/** Sends MQTT DISCONNECT and closes all sessions. */
void prepareForSleep(bool closeSocket = true);
void wake();

void setEventCallback(FanEventCallback cb);

}  // namespace DysonFan
