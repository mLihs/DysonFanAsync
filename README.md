# DysonFanAsync

Version **0.3.0** (requires FanCommon 1.0.0).

Non-blocking control of Dyson Wi-Fi fans over the fan's local MQTT broker
(TCP 1883, no TLS, no cloud at runtime). ESP32 + AsyncTCP. Same API shape as
`SmartMiFanAsync`; shared types and the work arena come from `FanCommon`.

## What you need per fan

| Field | Example | Source |
| --- | --- | --- |
| IP | `192.168.178.171` | router / mDNS `_dyson_mqtt._tcp` |
| Serial (= MQTT user) | `K3G-EU-PNA4034A` | sticker / Dyson account |
| Product type (topic prefix) | `438E` | Dyson account (e.g. opendyson) |
| Local credential | 88 chars, Base64 | Dyson account, or SHA-512+Base64 of the sticker Wi-Fi password |

The prefix in the mDNS service name can differ from the product type (TP09:
`438` vs `438E`). A wrong prefix still gets PUBACK but the fan ignores it.

## Use

```cpp
#include <DysonFanAsync.h>

DysonFan::setEventCallback(onEvent);
DysonFan::begin("hw-a1b2c3d4e5f6");          // client id prefix, ≤ 21 chars
DysonFan::add(0, "192.168.178.171", "K3G-EU-PNA4034A", "438E", cred);
DysonFan::connect();                          // CONNECT_DONE when done
// loop(): DysonFan::update();
DysonFan::setSpeedAll(55);                    // stage 6, GROUP_DONE after PUBACK
DysonFan::setPowerAll(false);
```

Percent → stage: 0 = off, else `ceil(pct/10)` clamped to 1..10. The same stage
is not re-sent while the fan is known to be on (the group reports it ok at once).
Every ON and speed command also sets `auto` and oscillation (`oson`) off, in the
same message: the caller controls the airflow.

No auto-reconnect: on `FAN_ERROR` call `discover(mask)` or `handshake(i)`.
After an IP change (e.g. found again via mDNS) `setIp(i, ip)` keeps serial,
product type and credential, closes an open session; then `discover(mask)`.
`prepareForSleep()` / `end()` send MQTT DISCONNECT.

## Tests

```bash
cd test
c++ -std=c++17 -Wall -Wextra -Werror -I../../FanCommon/src -I../src/internal \
    dyson_core_test.cpp ../src/internal/DysonCore.cpp -o /tmp/dyson_core_test && /tmp/dyson_core_test
```

On device: `examples/DysonSerialControl` against a real fan or Homewind's
`tools/dyson_fake_broker`.
