# Energie

Das Gerät läuft von einer Knopfzelle (CR2032, laut Plan etwa 220 mAh). Der Stromverbrauch im Ruhezustand
entscheidet über die Laufzeit. Das Ziel der v2 ist, in **keinem Zustand schlechter als v1** zu sein, und bei
aktiver Messung besser.

## Messwerte v1 (Referenz)

Die Referenzmessung der Firmware v1 mit dem PPK2 liegt in [Messung v1](baseline/strom-v1.md). Die Tabelle ist
größtenteils noch leer. Bekannt sind frühere Messungen:

| Zustand | Wert | Quelle |
|---------|------|--------|
| Power Down | ca. 5,5 µA | frühere Messung, laut Baseline mit PPK2 zu bestätigen |
| Advertising, 2 s Intervall (Mittel) | ca. 12,7 µA | frühere Messung, laut Baseline mit PPK2 zu bestätigen |

!!! warning "Widerspruch in den Quellen"
    Der Arbeitsplan nennt für v1 „Idle 7,8 µA“ und „Mittel bei 2 s Advertising 12,7 µA“. Die Baseline und die
    Projektnotizen nennen 5,5 µA für „Power Down“. Ob „Idle“ und „Power Down“ derselbe Zustand sind, geht aus den
    Quellen nicht hervor. Das klärt die PPK2-Messung.

## Messwerte v2 (2026-11-13)

Board A50, Firmware 2.0.0 (`build_v2_fota`), PPK2 als Amperemeter, 2,994 V an VIN, J-Link abgezogen. Windows-PC als
Gegenstelle. Alle Zustände in einem Durchgang ohne Neustart dazwischen, je 60 s (Advertising 120 s). Rohwerte:
`tools/power/results/summary.csv`.

| Zustand | Mittel | Median | Bemerkung |
|---------|--------|--------|-----------|
| Advertising, 2 s Intervall | **12,8 µA** | 7,1 µA | Datenlogger aus. Ereignis alle 2,0 s, je ca. 3,6 ms und 10,5 µC |
| Schnelles Advertising nach dem Trennen | 200 µA | 6,8 µA | 15 s ab `disconnect()`; Windows hält die Verbindung davon noch ca. 3,1 s |
| Verbunden, keine Messung | 17,4 µA | 7,1 µA | Aufwachen etwa alle 450 ms (Peripheral Latency) |
| HDC1080, 1 s | 28,8 µA | 7,0 µA | etwa 11 µA mehr als „verbunden“ |
| STCC4, 1 s | 929 µA | 71 µA | der Sensor zieht bei jeder Messung etwa 3,4 mA |
| LSM6DSR, 104 Hz, Acc+Gyr, float | 1,53 mA | 1,33 mA | Grundlast nie unter 1,22 mA: der Sensor selbst (Datenblatt: ca. 1,2 mA im High-Performance-Modus) |
| LSM6DSR, 6667 Hz, Acc+Gyr, int16 | 5,05 mA | 5,12 mA | |
| BMP581, Standardkonfiguration (1x OS) | 1,71 mA | 1,67 mA | Continuous-Modus, ca. 500 Werte/s |
| Datenlogger, alle 4 Sensoren, alle 10 s | 102 µA | 7,3 µA | getrennt; etwa 0,9 mC je Datensatz, fast alles STCC4 |

Abgeleitet (gerechnet, nicht gemessen):

- Datenlogger mit allen Sensoren alle 300 s (Standard): 12,8 µA + 0,9 mC / 300 s ≈ **16 µA**.
- Grobe Laufzeit mit 220 mAh: nur Advertising ≈ 17 000 h ≈ 2 Jahre, mit Datenlogger (300 s) ≈ 13 700 h ≈ 1,6 Jahre.
  Selbstentladung und der Kapazitätsverlust der Zelle bei Stromspitzen sind nicht berücksichtigt.
- Advertising im Ruhezustand ist mit 12,8 µA gleich dem früheren v1-Wert (12,7 µA, nicht mit PPK2 gemessen).

