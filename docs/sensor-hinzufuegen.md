# Sensor hinzufügen

Diese Anleitung zeigt, was nötig ist, um einen neuen Sensor in die Firmware einzubauen. Sie ist aus den Mechanismen
im Code abgeleitet. Als Beispiel dient ein erfundener Sensor `foo`. Echte Vorlagen sind
[hdc1080.c](../app/src/sensors/hdc1080/hdc1080.c) (einfach, mit Work Item) und der STCC4 (eigener Treiber).

Zur Übersicht: Der Sensor braucht einen Devicetree-Knoten, eine Kconfig-Option, einen Modulordner, Einträge in
`events.h` und `gatt.c`, einen Eintrag in der YAML, ein phyphox-Experiment und einen Test.

## 1. Devicetree-Knoten und Binding

Den Sensor in [phyfob.dts](../boards/phyphox/phyfob/phyfob.dts) unter dem richtigen Bus eintragen (`&i2c0` oder `&spi1`),
mit `compatible` und Adresse. Interrupt-Pins gehören als `int-gpios` oder `irq-gpios` an den Knoten. Dann einen **Alias**
vergeben, über den der Code das Gerät findet:

```dts
aliases {
	humidity-sensor = &hdc1080;
	foo-sensor = &foo;     /* neu */
};
```

- Gibt es in Zephyr einen Treiber für das `compatible`, ist das Binding schon vorhanden.
- Sonst ein eigenes Binding in [dts/bindings/sensor/](../dts/bindings/sensor/) anlegen. Als Vorlage dienen
  `sensirion,stcc4.yaml` (mit Treiber) und `st,lsm6dsr.yaml` (ohne Treiber).
- Neue Pins kommen in [phyfob-pinctrl.dtsi](../boards/phyphox/phyfob/phyfob-pinctrl.dtsi).
- Einen eigenen Treiber legt man in `drivers/sensor/foo/` an (mit `CMakeLists.txt` und `Kconfig`)
  und trägt ihn in `drivers/sensor/CMakeLists.txt` und `drivers/sensor/Kconfig` ein, wie es `stcc4` zeigt.

## 2. Kconfig und Modulordner

Der Ordner `app/src/sensors/foo/` enthält drei Dateien.

`Kconfig`:

```kconfig
config PHYFOB_SENSOR_FOO
	bool "FOO sensor"
	default y
	depends on DT_HAS_VENDOR_FOO_ENABLED
```

`CMakeLists.txt`:

```cmake
target_sources(app PRIVATE foo.c)
```

Dazu zwei Zeilen im Modulordner `sensors/`: `rsource "foo/Kconfig"` in [sensors/Kconfig](../app/src/sensors/Kconfig) und
`add_subdirectory_ifdef(CONFIG_PHYFOB_SENSOR_FOO foo)` in [sensors/CMakeLists.txt](../app/src/sensors/CMakeLists.txt).
Wegen `depends on DT_HAS_..._ENABLED` verschwindet das Modul, wenn der Devicetree-Knoten fehlt oder ausgeschaltet ist.

## 3. Das Modul schreiben

`foo.c` füllt eine `struct phyfob_sensor_ops` und registriert sich mit `PHYFOB_SENSOR_DEFINE()`. Das Makro legt das Modul in
eine **Iterable Section**, sodass `sensor_common.c`, `gatt.c` und `device_settings.c` alle Sensoren ohne Namensliste finden
(`STRUCT_SECTION_FOREACH`). Beispiel aus `hdc1080.c`:

```c
static const struct phyfob_sensor_ops hdc1080_ops = {
	.init = hdc1080_init,
	.validate = hdc1080_validate,
	.apply_config = hdc1080_apply_config,
	.stop = hdc1080_stop,
	.read_once = hdc1080_read_once,
	.max_conn_interval_ms = hdc1080_max_conn_interval_ms,
};

PHYFOB_SENSOR_DEFINE(hdc1080, SENSOR_ID_HDC1080, LOG_SENSOR_TEMPERATURE | LOG_SENSOR_HUMIDITY,
		     &hdc1080_ops, 0x00, 0x0A);
```

Die letzten Argumente sind die Standard-Konfiguration (was ein Lesen der Config-Characteristic vor dem ersten Schreiben liefert).

Die Operationen ([sensor_common.h](../app/src/sensors/sensor_common.h)):

| Operation | Pflicht | Aufgabe |
|-----------|---------|---------|
| `init` | ja | Hardware in den Ruhezustand bringen. Ein Fehler markiert den Sensor als abwesend. |
| `validate` | ja | Konfiguration prüfen, **ohne die Hardware zu berühren**. Läuft im Bluetooth-Thread. Fehler lehnt den Write ab. |
| `apply_config` | ja | Konfiguration anwenden, Messen starten oder stoppen. Byte 0 ist bei jedem Sensor „enable“. |
| `stop` | ja | Messen beenden, Ruhezustand. |
| `run_started` | nein | Eine Messung beginnt: halbvolle Pakete verwerfen. |
| `read_once` | nein | Eine Messung für den Datalogger (blockierend). |
| `max_conn_interval_ms` | nein | Längstes Verbindungsintervall, mit dem die Konfiguration auskommt. 0 = Sensor aus. |

Regeln:

- Alle Operationen außer `validate` laufen auf der **Sensor-Work-Queue** (`phyfob_sensor_workq()`). Das Modul braucht dafür keine
  Sperren. Ein periodisches Work Item plant sich mit `k_work_schedule_for_queue(phyfob_sensor_workq(), ...)` selbst neu ein.
