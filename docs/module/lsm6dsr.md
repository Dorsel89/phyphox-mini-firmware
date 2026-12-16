# LSM6DSR (Beschleunigung, Drehrate)

!!! note "Stand am Gerät"
    Am Board A50: BLE-Test `lsm6dsr` 34/34, Zeitstempel gegen die PC-Uhr geprüft. Hardware-Check
    (`tests/ble/hwcheck.py`, November 2026): 44 von 45 Boards bestanden.

## Aufgabe

Das Modul misst Beschleunigung und Drehrate mit dem ST LSM6DSR und sendet sie als Notifications an phyphox.
Der Sensor hängt an SPI1 (Chip-Select P0.15, Interrupt P0.11, bis 8 MHz). Beschleunigung und Drehrate haben je eine
Daten-Characteristic, aber **eine gemeinsame Config-Characteristic**.

Für den Sensor gibt es keinen Zephyr-Sensortreiber. Das Modul spricht den Chip direkt über die ST-Registerbibliothek
(`hal_st`, „stmemsc“) an, weil es rohe FIFO-Frames mit bis zu 6,6 kHz überträgt (siehe Binding
[st,lsm6dsr.yaml](../../dts/bindings/sensor/st,lsm6dsr.yaml)).

Anders als v1, das den Prozessor für jedes Sample weckte, sammelt der Sensor die Samples in seinem **FIFO** und löst INT1 aus,
sobald so viele bereitliegen, wie in eine Notification passen (Watermark). Der Prozessor liest sie dann in einem Zug. Bei
6,6 kHz ist das ein Aufwachen je 40 Samples.

