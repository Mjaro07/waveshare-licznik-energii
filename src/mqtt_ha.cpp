#include "mqtt_ha.h"

#include <ESPmDNS.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <mqtt_client.h>

#include <atomic>

#include "config.h"
#include "meter.h"
#include "ota.h"

namespace mqtt_ha {

#ifdef SELFTEST
static const char *TOPICS_FILE = "/selftest_mqtt.txt";
#else
static const char *TOPICS_FILE = "/mqtt_topics.txt";  // co ostatnio zgloszono do HA
#endif

enum Err { E_NONE, E_DNS, E_TCP, E_AUTH, E_REFUSED };

static esp_mqtt_client_handle_t client = nullptr;
static std::atomic<bool> connected{false}, fresh{false};  // fresh: nowe polaczenie, zglos wszystko
static std::atomic<int> lastErr{E_NONE};
static String nodeId;  // np. licznik_a1b2c3

static void onEvent(void *, esp_event_base_t, int32_t id, void *data) {
  auto *e = (esp_mqtt_event_handle_t)data;
  if (id == MQTT_EVENT_CONNECTED) {
    lastErr = E_NONE;
    fresh = true;
    connected = true;
    Serial.println("[mqtt] Polaczono z brokerem");
  } else if (id == MQTT_EVENT_DISCONNECTED) {
    if (connected) Serial.println("[mqtt] Rozlaczono");
    connected = false;
  } else if (id == MQTT_EVENT_ERROR && e->error_handle) {
    if (e->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
      int c = e->error_handle->connect_return_code;
      lastErr = (c == MQTT_CONNECTION_REFUSE_BAD_USERNAME || c == MQTT_CONNECTION_REFUSE_NOT_AUTHORIZED) ? E_AUTH : E_REFUSED;
    } else {
      lastErr = E_TCP;
    }
  }
}

static bool pub(const String &topic, const String &payload, bool retain) {
  return esp_mqtt_client_publish(client, topic.c_str(), payload.c_str(), payload.length(), 0, retain) >= 0;
}

// Identyfikatory zaleza od portu, adresu i rejestru, a nie od nazw: zmiana nazwy
// albo kolejnosci nie tworzy w HA nowych encji i nie gubi historii.
static String devKey(const DeviceCfg &d) { return "p" + String(d.port + 1) + "a" + String(d.addr); }
static String regKey(const RegCfg &r) {
  char b[12];
  snprintf(b, sizeof b, "f%ur%04x", r.fc, r.reg);
  return b;
}
static String devTopic(const DeviceCfg &d, const char *leaf) { return nodeId + "/" + devKey(d) + "/" + leaf; }

static void classify(const RegCfg &r, JsonObject o) {
  struct Map { const char *unit, *cls, *state; };
  static const Map MAP[] = {
      {"V", "voltage", "measurement"},        {"A", "current", "measurement"},
      {"W", "power", "measurement"},          {"kW", "power", "measurement"},
      {"var", "reactive_power", "measurement"}, {"VA", "apparent_power", "measurement"},
      {"Hz", "frequency", "measurement"},     {"Wh", "energy", "total_increasing"},
      {"kWh", "energy", "total_increasing"},  {"MWh", "energy", "total_increasing"},
      {"kvarh", nullptr, "total_increasing"},
      {"kVAh", nullptr, "total_increasing"},  {"Ah", nullptr, "total_increasing"},
      {"°C", "temperature", "measurement"},
  };
  const char *cls = nullptr, *state = "measurement";
  for (const Map &m : MAP)
    if (r.unit == m.unit) {
      cls = m.cls;
      state = m.state;
    }
  if (!r.unit.length() && r.name.startsWith("Współczynnik mocy")) cls = "power_factor";
  if (cls) o["device_class"] = cls;
  o["state_class"] = state;
  if (r.unit.length()) o["unit_of_measurement"] = r.unit;
}

static bool pubConfig(const String &topic, const JsonDocument &d, String &list) {
  if (list.indexOf(topic + "\n") >= 0) return true;  // ten sam rejestr dodany dwa razy
  String s;
  serializeJson(d, s);
  list += topic + "\n";
  return pub(topic, s, true);
}

static bool publishDiscovery(const Config &cfg) {
  const String root = cfg.mqtt.prefix + "/sensor/" + nodeId;
  const String url = "http://" + WiFi.localIP().toString() + "/";
  String list;
  bool ok = true;

  {
    JsonDocument d;
    d["name"] = "Sygnał Wi-Fi";
    d["unique_id"] = nodeId + "_rssi";
    d["state_topic"] = nodeId + "/rssi";
    d["availability_topic"] = nodeId + "/status";
    d["device_class"] = "signal_strength";
    d["state_class"] = "measurement";
    d["unit_of_measurement"] = "dBm";
    d["entity_category"] = "diagnostic";
    JsonObject dev = d["device"].to<JsonObject>();
    dev["identifiers"][0] = nodeId;
    dev["name"] = "Bramka RS485";
    dev["manufacturer"] = "Waveshare";
    dev["model"] = "ESP32-S3-RS485-2CH";
    dev["sw_version"] = FW_VERSION;
    dev["configuration_url"] = url;
    ok &= pubConfig(root + "/rssi/config", d, list);
  }

  for (const DeviceCfg &dc : cfg.devs) {
    const String id = nodeId + "_" + devKey(dc);
    for (const RegCfg &r : dc.regs) {
      const String key = regKey(r);
      JsonDocument d;
      d["name"] = r.name;
      d["unique_id"] = id + "_" + key;
      d["state_topic"] = devTopic(dc, "state");
      d["value_template"] = "{{ value_json." + key + " }}";
      d["suggested_display_precision"] = r.dec;
      classify(r, d.as<JsonObject>());
      d["availability"][0]["topic"] = nodeId + "/status";
      d["availability"][1]["topic"] = devTopic(dc, "status");
      d["availability_mode"] = "all";
      JsonObject dev = d["device"].to<JsonObject>();
      dev["identifiers"][0] = id;
      dev["name"] = dc.name;
      dev["via_device"] = nodeId;
      dev["configuration_url"] = url;
      ok &= pubConfig(root + "/" + devKey(dc) + "_" + key + "/config", d, list);
    }
  }
  if (!ok) return false;

  // Usun z HA to, czego juz nie ma w konfiguracji
  String old;
  if (LittleFS.exists(TOPICS_FILE)) {
    File f = LittleFS.open(TOPICS_FILE, "r");
    old = f.readString();
  }
  if (old == list) return true;
  for (int a = 0, b; (b = old.indexOf('\n', a)) >= 0; a = b + 1) {
    String t = old.substring(a, b);
    if (t.length() && list.indexOf(t + "\n") < 0) ok &= pub(t, "", true);
  }
  if (ok) {
    File f = LittleFS.open(TOPICS_FILE, "w");
    f.print(list);
  }
  return ok;
}

static void stop() {
  if (!client) return;
  if (connected) pub(nodeId + "/status", "offline", true);
  esp_mqtt_client_stop(client);
  esp_mqtt_client_destroy(client);
  client = nullptr;
  connected = false;
}

static bool resolve(const String &host, IPAddress &ip) {
  if (ip.fromString(host)) return true;
  if (host.endsWith(".local")) {
    ip = MDNS.queryHost(host.substring(0, host.length() - 6), 3000);
    return ip != IPAddress();
  }
  return WiFi.hostByName(host.c_str(), ip) == 1;
}

static void start(const MqttCfg &m) {
  IPAddress ip;
  if (!resolve(m.host, ip)) {
    lastErr = E_DNS;
    return;
  }
  // esp-mqtt kopiuje wszystkie teksty w esp_mqtt_client_init()
  const String addr = ip.toString(), will = nodeId + "/status";
  esp_mqtt_client_config_t c = {};
  c.host = addr.c_str();
  c.port = m.port;
  c.transport = MQTT_TRANSPORT_OVER_TCP;
  c.client_id = nodeId.c_str();
  if (m.user.length()) {
    c.username = m.user.c_str();
    c.password = m.pass.c_str();
  }
  c.lwt_topic = will.c_str();
  c.lwt_msg = "offline";
  c.lwt_retain = 1;
  c.keepalive = 30;
  c.out_buffer_size = 2048;
  client = esp_mqtt_client_init(&c);
  if (!client) return;
  esp_mqtt_client_register_event(client, MQTT_EVENT_ANY, onEvent, nullptr);
  esp_mqtt_client_start(client);
}

static void task(void *) {
  String sig;
  uint32_t gen = 0, lastStart = 0, lastRssi = 0, lastUp = 0;
  bool tried = false;
  std::vector<uint32_t> sent;  // numer ostatnio wyslanego odczytu kazdego licznika
  std::vector<int> state;      // -1 nieznany, 0 offline, 1 online
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(200));
    ConfigPtr cfg = config::get();
    const MqttCfg &m = cfg->mqtt;
    String s = String(m.enabled) + "\n" + m.host + "\n" + m.port + "\n" + m.user + "\n" + m.pass;
    if (s != sig) {
      stop();
      sig = s;
      lastErr = E_NONE;
      tried = false;
    }
    if (!m.enabled) continue;
    // Broker mogl zmienic adres IP: po minucie bez polaczenia zacznij od nowa
    if (client && !connected && millis() - lastUp > 60000) stop();
    if (!client) {
      if (WiFi.status() != WL_CONNECTED || (tried && millis() - lastStart < 10000)) continue;
      tried = true;
      start(m);
      lastStart = lastUp = millis();
      continue;
    }
    if (!connected) continue;
    lastUp = millis();

