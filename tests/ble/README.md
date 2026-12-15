# phyphox:mini Testskripte (Firmware v2)

> **Diese Suite ist noch nie gegen ein v2-Gerät gelaufen.** Sie wurde aus dem
> v2-Code in `app/src/` und aus `phyfob-interface.yaml` abgeleitet und ist nur
> auf Syntax geprüft (`py_compile`, `--help`, Import von `minitest.spec`); die
> Auswertung von `test_datalog_time.py` ist zusätzlich mit selbst erzeugten
> Messreihen und einem Software-Modell des Loggers durchgespielt (prüft die Tests,
> nicht die Firmware). Was
> sie als Annahme über die Firmware macht, steht unten im Abschnitt
> „Annahmen“. Beim ersten Lauf gegen ein Board ist ein Fehlschlag ebenso gut ein
> Fehler in einem Test wie ein Fehler in der Firmware.

Automatische Tests für die BLE-Schnittstelle eines phyphox:mini. Jeder Sensor
hat ein eigenes Skript, `run_all.py` fasst alles in einem Durchlauf zusammen.

**Diese Suite testet nur Firmware v2** (Ordner `app/`). Die Suite für v1 liegt
auf dem Branch `main` (`tests/`). Ihre Messwerte (`tests/results/`) bleiben dort
als v1-Protokoll liegen; die Suite hier schreibt nach `tests/ble/results/`,
damit sich v1- und v2-Daten nie vermischen.

Neben Bestanden/Durchgefallen schreibt jeder Test **benannte Messwerte** in eine
fortlaufende Sammeldatei. Dadurch lässt sich dasselbe Board in einem Jahr erneut
messen und vergleichen — etwa um zu sehen, ob der Gyro-Nullpunkt gewandert ist
oder das Rauschen zugenommen hat.

## Voraussetzungen

```
pip install bleak pyyaml
pip install smpclient     # nur für den Reset-Test über BLE (siehe unten)
```

`bleak` ab Version 3 wird empfohlen: Dort tragen abgelehnte Schreibvorgänge den
ATT-Fehlercode (`BleakGATTProtocolError.code`). Ältere Versionen funktionieren
nur, solange der Code in der Fehlermeldung steht (`att_error_code()` in
`minitest/ble.py` sucht ihn dort). **PyYAML** braucht `minitest/spec.py`: Es liest
alle UUIDs, Konfigurationswerte, Datenraten, Frame-Layouts und Datalog-Kommandos
aus `../../phyfob-interface.yaml` (Repository-Wurzel). Mit der Umgebungsvariable
`PHYFOB_INTERFACE_YAML` lässt sich eine andere Kopie angeben.

Der HTML-Report kommt ohne Abhängigkeiten und ohne Internet aus.

## Schnellstart

```bash
# alle Tests gegen ein Board, ausgewaehlt ueber den Namen (sucht "phyphox:mini A19")
python run_all.py --board A19

# oder ueber die BLE-Adresse
python run_all.py --address E8:C6:21:E2:29:78

# kurze Fassung, etwa 3 Minuten statt 10
python run_all.py --board A19 --fast

# nur einzelne Tests
python run_all.py --board A19 --only lsm6dsr,datalog
python run_all.py --board A19 --only device-info,config   # schnell, ohne Datalog

# alle phyphox:mini in Reichweite nacheinander, danach wird der HTML-Report erzeugt
python run_all.py --all --fast
python run_all.py --all --scan-seconds 90      # bei vielen Boards länger suchen

# HTML-Auswertung über alle bisher gemessenen Boards und Zeitpunkte
python make_report.py
```

Mit `--all` sucht `run_all.py` selbst nach Boards (Standard 60 s) und testet sie
**nacheinander**, nie gleichzeitig: Der Datalog-Test trennt die Verbindung
absichtlich, und die LSM-Referenzmessung braucht ein ruhig liegendes Board. Geräte,
die zwar so heißen, denen aber die phyphox:mini-Characteristics fehlen, werden
übersprungen. Am Ende steht eine Gesamtübersicht je Board, und `results/report.html`
wird neu erzeugt. Pro Board dauert es mit `--fast` etwa 3 Minuten, sonst etwa 10.

