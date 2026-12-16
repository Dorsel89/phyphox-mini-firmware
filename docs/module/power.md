# Power (Batterie)

!!! note "Stand am Gerät"
    Unit-Test `battery` 5/5 am Board. Hardware-Check (`tests/ble/hwcheck.py`, November 2026): Ladezustand an 45
    Boards gelesen und plausibel.

## Aufgabe

Das Modul misst die Spannung der Knopfzelle, schätzt daraus den Ladezustand in Prozent und veröffentlicht beides
auf dem zbus-Kanal `battery_chan`. Zwei andere Module hören zu:

- Das Bluetooth-Modul setzt daraus den Stand des Standard-Battery-Service (`battery_cb()` in `ble_core.c`).
- Das [FOTA-Modul](fota.md) lehnt ein Firmware-Update ab, wenn die Zelle fast leer ist.

In Firmware v1 gab es dafür die Datei `src/bas.c`. Ihr Aufruf `init_BAS()` war in `main.c` auskommentiert,
v1 hat die Batterie also nie gemessen.

## Dateien

| Datei | Inhalt |
|-------|--------|
| [app/src/power/battery.c](../../app/src/power/battery.c) | Messung mit dem ADC, Zeitplan, Veröffentlichen |
| [app/src/power/battery_curve.c](../../app/src/power/battery_curve.c), [battery_curve.h](../../app/src/power/battery_curve.h) | Umrechnung Spannung in Prozent, reine Funktion ohne Hardware |
| [app/src/power/Kconfig](../../app/src/power/Kconfig) | Einstellungen |
| [app/src/events/events.h](../../app/src/events/events.h) | `struct battery_msg` (percent, millivolt) |
| [boards/phyphox/phyfob/phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) | ADC-Kanal 0 und Knoten `zephyr,user` |
| [tests/unit/battery/](../../tests/unit/battery/) | Unit-Test der Kennlinie |

## Wie gemessen wird

Der Analog-Digital-Wandler des nRF52832 (SAADC) misst die Versorgungsspannung VDD direkt, ohne Spannungsteiler.
Der Messkanal steht im Devicetree: Verstärkung 1/6, interne Referenz, Aufnahmezeit 10 µs, 12 Bit. Die Firmware
erreicht ihn über den Knoten `zephyr,user` und die Zephyr-Funktionen `adc_read_dt()` und
`adc_raw_to_millivolts_dt()`. Bei der ersten Messung nach dem Start gleicht der Wandler seinen Nullpunkt ab
(`calibrate`).

Gemessen wird zu drei Anlässen:

| Anlass | Zeitpunkt |
|--------|-----------|
| Start des Geräts | 1 s nach dem Start |
| neue Verbindung | 2 s nach dem Verbinden |
| danach regelmäßig | alle `CONFIG_PHYFOB_BATTERY_INTERVAL_MINUTES` (Standard 10 Minuten) |

Die Messung nach dem Verbinden hat einen Grund: Eine Knopfzelle zeigt unter Last eine niedrigere Spannung. Solange
eine Verbindung besteht, ist das Funkmodul häufig aktiv, die Zelle zeigt dann eher ihren schwächeren Wert. Die
Messung ist aber **nicht** auf einzelne Funkpakete abgestimmt. Zwei Messungen derselben Zelle können sich deshalb
unterscheiden.

Schlägt eine Messung fehl, veröffentlicht das Modul nichts. Der Battery Service behält dann den letzten echten Wert.

## Von der Spannung zum Prozentwert

`battery_cr2032_percent()` rechnet mit einer Kennlinie aus fünf Punkten und verbindet sie mit Geraden:

| Spannung | Ladezustand |
|----------|-------------|
| 3,00 V und mehr | 100 % |
| 2,90 V | 42 % |
| 2,74 V | 18 % |
| 2,44 V | 6 % |
| 2,10 V und weniger | 0 % |

Die Punkte stammen aus der Funktion `battery_level_in_percent()` in `app_util.h` des Nordic nRF5 SDK. Nordic schreibt
dazu selbst, die Zahlen seien keineswegs genau, weil Temperatur und Last nicht berücksichtigt sind. Der Prozentwert
ist also eine grobe Schätzung: Eine kalte Zelle oder eine Zelle direkt nach einer hohen Datenrate zeigt weniger an,
als sie hat.

## Konfiguration

| Kconfig | Standard | Bedeutung |
|---------|----------|-----------|
| `CONFIG_PHYFOB_BATTERY` | an | Messung einbauen. Ohne sie meldet der Battery Service dauerhaft 100 %. |
| `CONFIG_PHYFOB_BATTERY_INTERVAL_MINUTES` | 10 | Abstand der regelmäßigen Messungen |
| `CONFIG_PHYFOB_BATTERY_INIT_PRIORITY` | 70 | Reihenfolge beim Start |

Der Batteriestand hat **keine** eigene Config-Characteristic. Er läuft über den Standard-Service:
Battery Service `0x180F`, Characteristic `0x2A19`.

## Datenformat

| Ort | Format |
|-----|--------|
| `battery_chan` | `struct battery_msg`: `percent` (uint8), `millivolt` (uint16). Vor der ersten Messung steht dort 100 % und 0 mV. |
| BLE `0x2A19` | 1 Byte, Prozent |

## Stromsparen

!!! note "Noch offen"
    Der Strom einer Messung und der Ruhestrom mit eingeschaltetem ADC-Treiber sind nicht gemessen. Falls der Ruhestrom
    über dem von v1 liegt, ist der ADC ein Kandidat: zum Vergleich mit `CONFIG_PHYFOB_BATTERY=n` bauen.
    Die Maßnahmen der ganzen Firmware stehen auf der Seite [Energie](../energie.md).

## Wo im Code?

- [app/src/power/battery.c](../../app/src/power/battery.c) – `measure_millivolt()`, `measure_work_handler()`, `conn_state_cb()`
- [app/src/power/battery_curve.c](../../app/src/power/battery_curve.c) – `battery_cr2032_percent()`
- [app/src/ble/ble_core.c](../../app/src/ble/ble_core.c) – `battery_cb()`, Hörer von `battery_chan`
- [boards/phyphox/phyfob/phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) – ADC