    if (fresh.exchange(false) || gen != cfg->gen) {
      gen = 0;
      if (!publishDiscovery(*cfg) || !pub(nodeId + "/status", "online", true)) {
        fresh = true;
        continue;
      }
      gen = cfg->gen;
      sent.assign(cfg->devs.size(), 0);
      state.assign(cfg->devs.size(), -1);
      lastRssi = millis() - 60000;
    }
    if (millis() - lastRssi >= 60000) {
      lastRssi = millis();
      pub(nodeId + "/rssi", String(WiFi.RSSI()), false);
    }
    for (size_t i = 0; i < cfg->devs.size(); i++) {
      const DeviceCfg &d = cfg->devs[i];
      meter::Snapshot snap;
      if (!meter::snapshot(cfg->gen, i, snap)) break;
      const int now = d.enabled && snap.ok;
      if (state[i] != now && (snap.reads || !d.enabled) && pub(devTopic(d, "status"), now ? "online" : "offline", true))
        state[i] = now;
      if (!now || snap.reads == sent[i]) continue;
      JsonDocument v;
      for (size_t k = 0; k < d.regs.size(); k++) {
        const String key = regKey(d.regs[k]);
        if (isfinite(snap.values[k])) v[key] = snap.values[k];
        else v[key] = nullptr;
      }
      String body;
      serializeJson(v, body);
      if (pub(devTopic(d, "state"), body, false)) sent[i] = snap.reads;
    }
  }
}

void begin() {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char b[20];
  snprintf(b, sizeof b, "licznik_%02x%02x%02x", mac[3], mac[4], mac[5]);
  nodeId = b;
#ifdef SELFTEST
  LittleFS.remove(TOPICS_FILE);  // kazdy test zaczyna od zera
#endif
  xTaskCreatePinnedToCore(task, "mqtt_ha", 8192, nullptr, 2, nullptr, 0);
}

void statusJson(JsonDocument &out) {
  ConfigPtr cfg = config::get();
  JsonObject o = out["mqtt"].to<JsonObject>();
  o["enabled"] = cfg->mqtt.enabled;
  o["connected"] = (bool)connected;
  if (!cfg->mqtt.enabled || connected) return;
  const String at = cfg->mqtt.host + ":" + String(cfg->mqtt.port);
  switch ((int)lastErr) {
    case E_DNS: o["error"] = "Nie znaleziono w sieci adresu " + cfg->mqtt.host; break;
    case E_TCP: o["error"] = "Broker nie odpowiada pod " + at; break;
    case E_AUTH: o["error"] = "Broker odrzucił użytkownika lub hasło"; break;
    case E_REFUSED: o["error"] = "Broker odrzucił połączenie"; break;
  }
}

}  // namespace mqtt_ha
