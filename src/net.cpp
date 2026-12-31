#include "net.h"

#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include "config.h"
#include "ota.h"

namespace net {

constexpr uint32_t FALLBACK_MS = 45000;      // po tylu ms bez Wi-Fi wlacz siec awaryjna
constexpr uint32_t RETRY_MS = 700;           // przerwa po nieudanej probie
constexpr uint32_t PROFILE_MS = 20000;       // po tylu ms bez skutku nastepny zestaw ustawien

static DNSServer dns;
static volatile bool ap = false;
static bool wasUp = false;
static uint32_t downSince = 0, profileSince = 0;
static volatile uint32_t failedAt = 0;  // 0 = proba trwa
static String ssid, pass, host, apName, apPass;

bool apActive() { return ap; }

static volatile int authFails = 0;

// Kolejnosc wynika z pomiarow na tej plytce z routerem WPA2/WPA3:
// - pelna moc (19,5 dBm): udane 2 z 7 polaczen, 8,5 dBm: 6 z 7,
// - po zaniku zasilania router z PMF dlugo odrzuca ponowne logowanie; czyste WPA2 laczy
//   sie typowo w 4 s zamiast 13 s.
// Kolejne zestawy sa dla sieci tylko WPA3 (wymaga PMF) i dla dalekiego routera.
struct Profile { bool pmf; wifi_power_t power; };
static const Profile PROFILES[] = {
    {false, WIFI_POWER_8_5dBm}, {true, WIFI_POWER_8_5dBm},   {false, WIFI_POWER_15dBm},
    {true, WIFI_POWER_15dBm},   {false, WIFI_POWER_19_5dBm}, {true, WIFI_POWER_19_5dBm},
};
static uint8_t profile = 0;

static void connect() {
  const Profile &p = PROFILES[profile];
  // Kilka nadajnikow o tej samej nazwie: domyslnie wygrywa pierwszy znaleziony, a na
  // slabszym (-78 dBm) aktualizacja przez siec sie zrywala. Wybieramy najsilniejszy.
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.begin(ssid.c_str(), pass.c_str(), 0, nullptr, false);  // ustawia PMF jako dozwolone
  esp_wifi_stop();
  if (!p.pmf) esp_wifi_disable_pmf_config(WIFI_IF_STA);  // dziala tylko przed startem Wi-Fi
  esp_wifi_start();
  // Nie WiFi.setTxPower(): tuz po starcie po cichu nic nie robi
  esp_wifi_set_max_tx_power(p.power);
  int8_t power = 0;
  esp_wifi_get_max_tx_power(&power);
  Serial.printf("[net] Lacze z Wi-Fi: %s (%s, moc %.1f dBm)\n", ssid.c_str(), p.pmf ? "WPA2/WPA3" : "WPA2",
                power / 4.0);
  failedAt = 0;
  profileSince = millis();
  esp_wifi_connect();
}

bool ready() { return ssid.length() ? WiFi.status() == WL_CONNECTED : ap; }

void printAddress() {
  if (WiFi.status() == WL_CONNECTED)
    Serial.printf("[net] Polaczono: http://%s/ albo http://%s.local/\n", WiFi.localIP().toString().c_str(), host.c_str());
}

// Przy slabym sygnale co 10 minut (pierwszy raz po 20 s) sprawdza, czy w poblizu jest
// wyraznie mocniejszy nadajnik tej samej sieci, i na niego przechodzi.
static void roam() {
  static bool scanning = false;
  static uint32_t next = 20000;
  if (ota::busy()) return;  // nie zrywaj trwajacej aktualizacji
  int rssi = WiFi.RSSI();
#ifdef TEST_ROAM
  static bool pretend = true;  // test: udaj raz, ze obecny sygnal jest slaby
  if (pretend) rssi = -90;
#endif
  if (scanning) {
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    scanning = false;
    int best = -127;
    for (int i = 0; i < n; i++)
      if (WiFi.SSID(i) == ssid) best = std::max<int>(best, WiFi.RSSI(i));
    if (n >= 0) WiFi.scanDelete();
    if (best < rssi + 10) return;
#ifdef TEST_ROAM
    pretend = false;
#endif
    Serial.printf("[net] Mocniejszy nadajnik (%d zamiast %d dBm), przelaczam\n", best, rssi);
    WiFi.disconnect();
    delay(100);
    connect();
  } else if ((int32_t)(millis() - next) >= 0) {
    next = millis() + 600000;
    if (rssi < -70 && WiFi.scanComplete() == WIFI_SCAN_FAILED) scanning = WiFi.scanNetworks(true) == WIFI_SCAN_RUNNING;
  }
}

static void startAp() {
  if (ap) return;
  WiFi.mode(ssid.length() ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP(apName.c_str(), apPass.c_str());
  esp_wifi_set_max_tx_power(WIFI_POWER_8_5dBm);
  delay(100);
  dns.start(53, "*", WiFi.softAPIP());
  ap = true;
  Serial.printf("[net] Siec konfiguracyjna: %s, adres http://%s/\n", apName.c_str(),
                WiFi.softAPIP().toString().c_str());
}

static void stopAp() {
  if (!ap) return;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  ap = false;
}

void begin() {
  ConfigPtr c = config::get();
  ssid = c->ssid;
  pass = c->pass;
  host = c->host;
  apPass = c->apPass;
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char name[24];
  snprintf(name, sizeof name, "Licznik-%02X%02X", mac[4], mac[5]);
  apName = name;

  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t i) {
    const uint8_t r = i.wifi_sta_disconnected.reason;
    if (r == WIFI_REASON_AUTH_FAIL || r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT || r == WIFI_REASON_HANDSHAKE_TIMEOUT)
      authFails = authFails + 1;
    failedAt = millis() | 1;
    Serial.printf("[net] Rozlaczono, przyczyna %u: %s\n", r, WiFi.disconnectReasonName((wifi_err_reason_t)r));
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);  // ponawianie obsluguje loop()
  WiFi.setHostname(host.c_str());
  downSince = millis();
  if (ssid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    connect();
  } else {
    startAp();
  }
}

void loop() {
  if (ap) dns.processNextRequest();
  if (!ssid.length()) return;
  const bool up = WiFi.status() == WL_CONNECTED;
  if (up && !wasUp) {
    printAddress();
    MDNS.end();
    if (MDNS.begin(host.c_str())) MDNS.addService("http", "tcp", 80);
    stopAp();
  }
  if (!up && wasUp) {
    Serial.println("[net] Utracono Wi-Fi");
    downSince = profileSince = millis();
  }
  wasUp = up;
  if (up) {
    roam();
    return;
  }
  if (!ap && millis() - downSince > FALLBACK_MS) {
    Serial.printf("[net] Nie udalo sie polaczyc z Wi-Fi: %s%s\n", ssid.c_str(), authFails ? " (router odrzucil logowanie)" : "");
    startAp();
  }
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) return;
  // Szukanie routera zakloca wlasna siec plytki, wiec przy wlaczonym AP probuj z przerwami
  if (ap) {
    const bool busy = WiFi.softAPgetStationNum() > 0;
    if ((millis() - downSince) % (busy ? 180000 : 45000) > (busy ? 5000 : 20000)) return;
  }
  if (millis() - profileSince > PROFILE_MS) {
    profile = (profile + 1) % (sizeof PROFILES / sizeof *PROFILES);
    connect();
  } else if (failedAt && millis() - failedAt > RETRY_MS) {
    failedAt = 0;
    esp_wifi_connect();
  }
}

