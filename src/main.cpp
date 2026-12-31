#include <Arduino.h>

#include "config.h"
#include "meter.h"
#include "mqtt_ha.h"
#include "net.h"
#include "ota.h"
#include "web.h"

#ifdef SELFTEST
void selftestSetup();
void selftestRun();
#endif

// Wypisuje sieci widziane przez plytke, po jednej w linii.
static void printNetworks() {
  JsonDocument d;
  for (int i = 0; i < 60; i++) {
    d.clear();
    net::wifiScanJson(d);
    if (!d["scanning"].as<bool>()) break;
    delay(200);
  }
  for (JsonObject n : d["networks"].as<JsonArray>()) {
    Serial.print("[usb] SIEC ");
    serializeJson(n, Serial);
    Serial.println();
  }
  Serial.println("[usb] KONIEC LISTY");
}

// Polecenia przez USB (scripts/ustaw_wifi.py): SCAN, STAN albo WIFI {"ssid":"...","pass":"..."}
static void serialCommands() {
  static String line;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch != '\n') {
      if (line.length() < 400) line += ch;
      continue;
    }
    if (line == "SCAN") {
      printNetworks();
    } else if (line == "STAN") {
      net::printAddress();
    } else if (line.startsWith("WIFI ")) {
      JsonDocument d;
      String err = deserializeJson(d, line.substring(5)) ? String("Uszkodzone polecenie")
                                                         : config::setWifi(d["ssid"] | "", d["pass"] | "");
      if (err.length()) {
        Serial.printf("[usb] BLAD: %s\n", err.c_str());
      } else {
        Serial.println("[usb] ZAPISANO");
        delay(300);
        ESP.restart();
      }
    }
    line = "";
  }
}

static bool webOk = false;

void setup() {
#ifdef OTA_TEST_CRASH
  if (millis() < 1000000) abort();  // sprawdzenie, czy bootloader wraca do poprzedniej wersji
#endif
  Serial.setRxBufferSize(512);
  Serial.begin(115200);
  Serial.setTxTimeoutMs(20);  // bez podlaczonego komputera logi nie moga blokowac programu
#ifdef SELFTEST
  delay(3000);
#endif
  config::begin();
  meter::begin();
#ifdef SELFTEST
  selftestSetup();
#endif
  net::begin();
  mqtt_ha::begin();
  webOk = web::begin();
  Serial.printf("[ota] Wersja %s\n", ota::version().c_str());
  if (!webOk) Serial.println("[web] Serwer nie wystartowal");
}

void loop() {
  net::loop();
  serialCommands();
  meter::tick();
  ota::loop(webOk && net::ready());
  if (web::restartRequested()) ESP.restart();
#ifdef SELFTEST
  selftestRun();
#endif
  delay(5);
}
