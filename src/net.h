#pragma once
#include <ArduinoJson.h>

namespace net {
void begin();
void loop();
bool apActive();
bool ready();  // polaczono z Wi-Fi albo dziala siec konfiguracyjna nowej plytki
void printAddress();  // wypisuje adres strony, jesli jest polaczenie
void statusJson(JsonDocument &out);
void wifiScanJson(JsonDocument &out);  // pierwsze wywolanie startuje skan, kolejne oddaja wynik
}  // namespace net