Jedes Skript läuft auch allein:

```bash
python test_lsm6dsr.py --board A19
python test_datalog.py --board A19 --log-seconds 300 --interval 2
python test_datalog_reset.py --board A19
python test_datalog_time.py --board A19              # Reset über SMP
python test_datalog_time.py --board A19 --reset cmd --reset-cmd "nrfjprog --family NRF52 --reset"
python test_datalog_time.py --board A19 --reset manual   # Strom von Hand trennen
python test_motionlog.py --board A19 --log-seconds 30
```

## Was geprüft wird

| Skript | Inhalt |
|---|---|
| `test_device_info.py` | Gerätename, MTU, Services (`cddf1100`, `cddf0001`, Battery), alle 14 Characteristics und ihre **Eigenschaften** (Daten nur notify, Config read + write), **Geräteinfo `cddf1021`** (Protokollversion 2, Firmware-Version, verworfene Notifications), GAP-Name ohne Zeilenumbruch, DIS-Strings, ob der SMP-Service da ist, Ladezustand |
| `test_config.py` | **Config zurücklesen** (je Sensor, mit Bestand verschmolzen), **ungültige Werte → ATT-Fehler `0x13`, Stand bleibt**, `enable` ist nach Verbindungsende 0, ungültige Befehle auf `cddf1022` |
| `test_bmp581.py` | Druck und Temperatur plausibel, **Oversampling ändert die Paketgröße** wie dokumentiert, **IIR-Filter senkt das Rauschen**, Abschalten wirkt |
| `test_hdc1080.py` | Temperatur und Feuchte plausibel, **Intervall-Einstellung schlägt auf die gemessene Abtastrate durch**, Erkennung eines nicht antwortenden Sensors |
| `test_stcc4.py` | CO2 plausibel und nicht eingefroren, Intervall-Einstellung, Erkennung durchgehender Nullwerte |
| `test_lsm6dsr.py` | Paketlänge folgt `event_size` (float und int16), alle Messbereiche, Datenraten, Enable-Bits, **Referenzmessung von Rauschen und Offset** |
| `test_datalog.py` | Konfiguration schreiben und zurücklesen, **ungültige Befehle → `0x13`**, Aufzeichnen ohne Verbindung mit **Maskenwechsel ohne Löschen (fehlende Werte = NaN)**, **Abruf nur bei laufender Messung**, vollständiger Abruf mit relativen Zeitstempeln, **feste Rasterung (Abstände innerhalb einer Phase streng, Phasenübergang getrennt)**, Altersfilter (Anzahl aus den Zeitstempeln berechnet), Wiederherstellung der alten Einstellung |
| `test_datalog_reset.py` | **Das Log überlebt einen Reset** (Einstellungen und Datensätze), **die Logger-Uhr läuft nahtlos weiter** (erster neuer Datensatz zwei Intervalle hinter dem letzten alten). Reset über den SMP-Service (nur Build mit Bootloader, braucht `smpclient`), sonst überspringt sich der Test; zweiphasig mit Stromunterbrechung über `--phase before` / `--phase after` |
| `test_datalog_time.py` | **Sitzungen und Uhrzeit des Datenloggers** (Satzformat 2): vier Sitzungen mit drei Resets und einer **gefälschten Uhr** (das phyphox-Ereignis mit Systemzeit, `--gap` = 3600 s später, ohne zu warten). Prüft: C exakt vor dem Messstart, B direkt vor C, **A liegt `--gap` s früher – die Datensätze vor und nach Ankunft der Zeit (rückwirkend)**, eine zweite, falsche Zeit in derselben Sitzung wird ignoriert, Abruf der letzten Minute enthält B und C, nicht A, und ein Abruf **mit 1-Byte-Ereignis (ohne Zeit)** setzt alle Sitzungen ohne Lücke. Reset über SMP, sonst `--reset cmd` / `--reset manual`; ohne Reset-Möglichkeit überspringt sich der Test, bevor er das Board anfasst. 4 bis 8 Minuten |
| `test_motionlog.py` | **Bewegungs-Datenlogger**: ungültige Start-Befehle (`0x05`) → `0x13`, Aufnahme vorbereiten und Einstellungen/Kapazität zurücklesen, Trennen, `--log-seconds` aufzeichnen, Verbinden beendet die Aufnahme. Prüft Zustand (Ende-Grund, Dauer, Uhrzeit des Beginns, gemessene Rate), Abruf (`0x06`): Anzahl wie im Zustand, Zeit ab 0 streng steigend und gleichmäßig, \|a\| = 9,81 m/s² und Drehrate ≈ 0 in Ruhe, kein Einschwingen des Gyroskops; `0x02` sendet in Betriebsart Bewegung nichts, ohne neuen Start keine neue Aufnahme, **andere Einstellungen löschen die Aufnahme nicht**. Das Board muss still liegen. Löscht das Umwelt-Log |

