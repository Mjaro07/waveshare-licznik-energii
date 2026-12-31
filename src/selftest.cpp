// Autotest na plytce bez licznika i bez przewodow (srodowisko "selftest").
// UART2 udaje licznik; TX/RX obu UART-ow sa spiete wewnatrz ukladu przez wolne GPIO47/48.
#ifdef SELFTEST
#include <WiFi.h>
#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_rom_gpio.h>
#include <soc/gpio_sig_map.h>

#include "config.h"
#include "meter.h"

static int passed = 0, failed = 0;
static void check(bool ok, const char *what) {
  ok ? passed++ : failed++;
  Serial.printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
}

static bool slaveReg(uint8_t addr, uint8_t fc, uint16_t reg, uint16_t *v) {
  auto f32 = [&](uint16_t base, float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    if (reg == base) return *v = u >> 16, true;
    if (reg == base + 1) return *v = u & 0xFFFF, true;
    return false;
  };
  if (addr == 1 && fc == 4) return f32(0x0000, 230.5f) || f32(0x000C, -1250.25f) || f32(0x0156, 12345.67f);
  // Adres 3: licznik z kompletem 85 parametrow, wartosc = rejestr * 1,5
  if (addr == 3 && fc == 4 && reg < 0x180) return f32(reg & ~1, (reg & ~1) * 1.5f);
  if (addr == 2 && fc == 3) {
    if (reg == 0x0131) return *v = 23012, true;
    if (reg == 0xA000) return *v = 1, true;
    if (reg == 0xA001) return *v = 2, true;
  }
  return false;
}

static void slaveTask(void *) {
  uint8_t q[8];
  size_t n = 0;
  for (;;) {
    if (uart_read_bytes(UART_NUM_2, q + n, 1, pdMS_TO_TICKS(20)) != 1) {
      n = 0;
      continue;
    }
    if (++n < 8) continue;
    n = 0;
    uint16_t crc = modbus::crc16(q, 6);
    if (q[6] != (crc & 0xFF) || q[7] != crc >> 8 || q[0] < 1 || q[0] > 3) continue;
    uint16_t reg = q[2] << 8 | q[3], cnt = q[4] << 8 | q[5];
    uint8_t a[64] = {q[0], q[1], (uint8_t)(2 * cnt)};
    size_t len = 3 + 2 * cnt;
    for (uint16_t i = 0; i < cnt; i++) {
      uint16_t v = 0;
      if (!slaveReg(q[0], q[1], reg + i, &v)) {
        a[1] |= 0x80;
        a[2] = 2;
        len = 3;
        break;
      }
      a[3 + 2 * i] = v >> 8;
      a[4 + 2 * i] = v & 0xFF;
    }
    crc = modbus::crc16(a, len);
    a[len++] = crc & 0xFF;
    a[len++] = crc >> 8;
    vTaskDelay(pdMS_TO_TICKS(10));
    uart_write_bytes(UART_NUM_2, (const char *)a, len);
  }
}

static void wire(gpio_num_t pin, int out, int in) {
  gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT);
  esp_rom_gpio_connect_out_signal(pin, out, false, false);
  esp_rom_gpio_connect_in_signal(pin, in, false);
}

void selftestSetup() {
  uart_config_t c = {};
  c.baud_rate = 9600;
  c.data_bits = UART_DATA_8_BITS;
  c.parity = UART_PARITY_EVEN;
  c.stop_bits = UART_STOP_BITS_1;
  c.source_clk = UART_SCLK_APB;
  uart_param_config(UART_NUM_2, &c);
  uart_driver_install(UART_NUM_2, 512, 0, 0, nullptr, 0);
  uart_set_rx_full_threshold(UART_NUM_2, 1);
  wire(GPIO_NUM_47, U1TXD_OUT_IDX, U2RXD_IN_IDX);
  wire(GPIO_NUM_48, U2TXD_OUT_IDX, U1RXD_IN_IDX);
  xTaskCreate(slaveTask, "slave", 4096, nullptr, 4, nullptr);
}

static String http(const char *method, const char *path, const String &body = "", const char *extra = "") {
  WiFiClient c;
  if (!c.connect(IPAddress(127, 0, 0, 1), 80)) return "brak polaczenia";
  c.printf("%s %s HTTP/1.1\r\nHost: x\r\nConnection: close\r\n%s", method, path, extra);
  if (body.length()) c.printf("Content-Length: %u\r\n", body.length());
  c.print("\r\n");
  c.print(body);
  String s;
  uint32_t last = millis();
  int want = -1;
  while (millis() - last < 1500) {
    while (c.available()) {
      s += (char)c.read();
      last = millis();
    }
    if (want < 0) {
      int h = s.indexOf("\r\n\r\n"), l = s.indexOf("Content-Length: ");
      if (h > 0 && l > 0) want = h + 4 + s.substring(l + 16).toInt();
    }
    if (want > 0 && (int)s.length() >= want) break;
    delay(2);
  }
  c.stop();
  return s;
}
static const char *JSON_CT = "Content-Type: application/json\r\n";
static String bodyOf(const String &s) { return s.substring(s.indexOf("\r\n\r\n") + 4); }

