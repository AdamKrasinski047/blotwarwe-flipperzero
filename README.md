# 📡 [ESP32] WiFi Analyzer — Flipper Zero (Momentum) + WiFi Dev Board

Pasywny analizator WiFi dla Flippera Zero na firmware **Momentum**, który działa z oficjalną płytką **WiFi Dev Board (ESP32-S2)**.

| Ekran | Co robi |
|---|---|
| **Networks** | Lista sieci posortowana od najsilniejszego sygnału (SSID, kanał, dBm, paski zasięgu). Odświeża się na żywo co ~2 s. Kursor zostaje na wybranej sieci, nawet gdy lista zmienia kolejność. |
| **Hunter** (OK na sieci) | Wykres RSSI w czasie i pionowy miernik siły sygnału. **OK** włącza dźwięk jak w liczniku Geigera: im bliżej routera, tym szybciej klika. Skanuje tylko jeden kanał, więc odświeża się kilka razy na sekundę. |
| **Channel graph** | Słupki zajętości kanałów 1–13. ←/→ wybiera kanał, a pole **Rec** podpowiada najmniej zatłoczony z kanałów 1, 6 i 11. Przydatne przy ustawianiu własnego routera. |
| **Radar** | Animowany radar z obracającą się wiązką. Kropki to sieci: im bliżej środka, tym silniejszy sygnał. Z boku widać nazwę sieci, nad którą właśnie przechodzi wiązka. |
| **Log to SD** | Zapisuje każdy skan do CSV w `SD:/apps_data/esp_wifi_analyzer/scan_RRRRMMDD_GGMMSS.csv`. Na liście sieci pojawia się wtedy znacznik `REC`. |

> ESP32 tylko **nasłuchuje** ramek beacon (passive scan). Nie wysyła żadnych ramek, nie łączy się z sieciami i niczego w nich nie zmienia.

> ESP32-S2 nie ma Bluetooth, więc aplikacja obsługuje tylko WiFi 2.4 GHz.

## Struktura

```
esp32_firmware/   firmware dla ESP32-S2 (PlatformIO + Arduino)
flipper_app/      aplikacja .fap dla Flippera (ufbt, SDK Momentum)
release/          gotowe pliki: .fap i scalony .bin dla ESP32
```

## Instalacja (gotowe pliki z `release/`)

### 1. Wgraj firmware na ESP32-S2

1. Odłącz płytkę od Flippera i podłącz ją do komputera kablem USB-C.
2. Wejdź w tryb bootloadera: przytrzymaj **BOOT**, naciśnij i puść **RESET**, potem puść **BOOT**.
3. Wgraj plik:
   ```bash
   pip install esptool
   esptool.py --chip esp32s2 write_flash 0x0 release/wifi_analyzer_esp32s2_merged.bin
   ```
   Zamiast tego możesz użyć przeglądarkowego https://espressif.github.io/esptool-js/ (adres `0x0`).
4. Naciśnij **RESET**.

### 2. Wgraj aplikację na Flippera

Skopiuj `release/esp_wifi_analyzer.fap` na kartę SD do `SD:/apps/GPIO/ESP/`, na przykład przez qFlipper. Aplikacja pojawi się w **Apps → GPIO → ESP → [ESP32] WiFi Analyzer**.

### 3. Uruchom

Włóż płytkę do złącza GPIO i uruchom aplikację. Zasilanie 5V włącza się samo. Po chwili ekran „Waiting for ESP32...” zmieni się na listę sieci.

## Kompilacja ze źródeł

```bash
python3 -m pip install ufbt platformio

# Flipper (SDK Momentum)
cd flipper_app
ufbt update --index-url=https://up.momentum-fw.dev/firmware/directory.json --channel=release
ufbt              # -> dist/esp_wifi_analyzer.fap
ufbt launch       # kompiluje, wgrywa i uruchamia przez USB

# ESP32-S2
cd ../esp32_firmware
pio run                 # kompilacja
pio run -t upload       # wgranie (w trybie BOOT)
```

Sprawdzone na SDK `mntm-012` (API 87.1).

## Protokół UART (115200 8N1, linie zakończone `\n`)

| Kierunek | Linia | Znaczenie |
|---|---|---|
| F → E | `PING` | sprawdzenie połączenia → `PONG,WIFIAN,<ver>` |
| F → E | `SCAN <kanał> <ms>` | pasywny skan; kanał `0` = wszystkie, `ms` = czas na kanał |
| F → E | `INFO` | → `INFO,<chip>,<mac>` |
| E → F | `READY,WIFIAN,<ver>` | ESP32 wystartował |
| E → F | `BEGIN,<n>` / `AP,<rssi>,<ch>,<auth>,<bssid>,<ssid>` / `END,<ms>` | wyniki skanu |
| E → F | `ERR,<powód>` | błąd |

Protokół jest celowo prosty, więc łatwo dodać własne komendy po obu stronach. Po stronie ESP32 robisz to w `handle_command()` w [main.cpp](esp32_firmware/src/main.cpp), a po stronie Flippera w `wa_handle_line()` w [worker.c](flipper_app/worker.c).

## Architektura aplikacji

- [wifi_analyzer.c](flipper_app/wifi_analyzer.c): menu, ekran pomocy, włączanie sprzętu (wyłącza moduł Expansion na USART, włącza 5V, startuje wątek UART) i sprzątanie po wyjściu.
- [worker.c](flipper_app/worker.c): osobny wątek, który obsługuje UART, parsuje linie od ESP32, planuje skany i zapisuje logi CSV.
- [views.c](flipper_app/views.c): cztery własne ekrany oraz timer 20 ms do animacji radaru i kliknięć Geigera.

## Rozwiązywanie problemów

- **„USART busy!”**: inna aplikacja (np. USB-UART Bridge) trzyma port. Zamknij ją.
- **„Waiting for ESP32...”** nie znika: sprawdź, czy firmware jest wgrany i płytka dobrze siedzi w złączu. Możesz też włączyć 5V ręcznie: GPIO → 5V on GPIO.
- **Brak kanałów 12–13**: ESP32 domyślnie używa ustawień regionu, w których te kanały są dostępne. Jeśli ich nie widać, w okolicy nie ma sieci na tych kanałach.
