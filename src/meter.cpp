#include "meter.h"

#include <atomic>
#include <mutex>

#include "rtu_port.h"

namespace meter {

// Piny wedlug docs/HARDWARE_REFERENCE.md producenta (ESP32-S3-RS485-2CH)
struct Pins { uart_port_t uart; int tx, rx, en; };
#ifdef SELFTEST
static const Pins PINS[NUM_PORTS] = {{UART_NUM_1, 47, 48, 42}, {UART_NUM_2, -1, -1, -1}};
#else
static const Pins PINS[NUM_PORTS] = {{UART_NUM_1, 17, 18, 21}, {UART_NUM_2, 15, 16, 41}};
#endif

constexpr size_t SLOTS = 1440;  // 24 h co minute
#ifdef SELFTEST
constexpr uint32_t SLOT_MS = 5000;  // autotest nie czeka pelnej minuty
#else
constexpr uint32_t SLOT_MS = 60000;
#endif

struct Point {
  double value = NAN;
  int err = 0;
  double acc = 0;
  uint32_t n = 0;
};
struct Dev {
  size_t first = 0;
  bool ok = false, everOk = false;
  uint32_t lastOk = 0, reads = 0, fails = 0;
  int err = 0;
};

static std::mutex mtx;  // chroni wszystko ponizej, az do `hist`
static uint32_t liveGen = 0;
static std::vector<Dev> devs;
static std::vector<Point> points;
static String layout;
static size_t histCount = 0, histHead = 0;
static float *hist = nullptr;  // [slot * MAX_POINTS + punkt], PSRAM
static uint32_t slotStart = 0;

static RtuPort ports[NUM_PORTS];
static TaskHandle_t tasks[NUM_PORTS] = {};

struct ScanHit { uint32_t baud; char parity; uint8_t addr; };
static std::mutex scanMtx;
static std::vector<ScanHit> hits;
static std::atomic<int> scanPort{-1};
static int lastScanPort = -1, scanMax = 5, scanDone = 0, scanTotal = 0;

static String errText(int e) {
  switch (e) {
    case RTU_OK: return "";
    case RTU_TIMEOUT: return "Brak odpowiedzi";
    case RTU_BAD: return "Zakłócona odpowiedź (sprawdź prędkość i parzystość)";
    case 1: return "Licznik nie obsługuje tej funkcji (kod 1)";
    case 2: return "Licznik nie ma takiego rejestru (kod 2)";
    default: return "Licznik zwrócił błąd, kod " + String(e);
  }
}

void prepare(const Config &c) {
  String sig;
  for (const DeviceCfg &d : c.devs) {
    sig += d.name + "\x01" + String(d.port) + "\x01" + String(d.addr);
    for (const RegCfg &r : d.regs)
      sig += "\x02" + r.name + "\x01" + r.unit + "\x01" + String(r.fc) + "\x01" + String(r.reg) + "\x01" +
             String((int)r.type) + "\x01" + String(r.scale, 9);
    sig += "\x03";
  }
  std::lock_guard<std::mutex> l(mtx);
  liveGen = c.gen;
  devs.clear();
  size_t n = 0;
  for (const DeviceCfg &d : c.devs) {
    Dev v;
    v.first = n;
    n += d.regs.size();
    devs.push_back(v);
  }
  points.assign(n, Point());
  if (sig != layout) {  // zmienily sie pomiary: stara historia nie pasuje
    layout = sig;
    histCount = histHead = 0;
  }
}

void wake() {
  for (TaskHandle_t t : tasks)
    if (t) xTaskNotifyGive(t);
}

static void pollDevice(RtuPort &port, const Config &cfg, size_t di) {
  const DeviceCfg &d = cfg.devs[di];
  std::vector<double> val(d.regs.size(), NAN);
  std::vector<int> err(d.regs.size(), RTU_TIMEOUT);
  bool any = false;
  int silent = 0, lastErr = 0;
  for (size_t i = 0; i < d.regs.size(); i++) {
    const RegCfg &r = d.regs[i];
    uint16_t raw[2] = {};
    int e = RTU_TIMEOUT;
    for (int attempt = 0; attempt < 2 && e < 0; attempt++)
      e = port.read(d.addr, r.fc, r.reg, modbus::regCount(r.type), raw);
    err[i] = e;
    if (e == RTU_OK) {
      double v = modbus::decode(r.type, raw) * r.scale;
      if (isfinite(v)) val[i] = v;
      any = true;
      silent = 0;
    } else {
      lastErr = e;
      // Licznik milczy: nie blokuj magistrali dla pozostalych urzadzen
      if (e < 0 && ++silent >= (any ? 2 : 1)) {
        for (size_t k = i + 1; k < err.size(); k++) err[k] = e;
        break;
      }
    }
  }

  std::lock_guard<std::mutex> l(mtx);
  if (liveGen != cfg.gen) return;  // konfiguracja zmienila sie w trakcie odczytu
  Dev &v = devs[di];
  v.reads++;
  v.ok = any;
  v.err = any ? 0 : lastErr;
  if (any) {
    v.everOk = true;
    v.lastOk = millis();
  } else {
    v.fails++;
  }
  for (size_t i = 0; i < val.size(); i++) {
    Point &p = points[v.first + i];
    p.err = err[i];
    if (isfinite(val[i])) {
      p.value = val[i];
      p.acc += val[i];
      p.n++;
    } else if (any) {
      p.value = NAN;  // licznik dziala, ale tego rejestru nie oddal
    }
  }
}

static void runScan(int pi) {
  static const uint32_t BAUDS[] = {9600, 2400, 19200, 4800, 38400};
  static const char PAR[] = {'N', 'E', 'O'};
  int maxAddr;
  {
    std::lock_guard<std::mutex> l(scanMtx);
    maxAddr = scanMax;
  }
  for (uint32_t b : BAUDS) {
    for (char par : PAR) {
      PortCfg pc;
      pc.baud = b;
      pc.parity = par;
      pc.timeoutMs = 150;
      ports[pi].apply(pc);
      for (int a = 1; a <= maxAddr; a++) {
        uint16_t raw[2];
        // Wyjatek Modbus (kod > 0) tez oznacza, ze urzadzenie jest na magistrali
        bool hit = ports[pi].read(a, 4, 0, 2, raw) >= 0 || ports[pi].read(a, 3, 0, 2, raw) >= 0;
        std::lock_guard<std::mutex> l(scanMtx);
        scanDone++;
        if (hit) hits.push_back({b, par, (uint8_t)a});
      }
      // Urzadzenia na jednej magistrali maja te same parametry, dalej nie trzeba szukac
      std::lock_guard<std::mutex> l(scanMtx);
      if (!hits.empty()) return;
    }
  }
}

static void portTask(void *arg) {
  const int pi = (int)(intptr_t)arg;
  uint32_t gen = 0;
  for (;;) {
    ConfigPtr cfg = config::get();
    if (scanPort == pi) {
      runScan(pi);
      gen = 0;
      scanPort = -1;
    }
    if (gen != cfg->gen) {
      ports[pi].apply(cfg->port[pi]);
      gen = cfg->gen;
    }
    const uint32_t t0 = millis();
    for (size_t i = 0; i < cfg->devs.size() && scanPort != pi; i++)
      if (cfg->devs[i].enabled && cfg->devs[i].port == pi) pollDevice(ports[pi], *cfg, i);
    const uint32_t took = millis() - t0, period = cfg->intervalS * 1000UL;
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(took + 20 < period ? period - took : 20));
  }
}

