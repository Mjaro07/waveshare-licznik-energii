#pragma once
#include "config.h"

namespace meter {
void begin();                    // uruchamia zadania odczytu
void prepare(const Config &c);   // nowa konfiguracja: zeruje biezace wartosci
void wake();                     // natychmiastowy odczyt
void tick();                     // z loop(): raz na minute dopisuje historie

// Biezace wartosci licznika; false, gdy konfiguracja wlasnie sie zmienia.
struct Snapshot {
  bool ok = false;
  uint32_t reads = 0;
  std::vector<double> values;  // NAN = brak
};
bool snapshot(uint32_t gen, size_t dev, Snapshot &out);

void dataJson(JsonDocument &out);
bool historyJson(size_t dev, size_t reg, String &out);

bool startScan(int port, int maxAddr);
void scanJson(JsonDocument &out);
}  // namespace meter
