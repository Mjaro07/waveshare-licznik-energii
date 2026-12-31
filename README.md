# Licznik energii na Waveshare ESP32-S3-RS485-2CH

Płytka odczytuje liczniki energii przez RS485 (Modbus RTU) i sama udostępnia stronę WWW z zakładkami **Pomiary** i **Konfiguracja**.

## Podłączenie

- Licznik: A do A, B do B na porcie 1 albo 2. Jeśli nie odpowiada, zamień A z B.
- Zasilanie płytki: USB-C (5 V) albo zacisk 7–36 V DC.
- Terminator 120 Ω (zworka) włącz tylko na końcach długiej magistrali.
- **Zaciski licznika są pod napięciem 230/400 V. Podłączaj je przy wyłączonym zasilaniu albo zleć to elektrykowi.**

## Przygotowanie komputera

```sh
python3 -m venv .venv
.venv/bin/pip install -r requirements.txt
```

## Pierwsze uruchomienie przez USB

```sh
.venv/bin/python scripts/ustaw_wifi.py
```

Wybierz swoją sieć z listy i podaj hasło. Płytka widzi tylko sieci 2,4 GHz. Skrypt pokaże adres strony.

## Pierwsze uruchomienie bez komputera

1. Połącz telefon lub komputer z siecią Wi-Fi `Licznik-XXXX`, hasło `waveshare`.
2. Otwórz http://192.168.4.1 i przejdź do zakładki Konfiguracja.
3. Wpisz swoją sieć Wi-Fi (2,4 GHz) i hasło, dodaj licznik, wybierz model i zapisz.
4. Po restarcie strona działa w Twojej sieci pod adresem http://licznik.local.

Gdy nie znasz prędkości, parzystości lub adresu licznika, użyj przycisku „Wyszukaj” w sekcji Porty RS485.

Jeśli płytka przez 45 s nie połączy się z Wi-Fi, znów włącza sieć `Licznik-XXXX`.

## Home Assistant (MQTT)

Przykład dla brokera EMQX (port 1883), z którym połączony jest też Home Assistant. `<IP brokera>` zamień na jego adres.

1. Panel EMQX (`http://<IP brokera>:18083`) → Access Control → Authentication → użytkownicy: dodaj konto `licznik` z hasłem.
2. Strona płytki → Konfiguracja → Home Assistant (MQTT): wpisz adres brokera i to konto, włącz wysyłanie i zapisz. Obok nagłówka pojawi się „Połączono”.

Przy brokerze Mosquitto wbudowanym w Home Assistanta trzeba w jego ustawieniach sieci udostępnić port 1883.

Każdy licznik pojawi się w integracji MQTT jako osobne urządzenie. Pomiary w kWh można dodać do panelu Energia.
Identyfikatory encji zależą od portu, adresu Modbus i rejestru, więc zmiana nazwy nie kasuje historii.

## Eastron SDM630

Model „Eastron SDM630, wszystkie parametry (85)” odczytuje każdy rejestr z tabeli „Input Registers” dokumentacji Eastron.
Ustawienia fabryczne licznika: adres 1, 9600, 8N1. Dwa liczniki na osobnych portach mogą mieć ten sam adres.

## Aktualizacja przez sieć (OTA)

Wymaga ustawionego hasła do konfiguracji (strona → Konfiguracja → Hasła).

- Z komputera: `.venv/bin/python scripts/wgraj_ota.py` buduje program, wysyła go i sprawdza, czy nowa wersja działa.
- Ze strony: Konfiguracja → Aktualizacja, plik `.pio/build/licznik/firmware.bin`.

Ustawienia zostają. Jeśli nowa wersja się zawiesi albo w 3 minuty nie połączy z siecią, płytka sama wraca do poprzedniej.
Przed wydaniem nowej wersji zmień `FW_VERSION` w `src/ota.h`.

## Dobrze wiedzieć

- Historia wykresu (24 h) jest w pamięci RAM i znika po restarcie. Zmiana listy pomiarów też ją zeruje.
- Limity: 8 liczników, łącznie 200 pomiarów (dwa SDM630 z kompletem parametrów to 170).
- Gdy kilka nadajników ma tę samą nazwę Wi-Fi, płytka wybiera najsilniejszy i w razie potrzeby się przełącza.
- Strona działa po HTTP, bez szyfrowania. Nie wystawiaj jej bezpośrednio do internetu.
- Mapy rejestrów modeli pochodzą z projektu [volkszaehler/mbmd](https://github.com/volkszaehler/mbmd). Porównaj pierwsze odczyty z wyświetlaczem licznika.

## Praca z kodem

```sh
.venv/bin/pio run -t upload          # zbuduj i wgraj przez USB
.venv/bin/pio device monitor         # logi
.venv/bin/pio test -e native         # testy logiki Modbus na komputerze
.venv/bin/pio run -e selftest -t upload   # autotest na płytce, bez licznika (potem wgraj zwykłą wersję)
BROKER=<IP> .venv/bin/pio run -e selftest_mqtt -t upload   # to samo dla MQTT, broker na porcie 18883 (ha / dobre)
```

- `web/index.html`: strona, `src/meter.cpp`: odczyty i historia, `src/net.cpp`: Wi-Fi, `src/mqtt_ha.cpp`: Home Assistant, `src/ota.cpp`: aktualizacja, `src/web.cpp`: API.
- API: `GET /api/data` zwraca bieżące pomiary w JSON, `GET /api/history?d=0&r=0` średnie minutowe.

Zapomniane hasło do konfiguracji (kasuje wszystkie ustawienia): `.venv/bin/pio run -t erase`, a potem `.venv/bin/pio run -t upload`.

Powrót do oryginalnego oprogramowania (kopii z `backup/` nie ma w repozytorium, trzymaj ją osobno):

```sh
.venv/bin/python -m esptool --port /dev/cu.usbmodem1101 write_flash 0 backup/oryginalny-firmware-16MB.bin
```
