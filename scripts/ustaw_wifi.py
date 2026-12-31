"""Ustawia Wi-Fi plytki przez kabel USB i pokazuje adres strony."""
import getpass
import glob
import json
import re
import sys
import time

import serial


def open_port():
    ports = glob.glob("/dev/cu.usbmodem*") + glob.glob("/dev/ttyACM*")
    return serial.Serial(ports[0], 115200, timeout=0.3) if ports else None


def scan(s):
    s.reset_input_buffer()
    s.write(b"\nSCAN\n")
    text, end = "", time.time() + 15
    while time.time() < end and "KONIEC LISTY" not in text:
        text += s.read(1024).decode("utf-8", "replace")
    nets = []
    for line in re.findall(r"\[usb\] SIEC (\{.*\})", text):
        try:
            nets.append(json.loads(line))
        except ValueError:
            pass  # linia uszkodzona w transmisji
    return nets


def signal(rssi):
    return "mocny" if rssi >= -60 else "średni" if rssi >= -75 else "słaby"


def choose(s):
    """Zwraca (nazwa, czy_otwarta)."""
    while True:
        print("Szukam sieci Wi-Fi...")
        nets = scan(s)
        if not nets:
            print("Płytka nie znalazła żadnej sieci 2,4 GHz.")
        for i, n in enumerate(nets, 1):
            print(f"{i:3}. {n['ssid']}  ({signal(n['rssi'])} sygnał{', bez hasła' if n['open'] else ''})")
        while True:
            a = input("Numer sieci, Enter = szukaj ponownie, w = wpisz nazwę ręcznie: ").strip().lower()
            if a == "":
                break
            if a == "w":
                name = input("Nazwa sieci: ").strip()
                if name:
                    return name, False
            elif a.isdecimal() and 1 <= int(a) <= len(nets):
                return nets[int(a) - 1]["ssid"], nets[int(a) - 1]["open"]
            else:
                print("Nie ma takiego numeru na liście.")


def ask_password(ssid):
    while True:
        if input("Pokazywać hasło podczas wpisywania? [T/n]: ").strip().lower() == "n":
            pw = getpass.getpass(f"Hasło do {ssid} (niewidoczne): ")
        else:
            pw = input(f"Hasło do {ssid}: ")
        if pw != pw.strip():
            print("Usunąłem spację z początku lub końca hasła.")
            pw = pw.strip()
        if 8 <= len(pw) <= 63:
            return pw
        print("Hasło Wi-Fi ma od 8 do 63 znaków, spróbuj jeszcze raz.")


def connect(s, ssid, password):
    """Zwraca (port, wynik, tekst); wynik: ok, haslo, blad."""
    s.reset_input_buffer()
    cmd = json.dumps({"ssid": ssid, "pass": password}, ensure_ascii=False)
    s.write(("\nWIFI " + cmd + "\n").encode())
    print("Łączę płytkę z siecią, to potrwa około minuty...")
    text, end, ask = "", time.time() + 75, time.time() + 6
    while time.time() < end:
        try:
            if s and time.time() > ask:  # komunikat mogl zginac przy restarcie, wiec dopytuj
                ask = time.time() + 3
                s.write(b"\nSTAN\n")
            if s is None:
                s = open_port()
            text += s.read(1024).decode("utf-8", "replace") if s else ""
        except (OSError, serial.SerialException):
            s = None  # plytka uruchamia sie ponownie
        if s is None:
            time.sleep(0.3)
        err = re.search(r"\[usb\] BLAD: (.+)\n", text)
        if err:
            return s, "blad", err.group(1).strip()
        ok = re.search(r"Polaczono: (\S+) albo (\S+)", text)
        if ok:
            return s, "ok", f"Gotowe. Strona: {ok.group(2)} albo {ok.group(1)}"
        fail = re.search(r"Nie udalo sie polaczyc.*\n", text)
        if fail and "odrzucil logowanie" in fail.group(0):
            return s, "haslo", "Router odrzucił logowanie. Najczęściej to literówka w haśle, czasem zakłócenia. Spróbuj jeszcze raz (Ctrl+C kończy)."
        if fail:
            return s, "blad", "Płytka nie połączyła się. Sprawdź, czy sieć działa na 2,4 GHz i czy jest w zasięgu."
    return s, "blad", "Brak potwierdzenia z płytki. Odłącz i podłącz USB, potem spróbuj ponownie."


def main():
    s = open_port()
    if not s:
        sys.exit("Nie widzę płytki. Podłącz ją kablem USB.")
    ssid, is_open = choose(s)
    while True:
        s, result, text = connect(s, ssid, "" if is_open else ask_password(ssid))
        if result == "ok":
            print(text)
            return
        if result != "haslo" or is_open:
            sys.exit(text)
        print(text)


if __name__ == "__main__":
    try:
        main()
    except (KeyboardInterrupt, EOFError):
        sys.exit("\nPrzerwano.")
    except serial.SerialException:
        sys.exit("Port USB jest zajęty albo płytka została odłączona. Zamknij monitor portu i spróbuj ponownie.")
