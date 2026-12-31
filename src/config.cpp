#include "config.h"

#include <LittleFS.h>

#include <mutex>

#include "meter.h"

namespace config {

#ifdef SELFTEST
static const char *PATH = "/selftest.json";
static const char *TMP = "/selftest.tmp";
#else
static const char *PATH = "/config.json";
static const char *TMP = "/config.tmp";
#endif

static std::mutex mtx;      // chroni `current`
static std::mutex saveMtx;  // jeden zapis naraz
static ConfigPtr current = std::make_shared<Config>();

ConfigPtr get() {
  std::lock_guard<std::mutex> l(mtx);
  return current;
}

static void publish(std::shared_ptr<Config> c) {
  c->gen = get()->gen + 1;
  meter::prepare(*c);
  {
    std::lock_guard<std::mutex> l(mtx);
    current = c;
  }
  meter::wake();
}

static bool validHost(const String &h) {
  if (h.length() < 1 || h.length() > 32 || h[0] == '-' || h[h.length() - 1] == '-') return false;
  for (char ch : h)
    if (!isalnum((unsigned char)ch) && ch != '-') return false;
  return true;
}

// ArduinoJson trzyma krotkie liczby jako float: 0.01 wraca jako 0.00999999977.
// Dla takich wartosci odtwarzamy dokladny zapis dziesietny.
static double exactDouble(double v) {
  if ((double)(float)v != v) return v;
  char b[32];
  snprintf(b, sizeof b, "%.7g", v);
  return strtod(b, nullptr);
}

static String parse(JsonVariantConst in, const Config &old, Config &c) {
  if (!in.is<JsonObjectConst>()) return "Nieprawidłowy format konfiguracji";
  c.ssid = in["ssid"] | "";
  c.host = in["host"] | "licznik";
  c.host.toLowerCase();
  c.pass = in["pass"].is<const char *>() ? in["pass"].as<String>()
                                         : (c.ssid == old.ssid ? old.pass : String());
  c.apPass = in["apPass"].is<const char *>() ? in["apPass"].as<String>() : old.apPass;
  c.adminPass = in["adminPass"].is<const char *>() ? in["adminPass"].as<String>() : old.adminPass;
  if (c.ssid.length() > 32) return "Nazwa sieci Wi-Fi jest za długa (maks. 32 znaki)";
  if (c.pass.length() && (c.pass.length() < 8 || c.pass.length() > 63))
    return "Hasło Wi-Fi musi mieć od 8 do 63 znaków";
  if (c.apPass.length() < 8 || c.apPass.length() > 63)
    return "Hasło sieci awaryjnej musi mieć od 8 do 63 znaków";
  if (c.adminPass.length() > 64) return "Hasło do konfiguracji jest za długie (maks. 64 znaki)";
  if (!validHost(c.host)) return "Nazwa w sieci: tylko litery bez polskich znaków, cyfry i myślnik";

  int interval = in["intervalS"] | 5;
  if (interval < 1 || interval > 3600) return "Odstęp między odczytami: od 1 do 3600 s";
  c.intervalS = interval;

  for (int i = 0; i < NUM_PORTS; i++) {
    JsonVariantConst p = in["ports"][i];
    uint32_t baud = p["baud"] | 9600;
    String par = p["parity"] | "N";
    int stop = p["stop"] | 1;
    int to = p["timeoutMs"] | 300;
    String where = "Port " + String(i + 1) + ": ";
    if (baud < 1200 || baud > 115200) return where + "prędkość od 1200 do 115200";
    if (par != "N" && par != "E" && par != "O") return where + "nieznana parzystość";
    if (stop != 1 && stop != 2) return where + "bity stopu 1 albo 2";
    if (to < 50 || to > 5000) return where + "limit czasu od 50 do 5000 ms";
    c.port[i].baud = baud;
    c.port[i].parity = par[0];
    c.port[i].stop = stop;
    c.port[i].timeoutMs = to;
  }

  c.mqtt = old.mqtt;
  JsonVariantConst m = in["mqtt"];
  if (m.is<JsonObjectConst>()) {
    MqttCfg &q = c.mqtt;
    q.enabled = m["enabled"] | false;
    q.host = m["host"] | "";
    q.user = m["user"] | "";
    q.prefix = m["prefix"] | "homeassistant";
    int port = m["port"] | 1883;
    q.host.trim();
    if (q.enabled && !q.host.length()) return "MQTT: podaj adres brokera";
    if (q.host.length() > 64 || q.host.indexOf(' ') >= 0 || q.host.indexOf('/') >= 0)
      return "MQTT: podaj sam adres brokera, bez http:// i ukośników";
    if (port < 1 || port > 65535) return "MQTT: port od 1 do 65535";
    if (q.user.length() > 64) return "MQTT: nazwa użytkownika jest za długa";
    if (!q.prefix.length() || q.prefix.length() > 32 || q.prefix.indexOf('#') >= 0 || q.prefix.indexOf('+') >= 0 ||
        q.prefix.indexOf(' ') >= 0)
      return "MQTT: nieprawidłowy prefiks wykrywania";
    q.port = port;
    if (m["pass"].is<const char *>()) {
      q.pass = m["pass"].as<String>();
    } else if (old.mqtt.pass.length() && (q.host != old.mqtt.host || q.port != old.mqtt.port)) {
      // Zapisane haslo nie moze trafic do innego serwera bez wiedzy uzytkownika
      return "MQTT: po zmianie adresu brokera wpisz ponownie hasło";
    }
    if (q.pass.length() > 128) return "MQTT: hasło jest za długie";
  }

  JsonArrayConst devs = in["devices"];
  if (devs.size() > MAX_DEVICES) return "Za dużo liczników (maks. " + String(MAX_DEVICES) + ")";
  size_t points = 0;
  for (JsonVariantConst d : devs) {
    DeviceCfg dc;
    dc.name = d["name"] | "";
    dc.enabled = d["enabled"] | true;
    int port = d["port"] | 1, addr = d["addr"] | 0;
    if (!dc.name.length() || dc.name.length() > 48) return "Licznik musi mieć nazwę (maks. 48 bajtów)";
    String where = dc.name + ": ";
    if (port < 1 || port > NUM_PORTS) return where + "nieprawidłowy port";
    if (addr < 1 || addr > 247) return where + "adres Modbus od 1 do 247";
    dc.port = port - 1;
    dc.addr = addr;
    for (JsonVariantConst r : d["regs"].as<JsonArrayConst>()) {
      RegCfg rc;
      rc.name = r["name"] | "";
      rc.unit = r["unit"] | "";
      int fc = r["fc"] | 0, reg = r["reg"] | -1, dec = r["dec"] | 2;
      rc.scale = exactDouble(r["scale"] | 1.0);
      if (!rc.name.length() || rc.name.length() > 48) return where + "pomiar musi mieć nazwę (maks. 48 bajtów)";
      if (rc.unit.length() > 12) return where + rc.name + ": jednostka jest za długa";
      if (fc != 3 && fc != 4) return where + rc.name + ": funkcja musi być 3 albo 4";
      if (reg < 0 || reg > 65535) return where + rc.name + ": rejestr od 0 do 65535";
      if (!modbus::typeFromName(r["type"] | "", &rc.type)) return where + rc.name + ": nieznany typ danych";
      if (!isfinite(rc.scale) || rc.scale == 0) return where + rc.name + ": mnożnik nie może być zerem";
      if (dec < 0 || dec > 6) return where + rc.name + ": miejsca po przecinku od 0 do 6";
      rc.fc = fc;
      rc.reg = reg;
      rc.dec = dec;
      dc.regs.push_back(rc);
    }
    if (dc.regs.empty()) return where + "dodaj co najmniej jeden pomiar";
    points += dc.regs.size();
    c.devs.push_back(std::move(dc));
  }
  if (points > MAX_POINTS) return "Za dużo pomiarów łącznie (maks. " + String(MAX_POINTS) + ")";
  return "";
}

void toJson(const Config &c, JsonDocument &out, bool withSecrets) {
  out["ssid"] = c.ssid;
  out["host"] = c.host;
  if (withSecrets) {
    out["pass"] = c.pass;
    out["apPass"] = c.apPass;
    out["adminPass"] = c.adminPass;
  } else {
    out["passSet"] = c.pass.length() > 0;
    out["adminPassSet"] = c.adminPass.length() > 0;
  }
  out["intervalS"] = c.intervalS;
  JsonObject m = out["mqtt"].to<JsonObject>();
  m["enabled"] = c.mqtt.enabled;
  m["host"] = c.mqtt.host;
  m["port"] = c.mqtt.port;
  m["user"] = c.mqtt.user;
  m["prefix"] = c.mqtt.prefix;
  if (withSecrets) m["pass"] = c.mqtt.pass;
  else m["passSet"] = c.mqtt.pass.length() > 0;
  JsonArray ports = out["ports"].to<JsonArray>();
  for (const PortCfg &p : c.port) {
    JsonObject o = ports.add<JsonObject>();
    o["baud"] = p.baud;
    o["parity"] = String(p.parity);
    o["stop"] = p.stop;
    o["timeoutMs"] = p.timeoutMs;
  }
  JsonArray devs = out["devices"].to<JsonArray>();
  for (const DeviceCfg &d : c.devs) {
    JsonObject o = devs.add<JsonObject>();
    o["name"] = d.name;
    o["port"] = d.port + 1;
    o["addr"] = d.addr;
    o["enabled"] = d.enabled;
    JsonArray regs = o["regs"].to<JsonArray>();
    for (const RegCfg &r : d.regs) {
      JsonObject q = regs.add<JsonObject>();
      q["name"] = r.name;
      q["unit"] = r.unit;
      q["fc"] = r.fc;
      q["reg"] = r.reg;
      q["type"] = modbus::typeName(r.type);
      q["scale"] = r.scale;
      q["dec"] = r.dec;
    }
  }
}

static bool save(const Config &c) {
  JsonDocument doc;
  toJson(c, doc, true);
  if (doc.overflowed()) return false;
  File f = LittleFS.open(TMP, "w");
  if (!f) return false;
  String s;  // jeden duzy zapis: strumieniowanie do LittleFS po kilka bajtow jest bardzo wolne
  serializeJson(doc, s);
  const size_t want = measureJson(doc), got = f.print(s);
  f.close();
  // Podmiana dopiero po pelnym zapisie: zanik zasilania nie zniszczy konfiguracji.
  return got == want && LittleFS.rename(TMP, PATH);
}

String update(JsonVariantConst in, bool *needsRestart) {
  std::lock_guard<std::mutex> l(saveMtx);
  ConfigPtr old = get();
  auto c = std::make_shared<Config>();
  String err = parse(in, *old, *c);
  if (err.length()) return err;
  if (!save(*c)) return "Nie udało się zapisać konfiguracji w pamięci płytki";
  *needsRestart = c->ssid != old->ssid || c->pass != old->pass || c->host != old->host || c->apPass != old->apPass;
  publish(c);
  return "";
}

String setWifi(const char *ssid, const char *pass) {
  JsonDocument doc;
  toJson(*get(), doc, true);
  doc["ssid"] = ssid;
  doc["pass"] = pass;
  bool restart;
  return update(doc, &restart);
}

void begin() {
  if (!LittleFS.begin(true)) Serial.println("[cfg] LittleFS nie dziala, konfiguracja nie bedzie zapamietana");
#ifdef SELFTEST
  LittleFS.remove(PATH);
#endif
  auto c = std::make_shared<Config>();
  File f = LittleFS.exists(PATH) ? LittleFS.open(PATH, "r") : File();
  if (f) {
    JsonDocument doc;
    DeserializationError e = deserializeJson(doc, f);
    f.close();
    Config loaded;
    String err = e ? String(e.c_str()) : parse(doc, Config(), loaded);
    if (err.length()) Serial.printf("[cfg] Blad konfiguracji: %s, uzywam domyslnej\n", err.c_str());
    else *c = loaded;
  }
#ifdef SELFTEST_BROKER
  // Test MQTT potrzebuje prawdziwej sieci: bierze z ustawien uzytkownika tylko dane Wi-Fi
  JsonDocument u;
  File uf = LittleFS.open("/config.json", "r");
  if (uf && !deserializeJson(u, uf)) {
    c->ssid = u["ssid"] | "";
    c->pass = u["pass"] | "";
  }
#endif
#ifdef TEST_SSID
  c->ssid = TEST_SSID;  // sprawdzenie sieci awaryjnej
#endif
  publish(c);
}

}  // namespace config