### Das Wichtigste zum Verständnis

**Ohne Start-Kommando kommen keine Daten.** Die Firmware verwirft jede
Notification, bis `0x01` auf die Run-Control-Characteristic `cddf0004`
geschrieben wurde. Das erledigt `MiniDevice.start_run()`; wer eigene Skripte
schreibt, darf es nicht vergessen.

**Der Datalog-Abruf braucht eine laufende Messung.** In v2 antwortet die
Firmware auf `0x02` nur, wenn vorher `0x01` auf `cddf0004` geschrieben wurde
(der Messstart ist die Zeit null der Zeitstempel) und `cddf1010` abonniert ist.
Die Zeitstempel sind Sekunden relativ zu diesem Start, früher Aufgezeichnetes
ist also negativ. Der Abruf läuft in einer eigenen Work-Queue: Der Schreibvorgang
kehrt sofort zurück, die Pakete kommen danach.

**Aufzeichnung pausiert bei bestehender Verbindung.** Deshalb trennt
`test_datalog.py` die Verbindung, wartet und verbindet sich neu.

**Satzformat 2: die Datensätze tragen keine Zeit.** Ein Segment-Header sagt, wann
der erste Datensatz dahinter aufgenommen wurde; die folgenden liegen im
Aufzeichnungsintervall dahinter. Die Datensätze liegen auf einem festen Raster
(Start + n × Intervall). Folgen für die Tests: Innerhalb einer Aufzeichnungsphase
ist der Abstand genau das Intervall (oder ein Vielfaches, wenn ein Rasterpunkt
ausfiel). Pausiert die Aufzeichnung, weil ein Telefon verbunden war, bleibt der
Abstand ein Vielfaches des Intervalls. Ein **Startbefehl startet das Raster neu**
(erster Datensatz ein Intervall nach dem Befehl), über einen solchen Übergang
hinweg ist jeder Abstand ab einem Intervall möglich. Nach einem Reset läuft die
Logger-Uhr eins hinter dem letzten Datensatz weiter, der erste neue Datensatz liegt
also zwei Intervalle dahinter plus die Betriebszeit beim Start (unter einer
Sekunde gemessen). Wie lange das Board ohne Strom war, kennt die Uhr nicht.

**Uhrzeit kommt aus dem phyphox-Ereignis.** phyphox schreibt auf `cddf0004` 17 Byte
(Ereignis, Experimentzeit, Systemzeit in ms, beide int64 **big endian**; gebaut von
`spec.phyphox_event()`). Nur die **erste** Zeit einer Sitzung (= seit dem letzten
Reset) zählt, sie datiert alle Datensätze der Sitzung, auch die vor ihrer Ankunft.
Der Abruf legt Sitzungen, die ihre Zeit kennen, in echtem Abstand ab, wenn auch
der abrufende Client eine Zeit gesendet hat; eine Sitzung ohne Zeit steht direkt vor
der Sitzung, die ihr folgt; schickt der Client nur das 1-Byte-Ereignis, folgen alle
Sitzungen ohne Lücke aufeinander. Das Layout ist **noch nicht mit der echten
phyphox-App bestätigt** (Android/iOS).

