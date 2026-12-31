#include "web.h"

#include <Arduino.h>
#include <base64.h>
#include <esp_http_server.h>

#include <atomic>

#include "config.h"
#include "index_html_gz.h"
#include "meter.h"
#include "mqtt_ha.h"
#include "net.h"
#include "ota.h"

namespace web {

constexpr size_t MAX_BODY = 64 * 1024;
static std::atomic<uint32_t> restartAt{0};

bool restartRequested() { return restartAt && (int32_t)(millis() - restartAt) >= 0; }

static esp_err_t sendJson(httpd_req_t *r, const JsonDocument &doc, const char *status = "200 OK") {
  String s;
  serializeJson(doc, s);
  httpd_resp_set_status(r, status);
  httpd_resp_set_type(r, "application/json");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  return httpd_resp_send(r, s.c_str(), s.length());
}

static esp_err_t sendError(httpd_req_t *r, const char *status, const String &msg) {
  JsonDocument d;
  d["error"] = msg;
  return sendJson(r, d, status);
}

// Haslo do konfiguracji jest opcjonalne; uzytkownik zawsze "admin".
static bool authorized(httpd_req_t *r) {
  ConfigPtr c = config::get();
  if (!c->adminPass.length()) return true;
  String want = "Basic " + base64::encode("admin:" + c->adminPass);
  want.replace("\n", "");
  char got[256];
  if (httpd_req_get_hdr_value_str(r, "Authorization", got, sizeof got) == ESP_OK && want == got) return true;
  httpd_resp_set_hdr(r, "WWW-Authenticate", "Basic realm=\"Konfiguracja licznika\", charset=\"UTF-8\"");
  sendError(r, "401 Unauthorized", "Podaj hasło do konfiguracji (użytkownik: admin)");
  return false;
}

// Wymaganie application/json blokuje formularze wysylane z obcych stron (CSRF).
static bool readJson(httpd_req_t *r, JsonDocument &doc) {
  char ct[48] = "";
  httpd_req_get_hdr_value_str(r, "Content-Type", ct, sizeof ct);
  if (strncmp(ct, "application/json", 16)) {
    sendError(r, "415 Unsupported Media Type", "Wymagany format JSON");
    return false;
  }
  if (r->content_len == 0 || r->content_len > MAX_BODY) {
    sendError(r, "413 Payload Too Large", "Nieprawidłowy rozmiar danych");
    return false;
  }
  std::unique_ptr<char, void (*)(void *)> buf((char *)malloc(r->content_len), free);
  if (!buf) {
    sendError(r, "500 Internal Server Error", "Brak pamięci");
    return false;
  }
  size_t got = 0;
  int timeouts = 0;
  while (got < r->content_len) {
    int n = httpd_req_recv(r, buf.get() + got, r->content_len - got);
    if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) continue;
    if (n <= 0) return false;
    got += n;
  }
  if (deserializeJson(doc, (const char *)buf.get(), got)) {
    sendError(r, "400 Bad Request", "Uszkodzone dane JSON");
    return false;
  }
  return true;
}

static esp_err_t hIndex(httpd_req_t *r) {
  httpd_resp_set_type(r, "text/html; charset=utf-8");
  httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(r, "Cache-Control", "no-cache");
  return httpd_resp_send(r, (const char *)INDEX_HTML_GZ, sizeof INDEX_HTML_GZ);
}

static esp_err_t hData(httpd_req_t *r) {
  JsonDocument d;
  meter::dataJson(d);
  net::statusJson(d);
  mqtt_ha::statusJson(d);
  d["fw"] = ota::version();
  return sendJson(r, d);
}

static esp_err_t hHistory(httpd_req_t *r) {
  char q[48] = "", v[8];
  int dev = -1, reg = -1;
  httpd_req_get_url_query_str(r, q, sizeof q);
  if (httpd_query_key_value(q, "d", v, sizeof v) == ESP_OK) dev = atoi(v);
  if (httpd_query_key_value(q, "r", v, sizeof v) == ESP_OK) reg = atoi(v);
  String s;
  if (dev < 0 || reg < 0 || !meter::historyJson(dev, reg, s)) return sendError(r, "404 Not Found", "Nie ma takiego pomiaru");
  httpd_resp_set_type(r, "application/json");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  return httpd_resp_send(r, s.c_str(), s.length());
}

