"""Buduje program i wgrywa go na plytke przez siec: wgraj_ota.py [adres] [plik.bin]"""
import base64
import getpass
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def get(url):
    try:
        with urllib.request.urlopen(url + "/api/data", timeout=4) as r:
            return json.load(r)
    except (OSError, ValueError):
        return None


def check_password(url, auth):
    """Osobno przed wysylka, bo przy zlym hasle plytka zamyka polaczenie bez czytania pliku."""
    for _ in range(5):
        try:
            with urllib.request.urlopen(urllib.request.Request(url + "/api/config", headers=auth), timeout=6) as r:
                if not json.load(r).get("adminPassSet"):
                    sys.exit("Najpierw ustaw na stronie płytki hasło do konfiguracji (sekcja Hasła).")
                return
        except urllib.error.HTTPError as e:
            sys.exit("Złe hasło." if e.code == 401 else f"Błąd {e.code}.")
        except OSError:
            time.sleep(2)
    sys.exit("Płytka przestała odpowiadać.")


def upload(url, auth, body):
    headers = {"Content-Type": "application/octet-stream", **auth}
    for attempt in range(1, 4):
        print(f"Wysyłam {len(body) // 1024} KB" + (f" (próba {attempt})" if attempt > 1 else "") + "...")
        try:
            urllib.request.urlopen(urllib.request.Request(url + "/api/ota", body, headers), timeout=60).read()
            return
        except urllib.error.HTTPError as e:
            try:
                sys.exit(json.load(e)["error"])
            except (ValueError, KeyError, OSError):
                sys.exit(f"Płytka odrzuciła plik (błąd {e.code}).")
        except OSError:
            print("Połączenie zostało zerwane.")
            time.sleep(5)
    sys.exit("Nie udało się wysłać pliku. Płytka działa dalej na dotychczasowej wersji.")


def main():
    url = "http://" + (sys.argv[1] if len(sys.argv) > 1 else "licznik.local")
    if len(sys.argv) > 2:
        path = sys.argv[2]
    else:
        pio = os.path.join(os.path.dirname(sys.executable), "pio")
        if subprocess.call([pio, "run", "-s", "-e", "licznik", "-d", ROOT]):
            sys.exit("Budowanie nie powiodło się.")
        path = os.path.join(ROOT, ".pio", "build", "licznik", "firmware.bin")

    before = get(url)
    if not before:
        sys.exit(f"Płytka nie odpowiada pod {url}.")
    print("Obecna wersja:", before.get("fw", "nieznana"))
    password = os.environ.get("LICZNIK_HASLO") or getpass.getpass("Hasło do konfiguracji: ")
    with open(path, "rb") as f:
        body = f.read()
    auth = {"Authorization": "Basic " + base64.b64encode(("admin:" + password).encode()).decode()}
    check_password(url, auth)
    upload(url, auth, body)

    print("Wysłano, czekam na uruchomienie...")
    time.sleep(4)
    end = time.time() + 240
    while time.time() < end:
        now = get(url)
        if now:
            if now.get("fw") == before.get("fw"):
                print("Działa ta sama wersja: plik był identyczny albo płytka wycofała aktualizację.")
            else:
                print("Gotowe. Nowa wersja:", now.get("fw"))
            return
        time.sleep(1)
    sys.exit("Płytka nie wróciła do sieci w 4 minuty.")


if __name__ == "__main__":
    main()