void statusJson(JsonDocument &out) {
  const bool up = WiFi.status() == WL_CONNECTED;
  JsonObject n = out["net"].to<JsonObject>();
  n["online"] = up;
  n["ap"] = (bool)ap;
  n["apName"] = apName;
  if (up) {
    n["ssid"] = WiFi.SSID();
    n["rssi"] = WiFi.RSSI();
  }
  n["ip"] = (up ? WiFi.localIP() : WiFi.softAPIP()).toString();
  out["uptimeS"] = (uint32_t)(esp_timer_get_time() / 1000000);
}

void wifiScanJson(JsonDocument &out) {
  JsonArray list = out["networks"].to<JsonArray>();
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) {
    if (WiFi.status() != WL_CONNECTED && ssid.length()) WiFi.disconnect();  // skan nie dziala w trakcie laczenia
    WiFi.scanNetworks(true);
    n = WIFI_SCAN_RUNNING;
  }
  out["scanning"] = n == WIFI_SCAN_RUNNING;
  if (n < 0) return;
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    bool dup = !s.length();
    for (JsonObject o : list) dup |= o["ssid"] == s;  // lista jest posortowana od najsilniejszej
    if (dup) continue;
    JsonObject o = list.add<JsonObject>();
    o["ssid"] = s;
    o["rssi"] = WiFi.RSSI(i);
    o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    o["auth"] = (int)WiFi.encryptionType(i);
    o["ch"] = WiFi.channel(i);
  }
  WiFi.scanDelete();
}

}  // namespace net