static esp_err_t hConfigGet(httpd_req_t *r) {
  if (!authorized(r)) return ESP_OK;
  JsonDocument d;
  config::toJson(*config::get(), d, false);
  return sendJson(r, d);
}

static esp_err_t hConfigPost(httpd_req_t *r) {
  if (!authorized(r)) return ESP_OK;
  JsonDocument in, out;
  if (!readJson(r, in)) return ESP_OK;
  bool restart = false;
  String err = config::update(in, &restart);
  if (err.length()) return sendError(r, "400 Bad Request", err);
  out["ok"] = true;
  out["restart"] = restart;
  esp_err_t e = sendJson(r, out);
  if (restart) restartAt = (millis() + 1000) | 1;
  return e;
}

static esp_err_t hScanGet(httpd_req_t *r) {
  if (!authorized(r)) return ESP_OK;
  JsonDocument d;
  meter::scanJson(d);
  return sendJson(r, d);
}

static esp_err_t hScanPost(httpd_req_t *r) {
  if (!authorized(r)) return ESP_OK;
  JsonDocument in, out;
  if (!readJson(r, in)) return ESP_OK;
  if (!meter::startScan((in["port"] | 0) - 1, in["maxAddr"] | 5))
    return sendError(r, "409 Conflict", "Nie można teraz uruchomić wyszukiwania");
  out["ok"] = true;
  return sendJson(r, out);
}

static esp_err_t hWifi(httpd_req_t *r) {
  if (!authorized(r)) return ESP_OK;
  JsonDocument d;
  net::wifiScanJson(d);
  return sendJson(r, d);
}

// Zdalna podmiana programu to pelna kontrola nad plytka, dlatego wymaga ustawionego hasla.
static esp_err_t hOta(httpd_req_t *r) {
  if (!config::get()->adminPass.length()) {
    sendError(r, "403 Forbidden", "Najpierw ustaw hasło do konfiguracji");
    return ESP_FAIL;  // zamyka polaczenie, reszta pliku nie jest czytana
  }
  if (!authorized(r)) return ESP_FAIL;
  char ct[48] = "";
  httpd_req_get_hdr_value_str(r, "Content-Type", ct, sizeof ct);
  if (strcmp(ct, "application/octet-stream")) {
    sendError(r, "415 Unsupported Media Type", "Wymagany plik binarny");
    return ESP_FAIL;
  }
  String err = ota::receive(r);
  if (err.length()) {
    sendError(r, "400 Bad Request", err);
    return ESP_FAIL;
  }
  JsonDocument out;
  out["ok"] = true;
  sendJson(r, out);
  restartAt = (millis() + 2000) | 1;
  return ESP_OK;
}

// W sieci konfiguracyjnej kazdy nieznany adres prowadzi na strone (portal w telefonie).
static esp_err_t hNotFound(httpd_req_t *r, httpd_err_code_t) {
  if (net::apActive()) {
    httpd_resp_set_status(r, "302 Found");
    httpd_resp_set_hdr(r, "Location", "http://192.168.4.1/");
    return httpd_resp_send(r, "", 0);
  }
  return sendError(r, "404 Not Found", "Nie znaleziono");
}

bool begin() {
  httpd_config_t c = HTTPD_DEFAULT_CONFIG();
  c.stack_size = 10240;
  c.max_uri_handlers = 12;
  c.lru_purge_enable = true;
  c.core_id = 0;
  httpd_handle_t s = nullptr;
  if (httpd_start(&s, &c) != ESP_OK) return false;
  const httpd_uri_t routes[] = {
      {"/", HTTP_GET, hIndex, nullptr},
      {"/api/data", HTTP_GET, hData, nullptr},
      {"/api/history", HTTP_GET, hHistory, nullptr},
      {"/api/config", HTTP_GET, hConfigGet, nullptr},
      {"/api/config", HTTP_POST, hConfigPost, nullptr},
      {"/api/scan", HTTP_GET, hScanGet, nullptr},
      {"/api/scan", HTTP_POST, hScanPost, nullptr},
      {"/api/wifi", HTTP_GET, hWifi, nullptr},
      {"/api/ota", HTTP_POST, hOta, nullptr},
  };
  for (const httpd_uri_t &u : routes) httpd_register_uri_handler(s, &u);
  httpd_register_err_handler(s, HTTPD_404_NOT_FOUND, hNotFound);
  return true;
}

}  // namespace web