static const char *CFG =
    "{\"ssid\":\"\",\"host\":\"test\",\"intervalS\":1,\"ports\":[{\"baud\":9600,\"parity\":\"E\"},{}],\"devices\":["
    "{\"name\":\"SDM\",\"port\":1,\"addr\":1,\"regs\":["
    "{\"name\":\"U\",\"unit\":\"V\",\"fc\":4,\"reg\":0,\"type\":\"f32\"},"
    "{\"name\":\"P\",\"unit\":\"W\",\"fc\":4,\"reg\":12,\"type\":\"f32\"},"
    "{\"name\":\"zly\",\"unit\":\"\",\"fc\":4,\"reg\":500,\"type\":\"f32\"},"
    "{\"name\":\"E\",\"unit\":\"kWh\",\"fc\":4,\"reg\":342,\"type\":\"f32\"}]},"
    "{\"name\":\"Orno\",\"port\":1,\"addr\":2,\"regs\":["
    "{\"name\":\"U\",\"unit\":\"V\",\"fc\":3,\"reg\":305,\"type\":\"u16\",\"scale\":0.01},"
    "{\"name\":\"E\",\"unit\":\"kWh\",\"fc\":3,\"reg\":40960,\"type\":\"u32\",\"scale\":0.01}]},"
    "{\"name\":\"Brak\",\"port\":1,\"addr\":9,\"regs\":[{\"name\":\"U\",\"unit\":\"V\",\"fc\":4,\"reg\":0,\"type\":\"f32\"}]}]}";

static void addBigMeter(JsonDocument &d) {
  JsonObject m = d["devices"].add<JsonObject>();
  m["name"] = "SDM630";
  m["port"] = 1;
  m["addr"] = 3;
  for (int i = 0; i < 85; i++) {
    JsonObject r = m["regs"].add<JsonObject>();
    r["name"] = "Pomiar numer " + String(i);
    r["unit"] = "V";
    r["fc"] = 4;
    r["reg"] = i * 4;
    r["type"] = "f32";
  }
}

