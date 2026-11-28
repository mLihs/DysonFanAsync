// DysonSerialControl — drive one or more Dyson fans from the serial monitor (115200).
//
//   wifi <ssid> <pass>                         join Wi-Fi
//   add <slot> <ip> <serial> <ptype> <cred> [port]   e.g. add 0 192.168.1.50 K3G-EU-XXXX 438E <88 chars>
//   connect | disc <slot> | hs <slot>          connect all / reconnect slot / handshake slot
//   pct <0-100> | on | off                     group commands (all participating slots)
//   s                                          slot status + heap
//
// The credential is the 88-character local MQTT password (e.g. from opendyson).

#include <Arduino.h>
#include <WiFi.h>
#include <DysonFanAsync.h>

static const char* errName(FanErr e) {
  switch (e) {
    case FanErr::OK: return "OK";
    case FanErr::TIMEOUT: return "TIMEOUT";
    case FanErr::AUTH: return "AUTH";
    case FanErr::UNREACHABLE: return "UNREACHABLE";
    default: return "PROTOCOL";
  }
}

static const char* evName(EventType t) {
  switch (t) {
    case EventType::FAN_READY: return "FAN_READY";
    case EventType::FAN_ERROR: return "FAN_ERROR";
    case EventType::CMD_DONE: return "CMD_DONE";
    case EventType::GROUP_DONE: return "GROUP_DONE";
    case EventType::CONNECT_DONE: return "CONNECT_DONE";
    case EventType::DISCOVERY_DONE: return "DISCOVERY_DONE";
    case EventType::CANCELLED: return "CANCELLED";
    default: return "OTHER";
  }
}

static void onEvent(const EventInfo& ev) {
  Serial.printf("[ev] %s fan=%d seq=%u ok=0x%02x fail=0x%02x err=%s\n", evName(ev.type),
                ev.fanIndex, ev.seq, ev.okMask, ev.failMask, errName(ev.error));
}

static void status() {
  for (uint8_t i = 0; i < FAN_MAX_SLOTS; ++i) {
    DysonFanInfo fi;
    if (!DysonFan::info(i, fi) || !fi.used) continue;
    Serial.printf("slot %u %s %s/%s ready=%d err=%s stage=%u\n", i, fi.ip.toString().c_str(),
                  fi.product, fi.serial, fi.ready, errName(fi.lastError), fi.lastStage);
  }
  Serial.printf("heap free=%u largest=%u arena=%u\n", (unsigned)ESP.getFreeHeap(),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                (unsigned)FanCommon::arenaClaimed());
}

static void handle(char* line) {
  const char* cmd = strtok(line, " ");
  if (!cmd) return;
  if (!strcmp(cmd, "wifi")) {
    const char* ssid = strtok(nullptr, " ");
    const char* pass = strtok(nullptr, "");
    if (ssid && pass) WiFi.begin(ssid, pass);
  } else if (!strcmp(cmd, "add")) {
    const char* slot = strtok(nullptr, " ");
    const char* ip = strtok(nullptr, " ");
    const char* sn = strtok(nullptr, " ");
    const char* pt = strtok(nullptr, " ");
    const char* cred = strtok(nullptr, " ");
    const char* port = strtok(nullptr, " ");
    const bool ok =
        slot && cred && DysonFan::add(atoi(slot), ip, sn, pt, cred, port ? atoi(port) : 1883);
    Serial.printf("add %s\n", ok ? "ok" : "failed");
  } else if (!strcmp(cmd, "connect")) {
    DysonFan::connect();
  } else if (!strcmp(cmd, "disc") || !strcmp(cmd, "hs")) {
    const char* slot = strtok(nullptr, " ");
    if (!slot) return;
    const uint8_t i = atoi(slot);
    if (cmd[0] == 'd') DysonFan::discover(1u << i);
    else DysonFan::handshake(i);
  } else if (!strcmp(cmd, "pct")) {
    const char* v = strtok(nullptr, " ");
    if (v) Serial.printf("seq=%u\n", DysonFan::setSpeedAll(atoi(v)).seq);
  } else if (!strcmp(cmd, "on") || !strcmp(cmd, "off")) {
    Serial.printf("seq=%u\n", DysonFan::setPowerAll(cmd[1] == 'n').seq);
  } else if (!strcmp(cmd, "s")) {
    status();
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  DysonFan::setEventCallback(onEvent);
  Serial.printf("DysonSerialControl %s begin=%d\n", DYSON_FAN_ASYNC_VERSION, DysonFan::begin());
  status();
}

void loop() {
  static char line[200];
  static size_t len = 0;
  while (Serial.available()) {
    const char c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      line[len] = 0;
      handle(line);
      len = 0;
    } else if (len + 1 < sizeof(line)) {
      line[len++] = c;
    }
  }
  static wl_status_t last = WL_IDLE_STATUS;
  if (WiFi.status() != last) {
    last = WiFi.status();
    if (last == WL_CONNECTED) Serial.printf("wifi up %s\n", WiFi.localIP().toString().c_str());
  }
  DysonFan::update();
  delay(1);
}