!!! note "Noch offen"
    Die v1-Firmware ist nicht mit dem PPK2 nachgemessen, die Tabelle v1 gegen v2 (Plan, Schritt F2) gibt es also nur
    für das Advertising. Mögliche Einsparungen, nicht umgesetzt: LSM6DSR bei niedrigen Raten im Low-Power- bzw.
    Normal-Modus statt High-Performance; BMP581 nicht im Continuous-Modus, sondern mit einer festen, kleineren Rate.
    Gemessen mit Windows als Gegenstelle; mit Handys können die Verbindungsparameter und damit „verbunden“ anders ausfallen.

## Messanleitung

Aufbau, Verkabelung und Aufruf des Messskripts stehen in [tools/power/README.md](../tools/power/README.md). Das
Skript [measure.py](../tools/power/measure.py) misst einen Zustand mit dem Nordic Power Profiler Kit II (PPK2) und
speichert Mittelwert, Spitze und Rohdaten. Ein Netzteil statt der Knopfzelle verwenden, aber die Strombegrenzung nicht
zu klein wählen (mindestens 100 mA laut Projektnotizen, sonst startet das Gerät beim Löschen des Flash neu).

## Was die Firmware für den Energiebedarf tut

Das sind die **gesetzten Maßnahmen**, nicht gemessene Einsparungen:

| Maßnahme | Wo |
|----------|----|
| Logging, UART-Konsole, `printk` und Boot-Banner aus | [app/prj.conf](../app/prj.conf) |
| Debug-Ausgabe nur über das Overlay `debug.conf` | [app/overlays/debug.conf](../app/overlays/debug.conf) |
| DC/DC-Wandler an (Spulen sind auf der Platine) | [phyfob.dts](../boards/phyphox/phyfob/phyfob.dts), `&reg` |
| 32,768-kHz-Quarz statt RC-Oszillator | [Kconfig.defconfig](../boards/phyphox/phyfob/Kconfig.defconfig) |
| Pin-Flanken per SENSE statt GPIOTE-Kanälen | `&gpio0` in `phyfob.dts` |
| Sleep-Zustände der Pins für I2C und SPI (`pinctrl-1`) | `phyfob.dts` |
| `CONFIG_PM_DEVICE` und `CONFIG_PM_DEVICE_RUNTIME` an | `prj.conf` |
| Externer Flash im Devicetree mit Deep Power Down angegeben (`has-dpd`, Ein- und Austrittszeiten) | `phyfob.dts` |
| Advertising im Ruhezustand mit 2 s Intervall | [adv.c](../app/src/ble/adv.c) |
| Verbindungsparameter aus der Sensorlast, Peripheral Latency 9 im entspannten Fall | [device_settings.c](../app/src/ble/device_settings.c) |
| Sensoren aus, sobald die Verbindung endet | [sensor_common.c](../app/src/sensors/sensor_common.c) |

Dazu kommt die Regel des Plans: keine Polling-Schleifen, nur Interrupts und Work Items, keine dauerhaft laufenden Timer im Ruhezustand.

!!! note "Noch offen"
    Ob die Geräte (Sensoren, externer Flash, Busse) tatsächlich in den Ruhezustand gehen, wenn nicht gemessen wird, ist nicht
    geprüft. Ebenso nicht festgelegt: die TX-Leistung des Advertisings (Plan, Schritt F1: Reichweite gegen Strom abwägen).
    Wie viel jede Maßnahme spart, ist nicht gemessen.

## Wo im Code?

- [app/prj.conf](../app/prj.conf) – Energie-Einstellungen
- [boards/phyphox/phyfob/phyfob.dts](../boards/phyphox/phyfob/phyfob.dts), [Kconfig.defconfig](../boards/phyphox/phyfob/Kconfig.defconfig) – Hardware
- [app/src/ble/adv.c](../app/src/ble/adv.c), [device_settings.c](../app/src/ble/device_settings.c) – BLE-Intervalle
- [tools/power/](../tools/power/) – Messskript
- [docs/baseline/strom-v1.md](baseline/strom-v1.md) – Referenztabelle v1
