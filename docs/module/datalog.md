# Datalogger

!!! warning "Nicht auf Hardware getestet"
    Diese Seite beschreibt den Code. Die Firmware v2 ist auf keinem Gerät gelaufen.

## Aufgabe

Der Datalogger zeichnet Sensorwerte auf, während **kein Handy verbunden** ist, und liefert sie später per BLE aus.
Optional sendet er nach jedem Datensatz die Werte als BTHome-Advertising. Er gibt dem Gerät so eine zweite Rolle als autonomer Logger
(zum Beispiel für Langzeitmessungen von CO₂ und Temperatur).

Der Ablauf im Überblick, so wie ihn [datalog.c](../../app/src/datalog/datalog.c) umsetzt:

1. Nach dem Start wacht der Logger in einem festen Zeitabstand (dem Logintervall) auf, liest die ausgewählten Sensoren
   einmal aus und hängt einen Datensatz an einen Ringspeicher im externen Flash an.
2. Ist ein Handy verbunden, gehören die Sensoren der laufenden Messung. Der Logger schreibt dann keine Datensätze.
3. Ein Handy kann das Log später auslesen („dump“), löschen („erase“) und den Logger konfigurieren.
   Alles läuft über die Characteristic `cddf1011` (Befehle) und `cddf1010` (ausgelesene Daten).

Alle Arbeiten, die den Flash berühren, laufen nacheinander in einem einzigen Thread, der Datalog-Work-Queue.
Eine Work-Queue ist ein Zephyr-Thread, der eingereichte Arbeitsaufträge einen nach dem anderen abarbeitet. Deshalb braucht der Ringspeicher keine Sperren.

## Dateien

| Datei | Inhalt |
|-------|--------|
| [app/src/datalog/datalog.h](../../app/src/datalog/datalog.h) | Schnittstelle: `struct datalog_state`, `datalog_get_state()`, `datalog_validate_cmd()` |
| [app/src/datalog/datalog.c](../../app/src/datalog/datalog.c) | Ringspeicher, Logger-Uhr, periodisches Aufzeichnen, Befehle, Auslesen, Einstellungen |
| [app/src/datalog/datalog_record.h](../../app/src/datalog/datalog_record.h), [datalog_record.c](../../app/src/datalog/datalog_record.c) | Format im Flash und zum Client, reine Funktionen ohne Hardwarezugriff |
| [app/src/datalog/Kconfig](../../app/src/datalog/Kconfig) | Einstellungen des Moduls |
| [app/src/datalog/CMakeLists.txt](../../app/src/datalog/CMakeLists.txt) | Baut `datalog.c` und `datalog_record.c` |
| [app/overlays/datalog_test.conf](../../app/overlays/datalog_test.conf) | Schaltet den Testbefehl `0x7E` ein |
| [app/src/events/events.h](../../app/src/events/events.h) | Befehle (`enum datalog_cmd`), Sensormaske (`LOG_SENSOR_*`), Kanäle `datalog_cmd_chan` und `bthome_chan` |

Die Module des Geräts reden nicht direkt miteinander, sondern über „zbus“-Kanäle, das sind Nachrichtenkanäle von Zephyr.
Der Logger hört auf drei Kanäle: `datalog_cmd_chan` (Befehle), `conn_state_chan` (Verbindung steht oder nicht) und
`run_ctrl_chan` (eine Messung läuft oder nicht). Er veröffentlicht auf `bthome_chan`.

## Konfiguration

### Befehle

Der Logger wird über `cddf1011` gesteuert. Ein Befehl ist ein 4-Byte-Frame: Befehl, Sensormaske, Parameter (uint16, little endian).