**Ungültiges wird abgelehnt.** v1 nahm jede Config stillschweigend an. v2
antwortet mit ATT-Fehler `0x13` (Value Not Allowed) und ändert nichts;
`test_config.py` prüft das für jeden Sensor und für `cddf1022`,
`test_datalog.py` für `cddf1011`. Die STCC4-Prüfung schickt nie `enable = 2`
mit brauchbarem Referenzwert, denn das startet eine Forced Recalibration. Die
Namensbefehle auf `cddf1022` werden nur mit ungültigen Werten getestet, ein
gültiger würde den im Board gespeicherten Namen ändern.

**Verbindungsparameter setzt der Client oder die Firmware.** v2 fordert die
Parameter selbst an (etwa 5 s nach dem Verbinden und 1 s nach einem Config-Write,
je nach Bedarf der eingeschalteten Sensoren). Ein Befehl `0x01` auf `cddf1022`
hat bis zum Verbindungsende Vorrang, und Zephyrs eigenes Parameter-Update ist
abgeschaltet. Die Skripte fordern deshalb gleich nach dem Verbinden einmal
eigene Werte an (Standard 30 ms / 2,5 s); die Wiederholung nach sechs Sekunden,
die v1 brauchte, entfällt. Die Firmware prüft die Werte (Intervall ab 7,5 ms,
min ≤ max, Timeout ab 100 ms); `spec.conn_params()` prüft dasselbe vorab.

**Nicht unter 30 ms gehen** (Annahme aus v1, für v2 unbestätigt). Bei v1 schlug
bei 15 ms Verbindungsintervall jede HDC1080-Messung fehl (gemessen an A19:
15 von 15 Messungen bei 15 ms, keine einzige bei 30, 50 oder 100 ms). v2 sendet
bei einer fehlgeschlagenen Messung gar nichts, statt −40 °C / 100 % zu melden.

```bash
python run_all.py --address ... --conn-params 30,30,0,2500   # Standard
python run_all.py --address ... --no-conn-params             # Firmware-Werte behalten
```

Die Firmware speichert alle vier Werte als einzelnes Byte: Intervalle in
1,25-ms-Schritten, den Timeout in 10-ms-Schritten, also höchstens 2550 ms.
Windows und iOS akzeptieren kein Intervall unter 15 ms.

**Einige Tests decken bekannte Firmware-Eigenheiten auf.** Sie schlagen dann
bewusst fehl und erklären im Detailtext, was los ist:

- Sendet die Firmware im Float-Format immer 240 Byte, egal was `event_size`
  sagt, ist das der Fehler älterer v1-Firmware.
- Sind im Float-Format die Beschleunigungswerte in den Bereichen 2 g, 4 g und
  8 g um den Faktor 9,81 zu groß, ist das ebenfalls v1 (vor 1.1.1).
- Der Sensortakt weicht systematisch von der Nennrate ab (v1: rund 6–8 %). Ob
  die in v2 aus dem FIFO-Interrupt berechneten Zeitstempel genau genug sind,
  ist ungeprüft.

### Annahmen (aus dem Code gelesen, nichts am Gerät bestätigt)

