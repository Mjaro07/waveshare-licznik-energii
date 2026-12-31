#pragma once
#include <ArduinoJson.h>

// Raportowanie do Home Assistanta przez MQTT z automatycznym wykrywaniem (MQTT Discovery).
namespace mqtt_ha {
void begin();
void statusJson(JsonDocument &out);
}  // namespace mqtt_ha
