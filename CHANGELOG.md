# Changelog

## [0.3.0] - 2026-11-29

### Changed
- ON and speed commands also send `"oson":"OFF"` (oscillation off) in the same STATE-SET, like `auto` OFF; no extra message. OFF is unchanged.

## [0.2.0] - 2026-11-29

### Added
- `setIp(index, ip)`: new address for a used slot; serial, product type and credential stay, an open session gets MQTT DISCONNECT and is closed; then `discover()`. For IP recovery (mDNS / router DNS) in Homewind. Host test `testSetIp`.

## [0.1.0] - 2026-11-28

### Added
- `DysonFan` API in the shape of `SmartMiFan`: slots, `connect` / `discover` / `handshake`, `setPower(All)` / `setSpeed(All)` with `Scope`, `commandPending`, `FanCommon` events (`FAN_READY`, `FAN_ERROR`, `CMD_DONE`, `GROUP_DONE`, `CONNECT_DONE`, `DISCOVERY_DONE`, `CANCELLED`).
- Minimal MQTT 3.1.1 (CONNECT with clean session, PUBLISH QoS 1, PINGREQ, DISCONNECT); `GROUP_DONE` / `CMD_DONE` after PUBACK.
- Percent → stage 0–10; same stage is not re-sent (immediate ok) while the fan is known to be on.
- Keepalive 30 s; missing PUBACK (3 s) or rx (45 s) closes the session with `FanErr::TIMEOUT`.
- State and AsyncTCP clients live in the `FanCommon` arena (`begin()` / `end()`).
- Host test `test/dyson_core_test.cpp`; example `DysonSerialControl`.