| Annahme | Quelle |
|---|---|
| Sensor-Service `cddf1100`; Daten-Characteristics nur notify, Config read + write | `app/src/ble/gatt.c` (`DATA_CHRC`, `CFG_CHRC`) |
| Config-Write wird mit dem Bestand verschmolzen, ungültig → `0x13`, Stand bleibt | `gatt.c: cfg_write`, `sensors/sensor_common.c: phyfob_sensor_merge_config` |
| Config-Lesen liefert die rohen Bytes; Auslieferungszustand BMP `00 00 01`, HDC/STCC4 `00 0A`, LSM `00 04 01 0C 00 0F 00` | `PHYFOB_SENSOR_DEFINE(...)` in `sensors/*/*.c` |
| enable = 0 nach Verbindungsende, übrige Bytes bleiben | `sensor_common.c: stop_work_handler` |
| Gültige Bereiche: BMP enable ≤ 1, Oversampling/IIR ≤ 7; HDC enable ≤ 1; STCC4 enable ≤ 2, 2 braucht Referenz ≠ 0; LSM enable ≤ 3, Rate 1–10, Bereich Acc 0–3, Gyro {0,1,2,4,8,12}, Format 0/1, `event_size` 1–15 (float) bzw. 1–40 (int16) | `sensors/*/*_cfg.c` |
| `cddf1021`: 8 Byte, Protokollversion 2, Firmware major/minor/patch, uint32le verworfene Notifications (zählt ab Verbindungsaufbau) | `gatt.c: device_info_read`, `ble.h` |
| `cddf1022` `0x01`: mindestens 5 Byte, min ≥ 6, min ≤ max, Timeout ≥ 10, sonst `0x13`; hat Vorrang bis zum Verbindungsende | `device_settings.c: ble_device_settings_write`, `pick_param` |
| Datalog: Befehl > `0x04` oder Start mit Maske > `0x0F` → `0x13`; Frame über 4 Byte → `0x0D` | `datalog.c: datalog_validate_cmd`, `gatt.c: datalog_cfg_write` |
| Datalog-Abruf nur bei laufender Messung und abonniertem `cddf1010`; Zeitstempel relativ zum Messstart | `datalog.c: dump` |
| Datensätze auf festem Raster; Startbefehl startet das Raster neu, Pause bei Verbindung lässt Rasterpunkte aus (Abstand bleibt ein Vielfaches des Intervalls) | `datalog.c: tick_start`, `tick_work_handler`, `log_append` |
| Nach einem Reset: Logger-Uhr = letzter Datensatz + ein Intervall, erster neuer Datensatz ein Intervall plus Betriebszeit später (zwei Intervalle + 0…3 s hinter dem letzten alten) | `datalog.c: ring_scan`, `init_work_handler` |
| Zeit aus dem 17-Byte-Ereignis (`>Bqq`, 2020…2100), nur die erste je Sitzung, datiert die Sitzung rückwirkend; Segment-Header sofort bei Ankunft | `app_time.h`, `gatt.c: run_ctrl_write`, `datalog.c: sync_work_handler` |
| Abruf: Sitzung mit Zeit bei Leser mit Zeit in echtem Abstand, Sitzung ohne Zeit direkt vor der folgenden, Leser ohne Zeit (1 Byte) setzt alles lückenlos | `datalog.c: segment_shift`, `look_ahead`, `dump` |
| Höchstalter des Abrufs bezieht sich auf diese Zeitstempel | `datalog.c: dump` (`cutoff`) |
| Kapazität höchstens 158 340 Datensätze (3 Plätze je Segment-Header gehen ab) | `spec.DL_CAPACITY_RECORDS` aus der YAML |
| Maskenwechsel löscht nicht; Abruf-Layout folgt der aktuellen Maske, fehlende Werte sind NaN | `datalog.c: cmd_work_handler`, `datalog_record.c` |
| Log und Einstellungen überleben einen Reset | `datalog.c: ring_scan`, `cfg_setting_set` |
| Reset über BLE nur per SMP (`os reset`), SMP-Service nur im Build mit Bootloader | `fota/Kconfig`, `ble/adv.c` |
| Batterie: erster Messwert 1 s nach dem Start, 2 s nach dem Verbinden, vorher 100 % | `power/battery.c` |
| BMP581-Frames je Notification nach Oversampling (10, 6, 4, 3, 2, 1, 1, 1) | `sensors/bmp581/bmp581.c: frames_by_osr` |

## Hardware-Schnelltest für viele Boards (`hwcheck.py`)

Die Suite oben prüft die **Firmware** (Filter, Raten, Formate). Für neu gelötete
Boards reicht eine kürzere Frage: Funktioniert die **Hardware**? `hwcheck.py`
misst jedes Board einmal mit fester Konfiguration, etwa 30 s ohne und 55 s mit
Flash-Test (bei einem Board mit langem Datenlog länger, weil die Firmware für den
Abruf den ganzen Ring liest).

