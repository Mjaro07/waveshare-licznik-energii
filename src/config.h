#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <ModbusRtu.h>

#include <memory>
#include <vector>

constexpr int NUM_PORTS = 2;
constexpr size_t MAX_DEVICES = 8;
constexpr size_t MAX_POINTS = 200;  // laczna liczba mierzonych wartosci

struct RegCfg {
  String name, unit;
  uint8_t fc = 4;  // 3 = holding, 4 = input
  uint16_t reg = 0;
  modbus::RegType type = modbus::RegType::F32;
  double scale = 1;
  uint8_t dec = 2;
};

struct DeviceCfg {
  String name;
  uint8_t port = 0;  // 0 = CH1, 1 = CH2
  uint8_t addr = 1;
  bool enabled = true;
  std::vector<RegCfg> regs;
};

struct PortCfg {
  uint32_t baud = 9600;
  char parity = 'N';  // N / E / O
  uint8_t stop = 1;
  uint16_t timeoutMs = 300;
};

struct MqttCfg {
  bool enabled = false;
  String host = "homeassistant.local", user, pass;
  uint16_t port = 1883;
  String prefix = "homeassistant";  // prefiks automatycznego wykrywania w Home Assistant
};

struct Config {
  uint32_t gen = 0;
  String ssid, pass, host = "licznik", apPass = "waveshare", adminPass;
  uint16_t intervalS = 5;
  PortCfg port[NUM_PORTS];
  std::vector<DeviceCfg> devs;
  MqttCfg mqtt;
};
using ConfigPtr = std::shared_ptr<const Config>;

namespace config {
void begin();
ConfigPtr get();
// Sprawdza i zapisuje nowa konfiguracje. Zwraca opis bledu albo pusty tekst.
// Pominiete hasla pozostaja bez zmian.
String update(JsonVariantConst in, bool *needsRestart);
// Zmienia tylko dane Wi-Fi (ustawianie przez USB).
String setWifi(const char *ssid, const char *pass);
void toJson(const Config &c, JsonDocument &out, bool withSecrets);
}  // namespace config