| Befehl | Name | Parameter | Wirkung im Code |
|--------|------|-----------|-----------------|
| `0x00` | stop | – | Setzt „läuft“ auf 0, speichert die Einstellungen, bricht den Zeitgeber für das nächste Aufzeichnen ab. Das Log bleibt unverändert. |
| `0x01` | start | Logintervall in Sekunden (0 bedeutet 30 s) | Übernimmt Sensormaske und Intervall, setzt „läuft“ auf 1, speichert die Einstellungen. Der erste Datensatz entsteht erst nach einem vollen Intervall. Eine neue Sensormaske löscht das Log nicht. |
| `0x02` | dump (Auslesen) | maximales Alter der Datensätze in Minuten (0 bedeutet alles) | Sendet das Log an das Handy, siehe [Auslesen](#auslesen). |
| `0x03` | erase (Löschen) | – | Verwirft alle Datensätze, siehe [Was „Löschen“ wirklich tut](#was-loschen-wirklich-tut). |
| `0x04` | BTHome | 0 bedeutet aus, jeder andere Wert an | Schaltet BTHome ein oder aus und speichert die Einstellungen. |
| `0x7E` | Test-Fill (Testdaten) | Anzahl der Datensätze | Nur mit der Kconfig-Option `PHYFOB_DATALOG_TEST_FILL`, siehe [Testbefehl](#testbefehl). |

Maske (Bits der Sensorauswahl, nur bei „start“ ausgewertet): Bit 0 CO₂, Bit 1 Temperatur, Bit 2 Luftfeuchtigkeit, Bit 3 Druck.
Alle vier zusammen sind `0x0F` (`LOG_SENSOR_ALL`).

**Was abgelehnt wird.** Das prüft `datalog_validate_cmd()`, bevor der Befehl veröffentlicht wird. Ein abgelehnter Schreibzugriff
wird mit dem ATT-Fehler „value not allowed“ beantwortet (`BT_ATT_ERR_VALUE_NOT_ALLOWED`, ATT ist das Zugriffsprotokoll von Bluetooth LE):

- „start“ mit einer Maske, in der ein Bit oberhalb von Bit 3 gesetzt ist (Maske größer als `0x0F`),
- jeder Befehl, der nicht in der Tabelle steht,
- Befehl `0x7E`, wenn die Firmware ohne `PHYFOB_DATALOG_TEST_FILL` gebaut wurde.

Alles andere nimmt die Prüfung an, auch „start“ mit Maske 0 und jedes Intervall von 0 bis 65535. Mit Maske 0 oder Intervall 0 wird
allerdings kein Zeitgeber gestartet, es entstehen also keine Datensätze (`tick_schedule()`).
Zusätzlich lehnt `datalog_cfg_write()` in [gatt.c](../../app/src/ble/gatt.c) Schreibzugriffe ab, die über das Ende des 4-Byte-Frames hinausgehen
(`BT_ATT_ERR_INVALID_ATTRIBUTE_LEN`).

**Fehlende Bytes.** Der Frame wird in `gatt.c` zwischengespeichert. Schreibt ein Client weniger als vier Byte, behalten die fehlenden Bytes den Wert
des vorherigen Schreibzugriffs. Ausgeführt wird der Befehl, sobald Byte 0 geschrieben wird. Ein Schreibzugriff, der erst bei einem
späteren Offset beginnt, füllt nur den Frame und löst nichts aus. Wer zum Beispiel nur das Befehlsbyte `0x02` schreibt, liest das maximale
Alter aus dem früheren Schreibzugriff.

**Befehlswarteschlange.** Die Befehle gehen über eine Warteschlange mit Platz für vier Einträge zur Work-Queue. Ist sie voll,
wird ein weiterer Befehl ohne Fehlermeldung verworfen (der Schreibzugriff selbst meldet trotzdem Erfolg). Während eines Auslesens
bleiben neue Befehle liegen, denn die Work-Queue ist dann mit dem Auslesen beschäftigt. Ein „stop“ kann ein laufendes Auslesen deshalb nicht unterbrechen.
Ein zweiter „dump“, solange einer wartet oder läuft, wird ignoriert.

Solange der Flash nicht geöffnet werden konnte (oder die Initialisierung noch läuft), werden alle Befehle verworfen.

### Lesen von `cddf1011`

Ein Lesezugriff liefert fünf Byte (`datalog_cfg_read()` in [gatt.c](../../app/src/ble/gatt.c)):

| Byte | Inhalt |
|------|--------|
| 0 | `0x01`, wenn der Logger läuft, sonst `0x00` |
| 1 | Sensormaske |
| 2 und 3 | Logintervall in Sekunden (uint16, little endian) |
| 4 | `1`, wenn BTHome an ist, sonst `0` |

Die Werte kommen aus einer Kopie der Einstellungen, die `datalog_get_state()` unter einer Sperre liefert. Vor Abschluss der Initialisierung und wenn der Flash nicht
verfügbar ist, sind alle fünf Byte 0.

Vollständige Tabellen für Clients: [BLE-Schnittstelle, Datalogger](../ble-schnittstelle.md#control-datalog).

### Speicherung der Einstellungen

Sensormaske, Intervall, „läuft“ und BTHome liegen im Settings-Subsystem von Zephyr unter dem Schlüssel `datalog/cfg`.
In `app/prj.conf` ist dafür das NVS-Backend eingestellt; die Daten liegen in der Partition `storage` (32 KB ab Adresse `0x72000` im externen Flash).
Der Wert hat sechs Byte: Maske, läuft, BTHome, ein reserviertes Byte, Intervall (uint16). Gespeichert wird nach den Befehlen „start“, „stop“ und „BTHome“.
Beim Start lädt [app_settings.c](../../app/src/app/app_settings.c) alle Einstellungen. Das Datalog-Modul startet laut Kconfig danach.
Beim Laden wird die Maske auf die vier gültigen Bits beschnitten. Ein Wert mit falscher Länge wird ignoriert.

Ist beim Start „läuft“ gesetzt, zeichnet der Logger von selbst weiter auf. Der erste Datensatz kommt nach einem vollen Intervall.

**Erster Start ohne gespeicherte Einstellungen.** Dann gilt: alle vier Sensoren, läuft, Intervall 300 s, BTHome aus.
Ein Gerät, das nie konfiguriert wurde, beginnt also von selbst zu loggen.

**Übernahme der v1-Einstellungen.** Davor versucht der Code einmalig, die Einstellungen der Firmware v1 zu übernehmen (`cfg_import_v1()`).
Laut Kommentar in `datalog.c` legte v1 sie im externen Flash bei Adresse `0xFF000` ab. Das ist in v2 Teil der Datalog-Partition, nämlich
Offset `0x85000` (`0xFF000` minus `0x7A000`). Dort sucht der Code 256 Einträge zu je 16 Byte ab. Ein Eintrag gilt, wenn er die Kennung
`0x4746434D` („MCFG“), die Version 1 und eine passende CRC-32-Prüfsumme über die ersten 12 Byte trägt. Gibt es mehrere gültige Einträge, zählt der letzte.
Maske, Intervall, „läuft“ und BTHome werden übernommen und gleich unter `datalog/cfg` gespeichert. Der Import läuft nur, solange noch keine v2-Einstellungen
existieren. Die v1-Daten bleiben im Flash, bis der Ring diesen Sektor erreicht und löscht.

### Testbefehl

Der Befehl `0x7E` ist nur vorhanden, wenn `CONFIG_PHYFOB_DATALOG_TEST_FILL` gesetzt ist. Die Option hat keinen Standardwert (also aus).
[datalog_test.conf](../../app/overlays/datalog_test.conf) schaltet sie ein, gedacht zusätzlich zur Debug-Konfiguration
(`-DEXTRA_CONF_FILE="overlays/debug.conf;overlays/datalog_test.conf"`). Laut Kconfig-Text gehört sie nie in einen Release-Build.

Der Parameter ist die Anzahl `n` der Datensätze. Die Funktion `test_fill()` hängt `n` erfundene Datensätze mit allen vier Werten an das Log an,
so als hätte der Logger `n` Intervalle lang bis jetzt gelaufen. Die Zeitstempel liegen im Abstand des eingestellten Intervalls
(bei Intervall 0: 1 s) und enden bei der aktuellen Logger-Uhr. Die Werte hängen vom Zähler `i` ab: CO₂ `400 + (i mod 600)` ppm, Temperatur `20 + (i mod 50) / 10` °C,
Luftfeuchtigkeit `40 + (i mod 30)` %RH, Druck `1000 + (i mod 20) / 10` hPa. Bestehende Datensätze werden nicht gelöscht. Beim ersten Schreibfehler hört die Funktion auf.
Der Zweck ist, ein volles Auslesen auf dem Labortisch zu testen.

## Datenformat

Auslesen über die Daten-Characteristic `cddf1010`. Die Datensätze werden hintereinander gepackt und auf Notifications verteilt.
Eine Notification ist ein Datenpaket, das das Gerät von sich aus an das Handy schickt. Sie ist höchstens 244 Byte lang und nie länger, als die Verbindung erlaubt (`ble_gatt_max_payload()`).
Ein Datensatz wird nie auf zwei Notifications geteilt.

| Feld | Typ | Bedeutung |
|------|-----|-----------|
| `t` | int32, s | Sekunden relativ zum Start der Messung, negativ für Datensätze davor |
| `co2` | float32, ppm | nur wenn Maskenbit 0 gesetzt |
| `temperature` | float32, °C | nur wenn Maskenbit 1 gesetzt |
| `humidity` | float32, %RH | nur wenn Maskenbit 2 gesetzt |
| `pressure` | float32, hPa | nur wenn Maskenbit 3 gesetzt |

Die Länge eines Datensatzes ist 4 plus 4 mal die Zahl der gesetzten Maskenbits. Die Felder folgen in der Reihenfolge der Bits.
Welche Maske gilt, bestimmt die **aktuelle Einstellung zum Zeitpunkt des Auslesens**, nicht der einzelne Datensatz im Flash.
Fehlt ein Wert in einem Datensatz (Sensor ausgefallen oder bei einer früheren Auswahl nicht gemessen), sendet das Gerät dafür `NAN` („keine Zahl“).
Ein Wert, den ein Datensatz hat, der aber nicht in der aktuellen Maske steht, wird nicht gesendet.

### Format im Flash (v2)

Aus [datalog_record.h](../../app/src/datalog/datalog_record.h): Die Partition ist ein Ring aus 4-KB-Sektoren (4096 Byte), jeder Sektor in 16-Byte-Slots.
Slot 0 ist der Sektor-Header, die übrigen 255 Slots tragen je einen Datensatz. Ein gelöschter Slot (alles `0xFF`) ist leer. Alle Werte little endian.

| Sektor-Header | Offset | Typ |
|---------------|--------|-----|
| magic (`0x32474C50`, die Bytes lesen sich „PLG2“) | 0 | u32 |
| seq (Sequenznummer, der zuletzt geschriebene Sektor hat die höchste) | 4 | u32 |
| version (Wert 1) | 8 | u8 |
| Füllbytes `0xFF` | 9 | 3 Byte |
| crc32 (über die ersten 12 Byte) | 12 | u32 |

| Datensatz | Offset | Typ | Einheit | Wert „nicht verfügbar“ |
|-----------|--------|-----|---------|------------------------|
| time | 0 | u32 | Sekunden der Logger-Uhr | – |
| pressure | 4 | u32 | 0,1 Pa (1 hPa sind 1000 Einheiten), begrenzt auf 0 bis 2 000 000 | `0xFFFFFFFF` |
| co2 | 8 | u16 | ppm, begrenzt auf 0 bis 65 534 | `0xFFFF` |
| temp | 10 | i16 | 0,01 °C, begrenzt auf −32 768 bis 32 766 | `0x7FFF` |
| humidity | 12 | u16 | 0,01 %RH, begrenzt auf 0 bis 65 534 | `0xFFFF` |
| mask | 14 | u8 | welche Werte gültig sind | – |
| crc8 | 15 | u8 | Prüfsumme (Polynom `0x07`, Startwert `0xFF`) über die Bytes 0 bis 14 | – |

Ein Wert `NAN` (zum Beispiel von einem Sensor, der nicht antwortet) wird als „nicht verfügbar“ gespeichert und sein Bit in der Maske gelöscht.
Ein gescheiterter Sensor-Lesevorgang wird also nie zu einem Wert. Der Startwert `0xFF` der Prüfsumme sorgt dafür, dass ein Slot aus lauter Nullen nicht als gültig durchgeht.
`datalog_record_decode()` unterscheidet leere Slots (alles `0xFF`) von beschädigten (Prüfsumme falsch, zum Beispiel Stromausfall beim Schreiben).
Beim Auslesen werden leere und beschädigte Slots ohne Meldung übersprungen.

Zum Client geht das Format von v1 (`datalog_record_export()`): int32-Zeit, dann je ein float32 für CO₂, Temperatur, Luftfeuchtigkeit, Druck [hPa] nach Maske,
höchstens 20 Byte. Ein Datensatz im Flash braucht 16 Byte; v1 reservierte laut `src/datalog.c` einen Slot von 32 Byte je Datensatz.

### Speicher

| | v1 | v2 (Devicetree) |
|--|-----|-----------------|
| Ort | externer SPI-Flash, Partition `datalog` | externer SPI-Flash, Partition `datalog` (Offset `0x7A000`) |
| Größe | – | 1560 KB (`0x186000` Byte) |
| Platz je Datensatz | 32 Byte (Slot) | 16 Byte (Slot) |
| Verhalten beim Start | Das Log wird bei jedem Start gelöscht (`init_datalog()`), nur die Einstellungen bleiben | Das Log wird beim Start nicht gelöscht, die Position wird aus dem Flash wiedergefunden |
| Neue Sensorauswahl | löscht das Log | löscht das Log nicht |

**Kapazität**, berechnet aus `datalog_partition` in [phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) (`reg = <0x0007a000 0x00186000>`)
und den Konstanten in [datalog_record.h](../../app/src/datalog/datalog_record.h):

1. Größe der Partition: `0x186000` Byte = 1 597 440 Byte.
2. Sektoren: 1 597 440 geteilt durch 4096 Byte ergibt **390 Sektoren**.
3. Slots je Sektor: 4096 geteilt durch 16 Byte ergibt 256 Slots. Slot 0 ist der Header, bleiben **255 Datensätze je Sektor**.
4. Alle Sektoren zusammen: 390 mal 255 ergibt **99 450 Datensätze**. Das sind 99 450 mal 16 = 1 591 200 Byte. Die übrigen 6240 Byte (390 Header zu je 16 Byte) halten die Sektor-Header.

Wenn der Ring voll ist, wird beim Weiterschreiben der älteste Sektor gelöscht. Danach sind es kurzzeitig nur 389 mal 255 = 99 195 Datensätze, bis der neue Sektor wieder gefüllt ist.
Im vollen Betrieb liegen also zwischen 99 195 und 99 450 Datensätze im Flash. Aus diesen Zahlen folgt die Zeit, die der Ring abdeckt (Datensätze mal Intervall):

| Intervall | Dauer bei 99 450 Datensätzen |
|-----------|------------------------------|
| 30 s (Standard bei „start“ ohne Intervall) | 2 983 500 s, rund 34,5 Tage |
| 300 s (Standard beim ersten Start ohne Einstellungen) | 29 835 000 s, rund 345 Tage |

Die Datensatzgröße im Flash ist immer 16 Byte, unabhängig davon, wie viele Sensoren ausgewählt sind.

## Ring im Flash

Der Code in `datalog.c` benutzt die Partition Sektor für Sektor:

- **Schreiben.** Ein Datensatz kommt in den nächsten freien Slot des aktuellen Sektors. Ist der Sektor voll (oder das Log noch leer),
  wird der nächste Sektor des Rings (mit Umlauf von hinten nach vorn) zuerst gelöscht und bekommt dann einen Header mit einer um eins höheren Sequenznummer
  als der Sektor davor. Die allererste Sequenznummer ist 1. Ein Slot wird zwischen zwei Löschvorgängen nur einmal beschrieben. Schlägt ein Schreibzugriff fehl,
  gilt der Slot trotzdem als belegt.
- **Position nach einem Neustart finden.** `ring_scan()` liest den Header jedes Sektors. Der Sektor mit der höchsten gültigen Sequenznummer ist der, in dem zuletzt geschrieben wurde.
  Darin sucht der Code ab Slot 1 den ersten völlig leeren Slot. Dort geht es weiter. Beschädigte Slots auf dem Weg zählen als belegt. Im Flash muss dafür nichts Zusätzliches
  gemerkt werden. Das Log übersteht deshalb Neustarts und Firmware-Updates, solange die Partition `datalog` nicht überschrieben wird.
- **Lesereihenfolge.** `ring_for_each()` beginnt beim ältesten Sektor, das ist der Sektor nach dem aktuellen. Ein Sektor gehört nur dann zum Ring, wenn seine Sequenznummer genau der Zahl entspricht,
  die ein lückenlos beschriebener Ring an dieser Stelle hätte. Veraltete Sektoren aus früheren Läufen werden so nicht mitgelesen. Gelesen wird in Stücken zu je 16 Slots.
- **Ring voll.** Dann wird der älteste Sektor gelöscht und neu benutzt. Die 255 ältesten Datensätze verschwinden auf einen Schlag. Es gibt keine Warnung.

### Was „Löschen“ wirklich tut

Der Befehl „erase“ (`ring_clear()`) löscht **nur einen einzigen Sektor**: den nächsten des Rings. Dieser Sektor bekommt einen Header, dessen Sequenznummer um die Zahl der Sektoren plus eins
höher ist als die bisher höchste (hier also um 391). Keiner der anderen Sektoren kann damit noch die erwartete Sequenznummer haben, und `ring_for_each()` liest sie nie mehr.
Die alten Datensätze stehen physisch weiter im Flash, bis ihre Sektoren wiederverwendet werden. Das Löschen ist also schnell, aber kein sicheres Entfernen der Daten.
Bei einem leeren Log tut der Befehl nichts. Ob das Löschen gelang, meldet der Code nicht zurück.

## Logger-Uhr

Das Gerät hat keine Echtzeituhr. Die Zeit in einem Datensatz zählt ganze Sekunden einer „Logger-Uhr“. Sie berechnet sich als Basiswert plus Sekunden seit dem Einschalten (die Betriebszeit, im Code `uptime`).

- Der Basiswert ist nach einem Neustart der Zeitstempel des zuletzt gespeicherten Datensatzes plus eine Sekunde. Gibt es keinen gültigen Datensatz, ist er 0.
  Gesucht wird in `ring_scan()` im aktuellen Sektor, und falls dieser nur seinen Header enthält, im letzten Slot des Sektors davor (nur wenn dessen Sequenznummer um eins niedriger ist).
- Die Zeit ist also innerhalb eines Einschaltzyklus genau. Eine Pause ohne Strom taucht als **keine Lücke** in den Zeitstempeln auf.
- Nach „erase“ und einem Neustart gibt es keinen gültigen Datensatz mehr, die Uhr beginnt wieder bei 0. Ohne Neustart läuft sie nach „erase“ einfach weiter.
- Die Uhr ist nicht mit der Uhr des Handys abgeglichen.

## Aufzeichnen

- **Start.** Die Initialisierung (`init_work_handler()`) läuft auf der Datalog-Work-Queue, damit sie das Hochfahren nicht aufhält. Sie öffnet die Partition, ruft `ring_scan()` auf, lädt oder
  importiert die Einstellungen und plant das erste Aufzeichnen. Lässt sich der Flash nicht öffnen, bleibt der Logger abgeschaltet (Fehlermeldung im Log).
- **Takt.** Der Aufzeichnungsauftrag plant sich als Erstes selbst für das nächste Intervall ein. Das Intervall wird dadurch nicht um die Lesezeit länger.
  Läuft der Logger nicht, ist die Maske 0 oder das Intervall 0, plant er sich nicht neu.
- **Handy verbunden.** Dann tut der Auftrag nichts, weil die Sensoren der laufenden Messung gehören. Es entstehen Lücken im Log, der Takt läuft aber weiter.
- **Sensoren lesen.** `phyfob_sensor_read_all()` in [sensor_common.c](../../app/src/sensors/sensor_common.c) bittet die Sensor-Work-Queue, jeden ausgewählten Sensor einmal zu lesen, und wartet darauf.
  Zuordnung: STCC4 liefert CO₂, HDC1080 Temperatur und Luftfeuchtigkeit, BMP581 den Druck. Die Temperatur des BMP581 und der LSM6DSR werden nicht geloggt. Die Sensoren werden in alphabetischer Reihenfolge
  ihrer Namen gelesen, damit der HDC1080 vor dem STCC4 kommt, der Temperatur und Luftfeuchtigkeit zur Korrektur seines CO₂-Werts nutzt (so steht es im Kommentar). Ist ein Sensor nicht bereit oder schlägt sein Lesen fehl, bleibt sein Wert `NAN`.
  Antwortet die Sensor-Work-Queue nicht innerhalb von `CONFIG_PHYFOB_SENSOR_READ_TIMEOUT_S` (Standard 10 s), gibt es für diesen Takt keinen Datensatz.
- **Schreiben.** `datalog_record_encode()` baut den 16-Byte-Datensatz, `ring_append()` schreibt ihn. Auch ein Datensatz ohne einen einzigen gültigen Wert (Maske 0) wird geschrieben.

### Einstellungen der Kconfig

| Option | Standard | Bedeutung |
|--------|----------|-----------|
| `PHYFOB_DATALOG_INIT_PRIORITY` | 60 | Start nach den Settings und nach der Sensor-Work-Queue |
| `PHYFOB_DATALOG_STACK_SIZE` | 2048 | Stapelspeicher der Datalog-Work-Queue in Byte |
| `PHYFOB_DATALOG_PRIORITY` | 10 | Thread-Priorität. Laut Kommentar weniger dringend als die Sensor-Work-Queue, damit ein Auslesen die Live-Daten nicht verzögert. |
| `PHYFOB_DATALOG_TEST_FILL` | aus | Testbefehl `0x7E` |
| `PHYFOB_DATALOG_LOG_LEVEL` | (aus der Vorlage für Log-Einstellungen) | Detailgrad der Logmeldungen |

## Auslesen

Der Befehl „dump“ startet `dump()` auf der Datalog-Work-Queue. Das Auslesen **läuft nur, solange eine Messung läuft**, das heißt, nachdem das Handy `0x01` auf die Run-Control-Characteristic `cddf0004` geschrieben hat
(Kanal `run_ctrl_chan`). Ohne laufende Messung, bei Maske 0 oder ohne geöffneten Flash kehrt `dump()` ohne Meldung an das Handy zurück.
Der Beginn der Messung ist der Nullpunkt der Zeit im ausgelesenen Format.

- **Reihenfolge.** Vom ältesten zum neuesten Datensatz.
- **Zeit.** Die Zeit eines Datensatzes im Paket ist seine Logger-Zeit minus die Logger-Zeit zu Beginn der Messung, in ganzen Sekunden. Datensätze von vor der Messung sind negativ.
- **Alter.** Bei einem Alter ungleich 0 werden nur Datensätze gesendet, deren Zeit nicht älter ist als „jetzt minus Alter in Minuten mal 60“ auf der Logger-Uhr. Ist das Alter größer als die Logger-Zeit, gilt alles.
- **Pakete.** Die Notifications sind höchstens 244 Byte (und nicht größer als die Verbindung erlaubt). Ein Paket wird gesendet, wenn der nächste Datensatz mit seiner Höchstgröße von 20 Byte nicht mehr hineinpasst,
  die Pakete sind deshalb unter Umständen etwas kürzer als möglich. Ist die erlaubte Nutzlast kleiner als 20 Byte, wird nicht gesendet.
- **Takt (Flusskontrolle).** Jedes Paket geht über `ble_gatt_notify()` mit 5 s Wartezeit (siehe [Bluetooth, Flusskontrolle](ble.md#flusskontrolle)). Dem Bluetooth-Stack werden gleichzeitig höchstens so viele Notifications übergeben, wie die Option
  `PHYFOB_BLE_TX_IN_FLIGHT` erlaubt (Standard 8). Ein Platz wird erst frei, wenn der Stack das Paket als gesendet meldet. Das Auslesen läuft also im Tempo der Verbindung.
  Ist in 5 s kein Platz frei, bricht das Auslesen ab (und der Zähler der verworfenen Notifications in `cddf1021` steigt um eins).
- **Verbindung bricht ab oder Messung endet.** Nach jedem Datensatz prüft der Code, ob die Verbindung noch besteht und die Messung noch läuft. Sonst endet die Schleife. Fehlt die Verbindung, scheitert auch der Versuch, das letzte Paket zu senden
  (`-ENOTCONN`), und das Auslesen gilt als abgebrochen. Der Code merkt sich nicht, was schon gesendet wurde. Ein neuer „dump“ beginnt wieder beim Ältesten. Das Log selbst wird durch ein Auslesen nie verändert.
- **Ende.** Der Code sendet keine Abschlussmarke. Das Handy erkennt das Ende nur daran, dass keine Daten mehr kommen. Im Log der Firmware steht am Schluss die Zahl der gesendeten Datensätze und die Dauer in Millisekunden.

!!! note "Noch offen"
    Wie schnell ein volles Log ausgelesen wird, ist nicht gemessen. Auch die Dauer eines Schreibzugriffs und eines Sektor-Löschens im Flash steht nirgends im Code.
    Der Logger-Thread ist während dieser Zeit blockiert.

## BTHome

BTHome ist ein offenes Format, mit dem Sensoren Werte im Advertising verschicken, ohne dass sich jemand verbinden muss (zum Beispiel für Home Assistant).
Der Logger veröffentlicht eine BTHome-Nachricht auf `bthome_chan`

- nach **jedem Takt, in dem ein Datensatz aufgenommen wurde**, solange BTHome an ist und kein Handy verbunden ist. Es wird auch dann veröffentlicht, wenn das Schreiben in den Flash fehlgeschlagen ist.
- Die Nachricht enthält nur die Werte, die wirklich gemessen wurden (die Maske des gespeicherten Datensatzes). Hat kein Sensor einen Wert geliefert,
  veröffentlicht der Logger in diesem Takt nichts: Der Zustandsautomat in [app_sm.c](../../app/src/app/app_sm.c) wertet eine Nachricht mit Maske 0 als „Burst beenden“.
- Beim Ausschalten (Befehl `0x04` mit Parameter 0) veröffentlicht der Logger einmal eine leere Nachricht, um einen laufenden Burst zu beenden.
  Das Einschalten sendet nichts. Die erste Nachricht kommt mit dem nächsten Datensatz.

Was der Zustandsautomat daraus macht: Im Zustand „Advertising im Leerlauf“ und während eines Bursts wechselt das Gerät in den BTHome-Zustand und sendet für
`PHYFOB_BTHOME_BURST_SECONDS` Sekunden (Standard 10, erlaubt 1 bis 120) Advertising mit den Werten. Neue Werte starten den Burst neu.
Im Zustand „schnelles Advertising“ nach einer Trennung werden BTHome-Werte übersprungen. Aufbau der Nutzlast und Advertising-Intervalle: [Bluetooth](ble.md#bthome-daten).

## Stromsparen

Der Logger-Code selbst schaltet den Flash nicht um. Im Devicetree trägt der Flash `has-dpd` (Deep Power Down, ein Schlafzustand des Flash-Chips) und
`zephyr,pm-device-runtime-auto`. Laut Kommentar dort liegt der Flash dann außer beim Lesen und Schreiben im Deep Power Down. In `app/prj.conf` ist `CONFIG_PM_DEVICE_RUNTIME=y` gesetzt.
Der Logger schreibt nur nach einem Intervall und pausiert, solange ein Handy verbunden ist.

!!! note "Noch offen"
    Der Stromverbrauch des Loggers ist weder in v2 noch für das Schreiben in v1 gemessen. Ob der Flash im Betrieb tatsächlich in den Deep Power Down geht, ist nicht geprüft.
    Messanleitung und v1-Referenz: [Energie](../energie.md).

## Wo im Code?

- [app/src/datalog/](../../app/src/datalog/) – Modul
- [app/src/datalog/datalog.c](../../app/src/datalog/datalog.c) – Ring (`ring_*`), Logger-Uhr (`logger_now()`), `tick_work_handler()`, `dump()`, `cmd_work_handler()`, `datalog_validate_cmd()`, `cfg_import_v1()`
- [app/src/ble/gatt.c](../../app/src/ble/gatt.c) – `datalog_cfg_read()`, `datalog_cfg_write()` und `ble_gatt_notify()`
- [app/src/ble/bthome.c](../../app/src/ble/bthome.c) – BTHome-Nutzlast
- [app/src/app/app_sm.c](../../app/src/app/app_sm.c) – BTHome-Burst im Zustandsautomaten
- [app/src/app/app_settings.c](../../app/src/app/app_settings.c) – Settings laden
- [app/src/sensors/sensor_common.c](../../app/src/sensors/sensor_common.c) – `phyfob_sensor_read_all()`
- [boards/phyphox/phyfob/phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) – Flash-Partitionen (`datalog_partition`, `storage_partition`)
- [phyfob-interface.yaml](../../phyfob-interface.yaml) – Abschnitt `control.datalog`