| Test | Was | Woran ein Hardwarefehler auffällt |
|---|---|---|
| `hw-device` | Name, MTU, alle Characteristics, Firmware, RSSI | fehlende Dienste, schwaches Funksignal im Vergleich |
| `hw-bmp581`, `hw-hdc1080`, `hw-stcc4` | alle drei **gleichzeitig** 8 s: BMP 1×/ohne Filter (~480 Hz), HDC alle 300 ms, STCC4 jede Sekunde | keine Daten, −40 °C, eingefrorene Werte, Rauschen, HDC- und BMP-Temperatur passen nicht zusammen |
| `hw-lsm6dsr` | Beschleunigung **und** Drehrate je 3332 Hz, int16, 4 s bei 15 ms Verbindungsintervall | Lücken oder falsche Rate (Bus, Interrupt-Leitung), Achse konstant oder am Anschlag, Betrag ≠ 1 g, Gyro-Nullpunkt |
| `hw-flash` | 10 s Datalog ohne Verbindung (1-s-Intervall), dann Abruf der letzten Minute | externer SPI-Flash liefert keine Datensätze – derselbe Chip enthält den FOTA-Update-Slot |
| `hw-co2cal` | nur wenn eingeschaltet und die Bedingung erfüllt ist, **vor** den Sensortests: Forced Recalibration des STCC4, danach Kontrollmessung | CO₂ liegt danach nicht beim Referenzwert |

Reihenfolge je Board: Gerät → (Vormessung, Kalibrierung) → BMP/HDC/STCC4 → LSM → Flash.
Für v2 angepasst: ein Maskenwechsel im Flash-Test löscht das Log nicht mehr, die
Verbindungsparameter werden einmal gesetzt, das Gerät prüft jetzt 14 Characteristics.
Der STCC4-Test sieht so schon den kalibrierten Sensor und warnt nicht mehr über
einen zu niedrigen Wert.

Der Flash-Test behält die Sensormaske eines Boards (eine neue Maske würde das Log
löschen) und stellt die vorgefundene Konfiguration wieder her. Bei Boards ohne
Maske (neu) bleibt danach Maske „alle“, Aufzeichnung aus.

Das Board muss während des LSM-Tests ruhig liegen. Die Messwerte (Rauschen bei
3332 Hz: ~2,3 mg, ~0,5 °/s) sind nicht mit der Referenzmessung von
`test_lsm6dsr.py` (104 Hz) vergleichbar – deshalb eine eigene Sammeldatei.

```bash
python hwcheck.py --board A19
python hwcheck.py --boards "A19, A20-A25, B03"
python hwcheck.py --all --untested                  # nur Boards, die noch nie geprüft wurden
python hwcheck.py --all --calibrate-if 10,12        # CO2 kalibrieren, wenn 10..12 °C
python hwcheck.py --all --calibrate-if=-5,2         # negative Werte nur mit "="
python hwcheck.py --all --no-flash                  # ohne Flash-Test, ~30 s je Board
python hwcheck.py --report                          # nur Report und CSV neu erzeugen
```

Ergebnisse:

- `results/hwcheck.jsonl` – Sammeldatei im selben Format wie `measurements.jsonl`
  (eine Zeile je Test und Board, nur angehängt), mit Einzelprüfungen und Rohdaten
- `results/hwcheck_report.html` – Report mit Histogrammen über alle Boards
  (erzeugt mit `make_report.py`)
- `results/hwcheck_summary.csv` – eine Zeile je Board, Semikolon und Dezimalkomma
  für ein deutsches Excel

### Steuerung über den Browser (`hwcheck_server.py`)

```bash
python hwcheck_server.py          # öffnet http://127.0.0.1:8765/
```

Die Seite läuft nur lokal (127.0.0.1) und bietet:

- **Neue Boards suchen und testen** – sucht (Standard 30 s) und testet jedes Board,
  das noch nicht in `hwcheck.jsonl` steht
- **Dauerbetrieb** – wiederholt das immer wieder: neue Boards einfach auf die
  Fensterbank legen, jedes wird einmal getestet
- **Boardliste** (`A19, A20-A25, B03, AB01-AB05`) – sucht genau diese und testet sie, auch
  wenn sie schon getestet wurden
- **Alle in Reichweite testen**, **Stopp**
- Tabelle aller Boards mit Zeichen je Sensor (Fehlertext als Tooltip, Klick auf die
  Zeile zeigt alle Probleme), Filter (Fehler, ungetestet, nicht kalibriert) und je
  Board **erneut testen** und **kalibrieren** (Letzteres ohne Temperaturbedingung,
  mit Rückfrage)
