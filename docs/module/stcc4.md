# STCC4 (CO₂)

!!! note "Stand am Gerät"
    Am Board A50: BLE-Test `stcc4`. Hardware-Check (`tests/ble/hwcheck.py`, November 2026): Messung an 43,
    Nachkalibrierung (`hw-co2cal`) an 42 Boards bestanden.

## Aufgabe

Das Modul misst die CO₂-Konzentration mit dem Sensirion STCC4 (I2C0, Adresse `0x64`) und sendet sie als Notifications
an phyphox. Außerdem kann es eine erzwungene Nachkalibrierung (forced recalibration) auslösen. Beim Messen läuft der Sensor im Dauerbetrieb (ein Ergebnis je Sekunde). Für den Datalogger macht er Einzelmessungen und schläft dazwischen (Kommentar in `stcc4.c`).

Für den Sensor gibt es einen eigenen Zephyr-Treiber im Repository (Binding `sensirion,stcc4`). Er ist ein
Out-of-tree-Treiber, siehe Plan, Schritt C5.

## Dateien

| Datei | Inhalt |
|-------|--------|
| [app/src/sensors/stcc4/stcc4.c](../../app/src/sensors/stcc4/stcc4.c) | Sensor-Modul |
| [app/src/sensors/stcc4/Kconfig](../../app/src/sensors/stcc4/Kconfig) | `PHYFOB_SENSOR_STCC4` |
| [drivers/sensor/stcc4/stcc4.c](../../drivers/sensor/stcc4/stcc4.c) | Zephyr-Treiber des Chips |
| [drivers/sensor/stcc4/Kconfig](../../drivers/sensor/stcc4/Kconfig) | `STCC4` |
| [dts/bindings/sensor/sensirion,stcc4.yaml](../../dts/bindings/sensor/sensirion,stcc4.yaml) | Binding |
| [include/drivers/sensor/stcc4.h](../../include/drivers/sensor/stcc4.h) | Header des Treibers |

## Konfiguration

Config-Characteristic `cddf100c`: Byte 0 ist `0x00` aus, `0x01` an, `0x02` Nachkalibrierung. Byte 1 ist das Messintervall
in Einheiten von 100 ms (mindestens 1000 ms). Bei `0x02` bedeutet Byte 1 den Referenzwert in Einheiten von 10 ppm. Der Sensor misst vor der Nachkalibrierung 30 s lang.
Siehe [BLE-Schnittstelle, STCC4](../ble-schnittstelle.md#sensor-stcc4-config).

## Datenformat

Daten-Characteristic `cddf100b`, ein Frame mit 8 Byte pro Notification (float32, little endian):

| Offset | Feld | Einheit |
|--------|------|---------|
| 0 | CO₂ | ppm |
| 4 | Zeitstempel `t` | s seit Start |

Liefert eine Messung keinen Wert, wird laut YAML keine Notification gesendet. Details:
[BLE-Schnittstelle, Daten](../ble-schnittstelle.md#sensor-stcc4-data).

## Stromsparen

Laut Code geht der Sensor in den Schlafmodus (`STCC4_MODE_SLEEP`), wenn nicht gemessen wird. Für eine Datalogger-Messung weckt ihn der Treiber,
macht eine Einzelmessung (laut Kommentar 0,5 s) und legt ihn wieder schlafen.

!!! note "Noch offen"
    Gemessen ist der Strom im Dauerbetrieb: 929 µA im Mittel bei 1 s Intervall, etwa 3,4 mA je Messung
    ([Energie](../energie.md)). Der Strom der Einzelmessung für den Datalogger ist nur zusammen mit den anderen
    Sensoren gemessen (etwa 0,9 mC je Datensatz, fast alles STCC4).

## Wo im Code?

- [app/src/sensors/stcc4/](../../app/src/sensors/stcc4/) – Modul
- [drivers/sensor/stcc4/](../../drivers/sensor/stcc4/) – Treiber
- [boards/phyphox/phyfob/phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) – Knoten `stcc4`
- [phyfob-interface.yaml](../../phyfob-interface.yaml) – Abschnitt `sensors.stcc4`
