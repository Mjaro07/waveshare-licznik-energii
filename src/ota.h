#pragma once
#include <Arduino.h>
#include <esp_http_server.h>

#ifndef FW_VERSION
#define FW_VERSION "1.1.0"
#endif

// Aktualizacja przez siec. Nowa wersja musi sie polaczyc i uruchomic strone,
// inaczej plytka sama wraca do poprzedniej.
namespace ota {
String version();                      // np. 1.1.0 (3f9c21ab)
void loop(bool healthy);               // potwierdza nowa wersje albo ja wycofuje
bool busy();                           // trwa odbieranie nowej wersji
String receive(httpd_req_t *r);        // odbiera firmware.bin; pusty tekst = OK
}  // namespace ota
