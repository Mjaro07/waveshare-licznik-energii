#include "ota.h"

#include <esp_ota_ops.h>

#include <memory>

// Rdzen Arduino domyslnie zatwierdza kazda nowa wersje od razu przy starcie; tu decyduje loop().
extern "C" bool verifyRollbackLater() { return true; }

namespace ota {

#ifdef OTA_TEST_OFFLINE
constexpr uint32_t PROBATION_MS = 15000;  // test: wersja, ktora nigdy nie jest "zdrowa"
#else
constexpr uint32_t PROBATION_MS = 180000;
#endif
constexpr uint16_t CHIP_ESP32S3 = 9;
// Obecnosc tego napisu odroznia nasz program od innych plikow dla ESP32-S3
static const char MARK[] = "LICZNIK-RS485-2CH-FIRMWARE";

static volatile bool receiving = false;
bool busy() { return receiving; }

String version() {
  char sha[9] = "";
  esp_ota_get_app_elf_sha256(sha, sizeof sha);
  return String(FW_VERSION) + " (" + sha + ")";
}

void loop(bool healthy) {
  static bool done = false;
#ifdef OTA_TEST_OFFLINE
  healthy = false;
#endif
  if (done) return;
  esp_ota_img_states_t st;
  if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) != ESP_OK || st != ESP_OTA_IMG_PENDING_VERIFY) {
    done = true;
  } else if (healthy) {
    esp_ota_mark_app_valid_cancel_rollback();
    Serial.println("[ota] Nowa wersja dziala, zatwierdzona");
    done = true;
  } else if (millis() > PROBATION_MS) {
    Serial.println("[ota] Nowa wersja nie polaczyla sie z siecia, wracam do poprzedniej");
    esp_ota_mark_app_invalid_rollback_and_reboot();
  }
}

static String receiveImage(httpd_req_t *r) {
  const esp_partition_t *part = esp_ota_get_next_update_partition(nullptr);
  if (!part) return "Brak miejsca na aktualizację";
  const size_t total = r->content_len;
  if (total < 100 * 1024 || total > part->size) return "To nie jest plik firmware.bin tej płytki (zły rozmiar)";

  // Najpierw caly plik do PSRAM, dopiero potem zapis: kasowanie flash wstrzymuje Wi-Fi
  // i przeplatane z odbiorem zrywalo przesylanie.
  std::unique_ptr<uint8_t, void (*)(void *)> mem((uint8_t *)heap_caps_malloc(total, MALLOC_CAP_SPIRAM), free);
  uint8_t *buf = mem.get();
  if (!buf) return "Brak pamięci";
  const uint32_t t0 = millis();
  size_t got = 0;
  int timeouts = 0;
  while (got < total) {
    int k = httpd_req_recv(r, (char *)buf + got, std::min<size_t>(total - got, 16384));
    if (k == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
    if (k <= 0) break;
    timeouts = 0;
    got += k;
  }
  Serial.printf("[ota] Odebrano %u z %u B w %lu ms\n", got, total, millis() - t0);
  if (got < total) return "Przesyłanie zostało przerwane";

  const uint16_t chip = buf[12] | buf[13] << 8;
  if (buf[0] != ESP_IMAGE_HEADER_MAGIC || chip != CHIP_ESP32S3) return "To nie jest plik firmware.bin tej płytki";
  if (!memmem(buf, total, MARK, sizeof MARK - 1)) return "To program dla innego urządzenia";

  esp_ota_handle_t h = 0;
  if (esp_ota_begin(part, total, &h) != ESP_OK) return "Nie można rozpocząć aktualizacji";
  for (size_t at = 0; at < total; at += 32768) {
    if (esp_ota_write(h, buf + at, std::min<size_t>(total - at, 32768)) != ESP_OK) {
      esp_ota_abort(h);
      return "Błąd zapisu w pamięci płytki";
    }
    vTaskDelay(1);  // pozwol dzialac pozostalym zadaniom
  }
  if (esp_ota_end(h) != ESP_OK) return "Plik jest uszkodzony";
  if (esp_ota_set_boot_partition(part) != ESP_OK) return "Nie można uruchomić nowej wersji";
  Serial.printf("[ota] Zapisano, razem %lu ms\n", millis() - t0);
  return "";
}

String receive(httpd_req_t *r) {
  receiving = true;
  String err = receiveImage(r);
  receiving = false;
  return err;
}

}  // namespace ota