void begin() {
  hist = (float *)heap_caps_malloc(MAX_POINTS * SLOTS * sizeof(float), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!hist) Serial.println("[meter] Brak PSRAM, wykres 24 h wylaczony");
  slotStart = millis();
  for (int i = 0; i < NUM_PORTS; i++) {
    if (PINS[i].tx < 0) continue;
    if (!ports[i].begin(PINS[i].uart, PINS[i].tx, PINS[i].rx, PINS[i].en)) {
      Serial.printf("[meter] Port %d: blad inicjalizacji UART\n", i + 1);
      continue;
    }
    xTaskCreatePinnedToCore(portTask, i ? "rs485_2" : "rs485_1", 6144, (void *)(intptr_t)i, 3, &tasks[i], 1);
  }
}

void tick() {
  if (millis() - slotStart < SLOT_MS) return;
  slotStart += SLOT_MS;
  std::lock_guard<std::mutex> l(mtx);
  if (!hist) return;
  float *row = hist + histHead * MAX_POINTS;
  for (size_t i = 0; i < points.size(); i++) {
    Point &p = points[i];
    row[i] = p.n ? (float)(p.acc / p.n) : NAN;
    p.acc = 0;
    p.n = 0;
  }
  histHead = (histHead + 1) % SLOTS;
  if (histCount < SLOTS) histCount++;
}

