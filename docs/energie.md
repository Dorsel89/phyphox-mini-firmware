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

!!! note "Noch offen"
    Es gibt keine Messung der v2-Firmware. Die Tabelle v1 gegen v2 (Plan, Schritt F2), Stromverläufe einer Notification und
    eines Datalog-Schreibvorgangs sowie die Laufzeitabschätzung je Nutzungsszenario fehlen.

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