- Protokoll in Echtzeit, Links zu Report und CSV

**CO₂-Kalibrierung mit Bedingung:** Ist „kalibrieren, wenn die Temperatur passt“
eingeschaltet, misst jeder Test zuerst 6 s lang Temperatur (HDC1080, ersatzweise
BMP581) und CO₂. Liegt die Temperatur im Bereich (z. B. 10–12 °C – das Board liegt
also wirklich draußen bzw. am offenen Fenster) und liefert der STCC4 überhaupt
Werte, schreibt der Test `0x02, Referenz/10` auf `cddf100c`: der STCC4 misst
30 s und stellt sich auf den Referenzwert ein (Standard 420 ppm). Danach wird
kontrolliert, ob er ihn auch anzeigt (±75 ppm), und erst dann laufen die
Sensortests. Im Dauerbetrieb prüft der Server bereits getestete, aber noch nicht
kalibrierte Boards alle 10 min erneut, bis die Bedingung erfüllt ist; nach einer
solchen Kalibrierung wiederholt er den BMP/HDC/STCC4-Test, damit der STCC4-Eintrag
den kalibrierten Stand zeigt. Kalibrierte Boards werden nicht noch einmal kalibriert,
außer „auch schon kalibrierte Boards“ ist angehakt. Die Einstellungen stehen in
`results/hwcheck_settings.json`.

Das Ergebnis der Forced Recalibration selbst meldet die Firmware nur im Log,
nicht über BLE – deshalb die Kontrollmessung. In v2 läuft die Messung danach
weiter (v1: keine Messwerte mehr), das ist ungeprüft.

## Die Messwert-Sammeldatei

`results/measurements.jsonl` (hier: `tests/ble/results/`), eine Zeile je Test und Durchlauf, nur angehängt,
nie umgeschrieben. Jede Zeile enthält neben den Messwerten auch alle
Einzelprüfungen mit ihrem Ergebnis, damit der Report zeigen kann, was genau
fehlgeschlagen ist. Das bleibt lesbar, lässt sich zusammenführen und wächst über
Jahre problemlos.

```json
{"schema":1,"run_id":"2026-09-28T…","ts":"2026-09-28T…","board_id":"E8:C6:21:E2:29:78",
 "board_name":"A24","firmware":"2.0.0+0","test":"lsm6dsr",
 "counts":{"PASS":21,"FAIL":0,…},
 "metrics":{"lsm.gyr_bias_x_dps":{"value":0.42,"unit":"deg/s","label":"Gyro-Nullpunkt X"}, …},
 "checks":[{"section":"Datenraten","verdict":"PASS","title":"104 Hz gemessen","detail":"110.9 Hz, Faktor 1.066"}, …]}
```

`board_id` ist die BLE-Adresse. Die leitet sich aus dem FICR des nRF52832 ab und
bleibt über die Lebensdauer des Chips gleich — deshalb taugt sie als dauerhafte
Kennung, auch wenn der Anzeigename später geändert wird.

### Wichtige Messgrößen für den Langzeitvergleich

| Schlüssel | Bedeutung |
|---|---|
| `lsm.gyr_bias_{x,y,z}_dps` | Gyro-Nullpunkt in Ruhe — **der klassische Alterungsindikator** |
| `lsm.gyr_noise_{x,y,z}_dps` | Gyro-Rauschen (Standardabweichung) |
| `lsm.acc_noise_{x,y,z}_mg` | Beschleunigungsrauschen je Achse |
| `lsm.acc_offset_mg` | Abweichung des Betrags von 1 g |
| `lsm.odr_ratio` | gemessene Datenrate geteilt durch Nennrate |
| `bmp.pressure_noise_iir*_hpa` | Druckrauschen bei verschiedenen Filterstufen |
| `device.battery_pct` | Ladezustand |

Die Referenzmessung im LSM-Test läuft mit **fest verdrahteter Konfiguration**
(int16, 104 Hz, ±2 g, ±125 °/s, 8 s in Ruhe). Diese Werte stehen als Konstanten
oben in `test_lsm6dsr.py` und sollten nicht verändert werden — die gespeicherte
Historie ist nur vergleichbar, wenn alle Läufe dieselben Einstellungen benutzt
haben.