Der Chip hat drei Betriebsarten (`enum mode` in `lsm6dsr.c`): aus, **live** (Notifications an phyphox) und **log**
(eine Bewegungsaufnahme des [Datenloggers](datalog.md#bewegungs-logger), ohne Verbindung). Beide nutzen denselben FIFO und
dieselbe Zeitbasis. Konfiguration und Auslesen laufen in beiden Fällen nur auf der Sensor-Work-Queue.

## Dateien

| Datei | Inhalt |
|-------|--------|
| [app/src/sensors/lsm6dsr/lsm6dsr.c](../../app/src/sensors/lsm6dsr/lsm6dsr.c) | Sensor-Modul: live und log |
| [app/src/sensors/lsm6dsr/lsm6dsr_cfg.c](../../app/src/sensors/lsm6dsr/lsm6dsr_cfg.c) | Prüfen und Zerlegen der Config |
| [app/src/sensors/lsm6dsr/lsm6dsr_fifo.c](../../app/src/sensors/lsm6dsr/lsm6dsr_fifo.c) | FIFO-Wörter zu Messzeitpunkten zusammensetzen (reine Funktion, Unit-Test `tests/unit/lsm6dsr_fifo`) |
| [app/src/sensors/lsm6dsr/Kconfig](../../app/src/sensors/lsm6dsr/Kconfig) | `PHYFOB_SENSOR_LSM6DSR`, `PHYFOB_LSM6DSR_FIFO_BURST`, `PHYFOB_LSM6DSR_SETTLE_SAMPLES` (2), `PHYFOB_LSM6DSR_GYRO_SETTLE_MS` (80) |
| [dts/bindings/sensor/st,lsm6dsr.yaml](../../dts/bindings/sensor/st,lsm6dsr.yaml) | Binding |

## Konfiguration

Config-Characteristic `cddf1002` mit sechs Bytes: Bitmaske ein/aus (Bit 0 Beschleunigung, Bit 1 Drehrate),
Datenrate (12,5 Hz bis 6667 Hz), Bereich Beschleunigung, Bereich Drehrate, Format (float32 oder int16) und
Samples pro Paket. Die Tabellen stehen auf der generierten Seite
[BLE-Schnittstelle, LSM6DSR-Konfiguration](../ble-schnittstelle.md#sensor-lsm6dsr_shared_config-config).

Byte 6 wird ignoriert („average“ in den v1-Experimenten). Als Samples pro Paket sind 1 bis 15 (float) oder 1 bis 40 (int16) erlaubt.

Die v1-Firmware prüfte „Samples pro Paket“ nicht und konnte ihren Puffer überlaufen lassen. In v2 prüft `lsm6dsr_validate()`
Länge, Datenrate, Bereiche, Format und Paketgröße, bevor `gatt.c` den Write annimmt. Ungültige Werte führen zum
ATT-Fehler `BT_ATT_ERR_VALUE_NOT_ALLOWED`.

## Datenformat

Das Format hängt vom Config-Feld `format` ab:

| Format | Frame | Notification |
|--------|-------|--------------|
| float32 (`format = 0`) | 16 Byte: `t`, `x`, `y`, `z` (float32) | `16 × event_size` Byte, höchstens 15 Frames |
| int16 (`format = 1`) | 6 Byte: `x`, `y`, `z` (int16, rohe LSB) | `4 + 6 × event_size` Byte (4 Byte Header `t0`), höchstens 40 Frames |

Zeitstempel: Der FIFO liefert Samples ohne Zeit. Der Zeitpunkt des Watermark-Interrupts gilt als Zeit des neuesten Samples im FIFO,
die anderen Samples werden mit der Abtastperiode davor eingeordnet. Die Periode wird über den ganzen Lauf von Interrupt zu
Interrupt gemessen, weil die echte Rate einige Prozent von der Nennrate abweicht (Kommentar in `lsm6dsr.c`).
Ein Interrupt, der während des Auslesens kommt, liefert keinen Zeitpunkt, weil sich der Füllstand dabei schon verändert hat.

Nach dem Einschalten verwirft das Modul die ersten Werte jedes Sensors: `PHYFOB_LSM6DSR_SETTLE_SAMPLES` (2), beim Gyroskop
mindestens die Werte der ersten `PHYFOB_LSM6DSR_GYRO_SETTLE_MS` (80 ms), denn es schwingt etwa 40 ms ein.

## Bewegungsaufnahme (log)

Auf `motion_ctrl_chan` startet und beendet der [Datenlogger](datalog.md#bewegungs-logger) eine Aufnahme (12,5 bis 208 Hz).
Das Modul setzt die FIFO-Wörter mit `lsm6dsr_fifo_asm_word()` zu Messzeitpunkten zusammen (Beschleunigung vor Drehrate, ein Wort je
Sensor mit gleichem Tag-Zähler) und legt sie in Blöcke von `PHYFOB_MOTIONLOG_BLOCK_SIZE` Byte. Jeder Block geht mit der Zeit seines
ersten Werts, der Periode und dem Merker „gemessen“ in die Warteschlange `motion_q`. Ist sie voll, bleibt der Rest im FIFO und das Modul
versucht es nach 20 ms erneut. Bei einem FIFO-Überlauf verwirft es den Inhalt, startet den FIFO neu und markiert eine Lücke.
Eine Live-Konfiguration aus phyphox beendet eine laufende Aufnahme zuerst (letzter Block mit Merker „Ende“). Das Ende einer
Live-Messung (`ops->stop`) lässt eine Aufnahme dagegen weiterlaufen.

Im float-Format sind die Werte in m/s² bzw. °/s. Im int16-Format muss der Empfänger den Skalierungsfaktor des
eingestellten Bereichs anwenden. Der Zeitstempel steht im float-Format **vor** den Werten, im int16-Format nur
einmal im Header. Faktoren und Details: [BLE-Schnittstelle, Beschleunigung](../ble-schnittstelle.md#sensor-lsm6dsr_accelerometer-data)
und [Drehrate](../ble-schnittstelle.md#sensor-lsm6dsr_gyroscope-data).

## Stromsparen

Der FIFO mit Watermark-Interrupt soll den Strombedarf bei hohen Raten senken, weil der Prozessor seltener aufwacht. Das ist die Absicht
des Codes, nicht gemessen.

!!! note "Noch offen"
    Es gibt keine v2-Messung und keinen Test auf Hardware. Die Kconfig-Option `PHYFOB_LSM6DSR_FIFO_BURST` (Standard `y`) liest alle
    FIFO-Wörter eines Pakets in einem SPI-Transfer. Laut ihrer Hilfe ist das **auf einem LSM6DSR noch nicht bestätigt**. Bei Müllwerten
    nach dem ersten Sample soll sie ausgeschaltet werden.

## Wo im Code?

- [app/src/sensors/lsm6dsr/](../../app/src/sensors/lsm6dsr/) – Modul
- [app/src/sensors/sensor_common.h](../../app/src/sensors/sensor_common.h) – Schnittstelle
- [app/src/events/events.h](../../app/src/events/events.h) – `motion_ctrl_chan`, `struct motion_block`, `motion_q`
- [boards/phyphox/phyfob/phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) – Knoten `lsm6dsr` an `&spi1`
- [phyfob-interface.yaml](../../phyfob-interface.yaml) – Abschnitte `sensors.lsm6dsr_*`