#ifdef SELFTEST_BROKER
// Sprawdza MQTT na prawdziwej sieci; wynik ocenia broker testowy po stronie komputera.
void selftestRun() {
  static bool done = false;
  if (done || (WiFi.status() != WL_CONNECTED && millis() < 60000)) return;
  done = true;
  String base = CFG;
  auto post = [&](const char *pass, bool withOrno, bool big = false) {
    JsonDocument d;
    deserializeJson(d, base);
    if (!withOrno) d["devices"].remove(1);
    if (big) addBigMeter(d);
    d["mqtt"]["enabled"] = true;
    d["mqtt"]["host"] = SELFTEST_BROKER;
    d["mqtt"]["port"] = 18883;
    d["mqtt"]["user"] = "ha";
    d["mqtt"]["pass"] = pass;
    bool restart;
    String err = config::update(d, &restart);
    Serial.printf("konfiguracja: %s\n", err.length() ? err.c_str() : "ok");
  };
  auto status = [] {
    JsonDocument d;
    deserializeJson(d, bodyOf(http("GET", "/api/data")));
    Serial.print("MQTT ");
    serializeJson(d["mqtt"], Serial);
    Serial.println();
  };
  post("zle", true);
  delay(4000);
  status();
  post("dobre", true);
  delay(9000);
  status();
  post("dobre", false);
  delay(5000);
  post("dobre", false, true);
  delay(16000);
  status();
  Serial.printf("Wolna pamiec: %u\n=== KONIEC: MQTT ===\n", ESP.getFreeHeap());
}
#else
void selftestRun() {
  static bool done = false;
  if (done || millis() < 6000) return;
  done = true;
  Serial.println("=== AUTOTEST ===");
  Serial.printf("PSRAM: %u, flash: %u\n", ESP.getPsramSize(), ESP.getFlashChipSize());
  check(ESP.getPsramSize() > 7000000, "PSRAM 8 MB");
  check(ESP.getFlashChipSize() == 16 * 1024 * 1024, "flash 16 MB");

  String s = http("GET", "/");
  check(s.startsWith("HTTP/1.1 200") && s.indexOf("gzip") > 0, "GET / oddaje strone");
  s = http("POST", "/api/config", CFG);
  check(s.startsWith("HTTP/1.1 415"), "zapis bez Content-Type JSON odrzucony");
  s = http("POST", "/api/config", "{\"devices\":[{\"name\":\"x\",\"addr\":300}]}", JSON_CT);
  check(s.startsWith("HTTP/1.1 400"), "bledny adres Modbus odrzucony");
  s = http("POST", "/api/config", CFG, JSON_CT);
  check(s.startsWith("HTTP/1.1 200"), "zapis konfiguracji");
  Serial.println(bodyOf(s));

  delay(4000);
  s = bodyOf(http("GET", "/api/data"));
  Serial.println(s);
  JsonDocument d;
  check(!deserializeJson(d, s), "/api/data to poprawny JSON");
  check(fabs((d["devices"][0]["values"][0]["value"] | 0.0) - 230.5) < 1e-3, "f32: napiecie 230,5 V");
  check(fabs((d["devices"][0]["values"][1]["value"] | 0.0) + 1250.25) < 1e-3, "f32: moc ujemna");
  check(d["devices"][0]["values"][2]["value"].isNull() && d["devices"][0]["values"][2]["error"].is<const char *>(),
        "nieistniejacy rejestr zglasza blad");
  check(fabs((d["devices"][0]["values"][3]["value"] | 0.0) - 12345.67) < 0.01, "pozostale rejestry czytane po bledzie");
  check(s.indexOf("\"value\":230.12}") > 0, "u16 z mnoznikiem");
  check(s.indexOf("\"value\":655.38}") > 0, "u32 z mnoznikiem");
  check(d["devices"][2]["state"] == "error", "nieobecny licznik oznaczony jako blad");

  s = http("POST", "/api/scan", "{\"port\":1,\"maxAddr\":2}", JSON_CT);
  check(s.startsWith("HTTP/1.1 200"), "start wyszukiwania");
  uint32_t t0 = millis();
  do {
    delay(500);
    s = bodyOf(http("GET", "/api/scan"));
    deserializeJson(d, s);
  } while (d["running"] == true && millis() - t0 < 60000);
  Serial.println(s);
  check(d["found"].size() == 2 && d["found"][0]["baud"] == 9600 && d["found"][0]["parity"] == "E" &&
            d["found"][0]["addr"] == 1 && d["found"][1]["addr"] == 2,
        "wyszukiwanie znalazlo oba liczniki (9600 8E1)");

  {
    JsonDocument big;
    deserializeJson(big, CFG);
    big["devices"].to<JsonArray>();
    addBigMeter(big);
    String body;
    serializeJson(big, body);
    s = http("POST", "/api/config", body, JSON_CT);
    check(s.startsWith("HTTP/1.1 200"), "zapis licznika z 85 parametrami");
    uint32_t t1 = millis();
    do {
      delay(200);
      s = bodyOf(http("GET", "/api/data"));
      deserializeJson(d, s);
    } while (d["devices"][0]["state"] != "ok" && millis() - t1 < 20000);
    Serial.printf("85 parametrow przy 9600: %lu ms, odpowiedz %u B\n", millis() - t1, s.length());
    int good = 0;
    for (int i = 0; i < 85; i++) good += (d["devices"][0]["values"][i]["value"] | -1.0) == i * 6.0;
    check(good == 85, "85 z 85 wartosci poprawnych");
    check(millis() - t1 < 15000, "komplet miesci sie w 15 s");
    http("POST", "/api/config", CFG, JSON_CT);
  }

  // Po wyszukiwaniu port wraca do odczytow; zbierz kilka (skroconych) minut historii
  for (uint32_t t1 = millis(); millis() - t1 < 11000;) {
    meter::tick();
    delay(50);
  }
  s = bodyOf(http("GET", "/api/history?d=0&r=0"));
  Serial.println(s);
  check(s.indexOf("230.5") > 0, "historia zawiera srednia minutowa");
  check(http("GET", "/api/history?d=7&r=0").startsWith("HTTP/1.1 404"), "historia: zly indeks odrzucony");

  String withPass = String(CFG);
  withPass.replace("\"ssid\"", "\"adminPass\":\"tajne\",\"ssid\"");
  http("POST", "/api/config", withPass, JSON_CT);
  check(http("GET", "/api/config").startsWith("HTTP/1.1 401"), "konfiguracja wymaga hasla");
  s = http("GET", "/api/config", "", "Authorization: Basic YWRtaW46dGFqbmU=\r\n");
  check(s.startsWith("HTTP/1.1 200"), "poprawne haslo dziala");
  check(s.indexOf("tajne") < 0 && s.indexOf("waveshare") < 0, "hasla nie sa odsylane do przegladarki");
  check(http("GET", "/api/data").startsWith("HTTP/1.1 200"), "pomiary widoczne bez hasla");
  check(http("GET", "/cos").startsWith("HTTP/1.1 302"), "portal konfiguracyjny przekierowuje");
  Serial.printf("Wolna pamiec: %u, minimum: %u\n", ESP.getFreeHeap(), ESP.getMinFreeHeap());
  Serial.printf("=== KONIEC: %d PASS, %d FAIL ===\n", passed, failed);
}
#endif
#endif
