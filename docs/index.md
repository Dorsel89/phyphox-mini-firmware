# phyphox:mini Firmware v2

Diese Dokumentation beschreibt die Firmware des **phyphox:mini** (Board-Name `phyfob`).
Das Gerät ist ein Schlüsselanhänger (31 mm) mit Knopfzelle. Es misst Beschleunigung,
Drehrate, Luftdruck, Temperatur, Luftfeuchtigkeit und CO₂ und schickt die Werte per
Bluetooth LE an die Smartphone-App **phyphox**. Einsatz ist der Unterricht (MINT).

!!! note "Stand"
    Die Firmware v2 ist ein Umbau der Firmware v1 (ausgehend von Version 1.1.3). Die letzte v1 ist 1.2.0
    (Tag `v1.2.0`). Von v1 auf v2 geht es nur einmal per Kabel, siehe [Bauen und Flashen](bauen-und-flashen.md#flashen).

    Getestet (November 2026):

    - 56 Boards per Kabel auf 2.0.0 geflasht (`tools/flash_v2.py`, Protokoll `tools/flash_v2_history.csv`),
      seit dem 13.11. mit dem eigenen Signierschlüssel;
    - Hardware-Check an 45 dieser Boards (`tests/ble/hwcheck.py`, Ergebnisse in `tests/ble/results/`);
    - BLE-Tests in `tests/ble/` und Unit-Tests am Board A50;
    - Update über Bluetooth 2.0.0 → 2.0.1 und Rückfall bei unbestätigtem Image an A50;
    - Stromverbrauch mit dem PPK2 an A50 ([Energie](energie.md));
    - Experimente in der phyphox-App an A50 (`tests/phyphox_app/STAND_2026-11-13.md`).

    Wo eine Seite keine Messung nennt, beschreibt sie den Code, nicht gemessenes Verhalten. Gebaut wird mit
    NCS v3.4.2 (die Version in `west.yml`, installiert unter `C:/ncs/v3.4.2`).

## Das Gerät

| Teil | Funktion | Bus |
|------|----------|-----|
| nRF52832 (512 KB Flash, 64 KB RAM) | Mikrocontroller + Bluetooth LE | – |
| BMP581 | Druck, Temperatur | SPI1 (+ DRDY-Interrupt P0.17) |
| LSM6DSR | Beschleunigung, Drehrate | SPI1 (+ INT P0.11) |
| HDC1080 | Temperatur, Luftfeuchtigkeit | I2C0 |
| STCC4 | CO₂ | I2C0 |
| AT25FF161A (2 MB) | Datalogger + Update-Slot für FOTA | SPI2 |

Der Gerätename im Advertising lautet `phyphox:mini <1–2 Buchstaben><2-stellige Nr.>`,
zum Beispiel `phyphox:mini A19` oder `phyphox:mini AB19`.

## Was die Firmware tut

- **GATT-Server:** Pro Sensor gibt es eine Daten-Characteristic (Notify) und eine
  Config-Characteristic (Lesen/Schreiben). phyphox schreibt die Konfiguration und
  empfängt die Messwerte. Die Schnittstelle steht auf der Seite
  [BLE-Schnittstelle](ble-schnittstelle.md).
- **Messen auf Kommando:** Erst wenn phyphox den Start-Befehl schickt, sendet das Gerät
  Daten (siehe [Zustandsautomat](zustandsautomat.md)).
- **Datalogger:** Auch ohne Handy Werte in den externen Flash schreiben und später
  auslesen ([Datalogger](module/datalog.md)). Der Code dafür liegt in `app/src/datalog/`.
- **BTHome:** Sensorwerte im Advertising, damit z. B. Home Assistant sie ohne Verbindung
  liest ([Bluetooth](module/ble.md)).
- **Update per Funk (FOTA):** MCUboot + MCUmgr/SMP ([FOTA](module/fota.md)). Der Code liegt in `app/src/fota/`, der Build mit Bootloader
  ist möglich. Ausgelieferte Images müssen mit dem eigenen Signierschlüssel gebaut werden, ohne ihn signiert
  der Build mit dem öffentlichen MCUboot-Entwicklungsschlüssel ([Signierschlüssel](module/fota.md#signierschlussel)).
- **Energie sparen:** Das Gerät läuft von einer Knopfzelle ([Energie](energie.md)).

Die Firmware ist **ereignisgetrieben**: Module rufen sich nicht gegenseitig auf, sondern
senden Nachrichten über Kanäle (zbus). Das erklärt die [Architektur](architektur.md).

## Schnellstart

1. Toolchain und SDK installieren, Firmware bauen: [Bauen und Flashen](bauen-und-flashen.md).
2. Wenn Zephyr neu ist: [Zephyr in 10 Minuten](zephyr-in-10-minuten.md).
3. Den Weg einer Nachricht verstehen: [Architektur](architektur.md), dort das Sequenzdiagramm
   „Was passiert, wenn phyphox auf ▶ drückt?“.
4. Einen neuen Sensor einbauen: [Sensor hinzufügen](sensor-hinzufuegen.md).
5. Nachschlagen: [Glossar](glossar.md), [Events](events.md), [BLE-Schnittstelle](ble-schnittstelle.md).

Die API-Referenz aus den Code-Kommentaren (Doxygen) liegt nach dem Bau der Doku unter
<a href="api/index.html">api/</a> (Bauanleitung in `docs/README.md`).

## Wo im Code?

| Was | Wo |
|-----|----|
| Anwendung | [app/](../app/) |
| Einstieg (`main()`) | [app/src/main.c](../app/src/main.c) |
| Board-Definition (Devicetree) | [boards/phyphox/phyfob/](../boards/phyphox/phyfob/) |
| Eigene Treiber | [drivers/](../drivers/) |
| BLE-Beschreibung (maschinenlesbar) | [phyfob-interface.yaml](../phyfob-interface.yaml) |