Damit die Messung aussagekräftig ist, muss das Board während des LSM-Tests
**ruhig und erschütterungsfrei** liegen.

## Der HTML-Report

`python make_report.py` erzeugt `results/report.html`, eine in sich geschlossene
Seite ohne externe Abhängigkeiten. Oben wählt man zwischen der Übersicht und
den einzelnen Boards.

- **Übersicht** — je Board eine Zeile mit dem Gesamtergebnis (bestanden,
  Warnungen, fehlgeschlagen) und einem Zeichen je Test. Darunter die Messwerte
  aller Boards im Vergleich, als Tabelle und als Balken. Gezeigt wird je Board
  und Test **nur der letzte Lauf**: Ein Board, das repariert und neu getestet
  wurde, erscheint mit seinem aktuellen Stand.
- **Board-Ansicht** — alle Prüfungen der letzten Läufe mit Detailtext
  (fehlgeschlagene Tests sind aufgeklappt), alle Messwerte mit dem Vergleich
  zur vorherigen Messung und, sobald das Board mehrmals gemessen wurde, der
  Verlauf über die Zeit — etwa „hat sich der Gyro-Nullpunkt seit letztem Jahr
  verschoben".

Die Seite wird nicht automatisch aktualisiert. Nach neuen Testläufen einfach
`python make_report.py` erneut aufrufen.

## Aufbau

```
tests/
  ble/            diese Suite (Firmware v2)
    minitest/
      spec.py       liest UUIDs, Config-Werte, Frame-Layouts aus ../../../phyfob-interface.yaml
      ble.py        Verbindung, Notifications, Messfenster, Frame-Dekodierung, ATT-Fehler
      report.py     Prüfungen und Messwerte sammeln und ausgeben
      store.py      die fortlaufende JSONL-Sammeldatei
      runner.py     Rahmen, damit jedes Skript auch allein läuft
    test_*.py       je ein Sensor, dazu test_config.py, test_datalog_reset.py, test_datalog_time.py und test_motionlog.py
    run_all.py      alles in einer Verbindung, ein gemeinsamer run_id
    hwcheck.py      Hardware-Schnelltest, eigene Sammeldatei hwcheck.jsonl
    hwcheck_server.py, hwcheck_ui.html   Steuerseite im Browser
    make_report.py  HTML-Auswertung
    results/        Messwerte und Report der v2-Läufe (entsteht beim ersten Lauf)
  results/        Messwerte der v1-Suite, nur angehängt, bleibt als v1-Protokoll
  unit/           Unit-Tests der Firmware (Zephyr/twister), nicht Teil dieser Suite
```

`spec.py` ist die einzige Stelle, an der Konstanten stehen, und liest die
meisten aus `../../phyfob-interface.yaml`. Nur was dort bloß als Fließtext steht,
ist in `spec.py` von Hand eingetragen (Frames je BMP-Paket, Aufbau von `cddf1021`,
Grenzen der Verbindungsparameter), ebenso die Datenblatt-Empfindlichkeiten des
LSM6DSR, damit der Bereichstest die Firmware gegen das Datenblatt prüft und nicht
gegen die YAML. Hilfsfunktionen wie `lsm_config()` bleiben von Hand geschrieben.

## Zustand nach einem Lauf

Die Skripte räumen hinter sich auf: Sensoren werden abgeschaltet, die
Datalog-Konfiguration wird auf den vorgefundenen Stand zurückgesetzt
(abschaltbar mit `--no-restore`). Der Datalog-Inhalt selbst wird zu Testbeginn
**gelöscht** (`0x03`), und `test_datalog_reset.py` startet im Modus `auto` einen
echten Neustart des Boards über SMP (nur wenn der SMP-Service da ist);
`test_datalog_time.py` löscht das Log ebenfalls und hinterlässt die Sitzungen A bis D darin (vier Resets); `test_motionlog.py` wechselt in die
Betriebsart Bewegung und zurück, das löscht das Umwelt-Log. Die Forced Recalibration des STCC4 wird
**nicht** automatisch ausgeführt, weil sie die Sensorkalibrierung dauerhaft
verändert.