- Fertige Pakete gehen mit `phyfob_sensor_publish(stream, buf, len)` hinaus. Die Funktion verwirft sie, solange keine
  Messung läuft. Floats packt man mit `phyfob_put_float()` (little endian).
- Der Zeitstempel kommt aus `app_time_from_ticks(k_uptime_ticks())`. Bei Interrupt-Sensoren nimmt man die Ticks im Interrupt,
  nicht beim Auslesen.
- Die Reihenfolge der Sensoren in der Iterable Section ist alphabetisch nach Name (Kommentar in `sensor_common.c`).
  Das zählt, wenn ein Sensor Werte eines anderen braucht (der STCC4 nutzt Temperatur und Luftfeuchtigkeit des HDC1080).
- Die vorhandenen Module benutzen zbus nicht selbst: Alles läuft über `sensor_common.c`.

## 4. Enum-Einträge in `events.h`

In [events.h](../app/src/events/events.h) vor dem jeweiligen `_COUNT`:

```c
enum sensor_id {
	...
	SENSOR_ID_FOO,
	SENSOR_ID_COUNT,
};

enum data_stream {
	...
	STREAM_FOO,
	STREAM_COUNT,
};
```

Liefert der Sensor Werte für den Datalogger, braucht er außerdem ein Bit `LOG_SENSOR_FOO` in der Maske und einen Platz in
`struct phyfob_sample` ([sensor_common.h](../app/src/sensors/sensor_common.h)) und `struct bthome_msg`.

## 5. UUIDs und GATT-Tabelle in `gatt.c`

In [gatt.c](../app/src/ble/gatt.c):

1. UUID der Daten-Characteristic in die Tabelle `uuid_stream[]`, UUID der Config-Characteristic in `uuid_cfg[]`.
   Alle UUIDs folgen dem Muster `cddfXXXX-30f7-4671-8b43-5e40ba53514a` (`PHYFOB_UUID_ENCODE`). Die Nummer muss frei sein.
2. In `BT_GATT_SERVICE_DEFINE(phyfob_svc, ...)` die Zeilen `DATA_CHRC(STREAM_FOO)` und `CFG_CHRC(SENSOR_ID_FOO)` einfügen.

Der Kommentar in `gatt.c` spricht von „einer `SENSOR_CHRCS()`-Zeile“. Ein solches Makro gibt es nicht. Es sind die beiden Zeilen
`DATA_CHRC` und `CFG_CHRC`.

## 6. YAML und Doku

Den Sensor in [phyfob-interface.yaml](../phyfob-interface.yaml) beschreiben (Abschnitt `sensors`, siehe die vorhandenen Einträge).
Danach die Seite [BLE-Schnittstelle](ble-schnittstelle.md) neu erzeugen:

```bash
python tools/gen_ble_docs.py
```

Außerdem eine Modulseite unter `docs/module/` anlegen (Aufbau wie `hdc1080.md`) und sie in `mkdocs.yml` in die Navigation eintragen.

## 7. phyphox-Experiment

Ein Experiment (`*.phyphox`) für den Sensor liegt im Experimente-Repository. Vorlage ist ein vorhandenes Experiment mit dem gleichen
Muster. Die Experimente werden mit `tools/check_experiments.py` gegen die YAML geprüft:

```bash
python tools/check_experiments.py
```

Siehe auch die [Experiment-Checkliste](experimente.md).

## 8. Test

Jeder Sensor hat im Ordner [tests/ble/](../tests/ble/) ein Skript (zum Beispiel `test_hdc1080.py`), das ihn über BLE gegen ein echtes Board
prüft. UUIDs und Byte-Layouts liest `tests/ble/minitest/spec.py` aus `phyfob-interface.yaml`; der neue Sensor muss also zuerst dort stehen. Ein neues Skript nach dem Muster der vorhandenen anlegen und in `test_config.py` die gültigen und ungültigen Config-Werte ergänzen. `run_all.py` fasst die Tests zusammen (siehe [tests/ble/README.md](../tests/ble/README.md)).

!!! note "Noch offen"
    Der Plan (Schritt G1) sieht Unit-Tests auf `native_sim` mit Twister vor (Config-Validierung je Sensor, Record-Packing).
    In `tests/unit/` gibt es dafür die Test-Apps `sensor_config` und `datalog_record`. Wie man sie für das Board baut
    und laufen lässt, steht im Kopf von `tests/unit/build_for_board.sh` und `tests/unit/run_on_board.py`.
    Eine Anleitung, wie man Tests für einen neuen Sensor ergänzt, gibt es noch nicht.

## Wo im Code?

- [app/src/sensors/sensor_common.h](../app/src/sensors/sensor_common.h), [sensor_common.c](../app/src/sensors/sensor_common.c) – Schnittstelle und Gemeinsames
- [app/src/sensors/hdc1080/](../app/src/sensors/hdc1080/) – Beispielmodul
- [app/src/events/events.h](../app/src/events/events.h) – Enums
- [app/src/ble/gatt.c](../app/src/ble/gatt.c) – UUID-Tabellen und GATT-Tabelle
- [boards/phyphox/phyfob/phyfob.dts](../boards/phyphox/phyfob/phyfob.dts) – Devicetree
- [phyfob-interface.yaml](../phyfob-interface.yaml), [tools/gen_ble_docs.py](../tools/gen_ble_docs.py) – Schnittstelle und Doku