bool snapshot(uint32_t gen, size_t dev, Snapshot &out) {
  std::lock_guard<std::mutex> l(mtx);
  if (liveGen != gen || dev >= devs.size()) return false;
  const size_t end = dev + 1 < devs.size() ? devs[dev + 1].first : points.size();
  out.ok = devs[dev].ok;
  out.reads = devs[dev].reads;
  out.values.clear();
  for (size_t i = devs[dev].first; i < end; i++) out.values.push_back(points[i].value);
  return true;
}

void dataJson(JsonDocument &out) {
  ConfigPtr cfg = config::get();
  std::lock_guard<std::mutex> l(mtx);
  out["gen"] = cfg->gen;
  out["intervalS"] = cfg->intervalS;
  JsonArray arr = out["devices"].to<JsonArray>();
  if (liveGen != cfg->gen) return;
  for (size_t i = 0; i < devs.size(); i++) {
    const DeviceCfg &d = cfg->devs[i];
    const Dev &v = devs[i];
    JsonObject o = arr.add<JsonObject>();
    o["name"] = d.name;
    o["port"] = d.port + 1;
    o["addr"] = d.addr;
    o["state"] = !d.enabled ? "off" : !v.reads ? "wait" : v.ok ? "ok" : "error";
    if (v.err) o["error"] = errText(v.err);
    if (v.everOk) o["ageMs"] = millis() - v.lastOk;
    o["reads"] = v.reads;
    o["fails"] = v.fails;
    JsonArray vals = o["values"].to<JsonArray>();
    for (size_t k = 0; k < d.regs.size(); k++) {
      const Point &p = points[v.first + k];
      JsonObject q = vals.add<JsonObject>();
      q["name"] = d.regs[k].name;
      q["unit"] = d.regs[k].unit;
      q["dec"] = d.regs[k].dec;
      if (isfinite(p.value)) q["value"] = p.value;
      else q["value"] = nullptr;
      if (v.ok && p.err) q["error"] = errText(p.err);
    }
  }
}

bool historyJson(size_t dev, size_t reg, String &out) {
  ConfigPtr cfg = config::get();
  std::lock_guard<std::mutex> l(mtx);
  if (liveGen != cfg->gen || dev >= devs.size() || reg >= cfg->devs[dev].regs.size()) return false;
  const size_t idx = devs[dev].first + reg;
  const size_t n = hist ? histCount : 0;
  out.reserve(64 + n * 10);
  // ageMs: ile czasu minelo od konca ostatniej pelnej minuty
  out = "{\"stepS\":60,\"ageMs\":" + String(millis() - slotStart) + ",\"values\":[";
  char buf[24];
  for (size_t i = 0; i < n; i++) {
    float f = hist[((histHead + SLOTS - n + i) % SLOTS) * MAX_POINTS + idx];
    if (i) out += ',';
    if (isfinite(f)) {
      snprintf(buf, sizeof buf, "%.7g", f);
      out += buf;
    } else {
      out += "null";
    }
  }
  out += "]}";
  return true;
}

bool startScan(int port, int maxAddr) {
  if (port < 0 || port >= NUM_PORTS || !tasks[port] || maxAddr < 1 || maxAddr > 247) return false;
  std::lock_guard<std::mutex> l(scanMtx);
  if (scanPort >= 0) return false;
  hits.clear();
  scanMax = maxAddr;
  scanDone = 0;
  scanTotal = 5 * 3 * maxAddr;
  lastScanPort = port;
  scanPort = port;
  xTaskNotifyGive(tasks[port]);
  return true;
}

void scanJson(JsonDocument &out) {
  std::lock_guard<std::mutex> l(scanMtx);
  out["running"] = scanPort >= 0;
  out["port"] = lastScanPort + 1;
  out["progress"] = scanTotal ? (100 * scanDone / scanTotal) : 0;
  JsonArray a = out["found"].to<JsonArray>();
  for (const ScanHit &h : hits) {
    JsonObject o = a.add<JsonObject>();
    o["baud"] = h.baud;
    o["parity"] = String(h.parity);
    o["addr"] = h.addr;
  }
}

}  // namespace meter
