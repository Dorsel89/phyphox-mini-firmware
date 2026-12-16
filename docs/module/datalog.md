# Datalogger

!!! warning "Nur das Datenformat 2 ist am Board getestet"
    Getestet ist das Flash-Format 2 mit der Zeitrekonstruktion: auf **einem Board** (A50) mit einem **Debug-Build mit Testbefüllung**
    (11. November 2026), Zahlen im Abschnitt [Messungen am Board](#messungen-am-board).
    **Nicht getestet** sind unter anderem die Zeit der echten phyphox-App, Stromausfall beim Schreiben und mehr als drei Sitzungen
    ([vollständige Liste](#nicht-getestet)). Der Stromverbrauch ist gemessen ([Stromsparen](#stromsparen)). Der [Bewegungs-Logger](#bewegungs-logger) ist gebaut, aber noch auf keinem Board gelaufen.
    Alles andere auf dieser Seite beschreibt den Code.

## Aufgabe

Der Datalogger zeichnet Sensorwerte auf, während **kein Handy verbunden** ist, und liefert sie später per BLE aus.
Er gibt dem Gerät so eine zweite Rolle als autonomer Logger. Er kennt zwei Betriebsarten, von denen immer nur eine läuft:

- **Umwelt** (der größte Teil dieser Seite): in einem festen Intervall ein Datensatz mit CO₂, Temperatur, Luftfeuchtigkeit und Druck,
  zum Beispiel für Langzeitmessungen. Optional gehen die Werte nach jedem Datensatz als BTHome-Advertising hinaus.
- **Bewegung**: Beschleunigung und/oder Drehrate des LSM6DSR mit 12,5 bis 208 Hz, eine Aufnahme je Startbefehl,
  siehe [Bewegungs-Logger](#bewegungs-logger). Das Protokoll ist dasselbe wie in Firmware 1.2.0.

Ein Wechsel der Betriebsart löscht das Log (`ring_clear()`).

Der Ablauf der Betriebsart Umwelt im Überblick, so wie ihn [envlog.c](../../app/src/datalog/envlog.c) umsetzt:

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
| [app/src/datalog/datalog.h](../../app/src/datalog/datalog.h) | Schnittstelle: `struct datalog_state`, `datalog_get_state()`, `datalog_state_encode()`, `datalog_validate_cmd()` |
| [app/src/datalog/datalog_internal.h](../../app/src/datalog/datalog_internal.h) | Was sich die Dateien des Moduls teilen: Ring- und Uhrzustand, Einstellungen, Paketpuffer zum Auslesen |
| [app/src/datalog/datalog.c](../../app/src/datalog/datalog.c) | Start, Einstellungen, Befehle, zbus-Listener, Echtzeit, Paketpuffer zum Auslesen, Zustand für den Lesezugriff |
| [app/src/datalog/ring.c](../../app/src/datalog/ring.c) | Ringspeicher (Zugriff mit Bereichsprüfung, Header lesen, Position nach einem Neustart finden), Logger-Zeit |
| [app/src/datalog/envlog.c](../../app/src/datalog/envlog.c) | Betriebsart Umwelt: Segment-Header, periodisches Aufzeichnen, `ring_clear()`, Auslesen, Testbefehl |
| [app/src/datalog/motionlog.c](../../app/src/datalog/motionlog.c) | Betriebsart Bewegung: Blöcke des LSM6DSR in Sektoren schreiben, Zusammenfassung der neuesten Aufnahme, Auslesen |
| [app/src/datalog/motionlog_sm.c](../../app/src/datalog/motionlog_sm.c), [motionlog_sm.h](../../app/src/datalog/motionlog_sm.h) | Zustandsautomat (SMF): wann eine Bewegungsaufnahme beginnt und endet |
| [app/src/datalog/datalog_record.h](../../app/src/datalog/datalog_record.h), [datalog_record.c](../../app/src/datalog/datalog_record.c) | Format im Flash (Datensatz, Segment-Header) und zum Client, reine Funktionen ohne Hardwarezugriff |
| [app/src/datalog/motionlog_record.h](../../app/src/datalog/motionlog_record.h), [motionlog_record.c](../../app/src/datalog/motionlog_record.c) | Format der Bewegungssektoren und zum Client, reine Funktionen |
| [app/src/datalog/Kconfig](../../app/src/datalog/Kconfig) | Einstellungen des Moduls |
| [app/src/datalog/CMakeLists.txt](../../app/src/datalog/CMakeLists.txt) | Baut die Dateien, die Bewegungsdateien nur mit `PHYFOB_MOTIONLOG` |
| [app/overlays/datalog_test.conf](../../app/overlays/datalog_test.conf) | Schaltet den Testbefehl `0x7E` ein |
| [app/src/events/events.h](../../app/src/events/events.h) | Befehle (`enum datalog_cmd`), Sensormaske (`LOG_SENSOR_*`), Kanäle `datalog_cmd_chan`, `bthome_chan`, `time_sync_chan` und `motion_ctrl_chan`, die Warteschlange `motion_q` |

Die Module des Geräts reden nicht direkt miteinander, sondern über „zbus“-Kanäle, das sind Nachrichtenkanäle von Zephyr.
Der Logger hört auf vier Kanäle: `datalog_cmd_chan` (Befehle), `conn_state_chan` (Verbindung steht oder nicht),
`run_ctrl_chan` (eine Messung läuft oder nicht) und `time_sync_chan` (die Echtzeit, die phyphox mitschickt). Er veröffentlicht auf `bthome_chan`
und, für eine Bewegungsaufnahme, auf `motion_ctrl_chan` an den LSM6DSR. Die Messwerte einer Bewegungsaufnahme kommen nicht über zbus,
sondern über die Warteschlange `motion_q` (siehe [Bewegungs-Logger](#bewegungs-logger)).

## Konfiguration

### Befehle

Der Logger wird über `cddf1011` gesteuert. Ein Befehl ist ein 4-Byte-Frame: Befehl, Sensormaske, Parameter (uint16, little endian).
Nur `0x05` hat 7 Byte: dahinter folgen Rate, Messbereich Beschleunigung und Messbereich Drehrate.

| Befehl | Name | Parameter | Wirkung im Code |
|--------|------|-----------|-----------------|
| `0x00` | stop | – | Setzt „läuft“ auf 0, speichert die Einstellungen, bricht den Zeitgeber für das nächste Aufzeichnen ab. Eine vorbereitete Bewegungsaufnahme wird verworfen. Das Log bleibt unverändert. |
| `0x01` | start (Umwelt) | Logintervall in Sekunden (0 bedeutet 30 s) | Übernimmt Sensormaske und Intervall, setzt „läuft“ auf 1, speichert die Einstellungen. Der erste Datensatz entsteht erst nach einem vollen Intervall. Eine neue Sensormaske löscht das Log nicht. Kommt der Logger aus der Betriebsart Bewegung, wird das Log gelöscht. |
| `0x02` | dump (Auslesen) | maximales Alter der Datensätze in Minuten (0 bedeutet alles) | Sendet das Log an das Handy, siehe [Auslesen](#auslesen). Nur in der Betriebsart Umwelt, sonst sendet er nichts. |
| `0x03` | erase (Löschen) | – | Verwirft alle Datensätze, siehe [Was „Löschen“ wirklich tut](#was-loschen-wirklich-tut). |
| `0x04` | BTHome | 0 bedeutet aus, jeder andere Wert an | Schaltet BTHome ein oder aus und speichert die Einstellungen. |
| `0x05` | Bewegungsaufnahme vorbereiten | Startverzögerung in Sekunden; Byte 1 sind die Sensoren (Bit 0 Beschleunigung, Bit 1 Drehrate) | Wechselt in die Betriebsart Bewegung (aus Umwelt: Log löschen) und bereitet genau eine Aufnahme vor, siehe [Bewegungs-Logger](#bewegungs-logger). |
| `0x06` | Bewegungsaufnahme auslesen | Nummer der Aufnahme, 0 ist die neueste | Nur in der Betriebsart Bewegung, siehe [Auslesen einer Bewegungsaufnahme](#auslesen-einer-bewegungsaufnahme). |
| `0x7E` | Test-Fill (Testdaten) | Anzahl der Datensätze | Nur mit der Kconfig-Option `PHYFOB_DATALOG_TEST_FILL`, siehe [Testbefehl](#testbefehl). |

Maske (Bits der Sensorauswahl, nur bei „start“ ausgewertet): Bit 0 CO₂, Bit 1 Temperatur, Bit 2 Luftfeuchtigkeit, Bit 3 Druck.
Alle vier zusammen sind `0x0F` (`LOG_SENSOR_ALL`).

**Was abgelehnt wird.** Das prüft `datalog_validate_cmd()`, bevor der Befehl veröffentlicht wird. Ein abgelehnter Schreibzugriff
wird mit dem ATT-Fehler „value not allowed“ beantwortet (`BT_ATT_ERR_VALUE_NOT_ALLOWED`, ATT ist das Zugriffsprotokoll von Bluetooth LE):

- „start“ mit einer Maske, in der ein Bit oberhalb von Bit 3 gesetzt ist (Maske größer als `0x0F`),
- `0x05` ohne Sensor oder mit einem Bit oberhalb von Bit 1, mit einer Rate außerhalb von 1 bis 5 oder einem unbekannten Messbereich
  (Firmware 1.2.0 hat solche Befehle stillschweigend ignoriert),
- jeder Befehl, der nicht in der Tabelle steht,
- Befehl `0x7E`, wenn die Firmware ohne `PHYFOB_DATALOG_TEST_FILL` gebaut wurde.

Alles andere nimmt die Prüfung an, auch „start“ mit Maske 0 und jedes Intervall von 0 bis 65535. Mit Maske 0 oder Intervall 0 wird
allerdings kein Zeitgeber gestartet, es entstehen also keine Datensätze (`envlog_tick_start()`).
Zusätzlich lehnt `datalog_cfg_write()` in [gatt.c](../../app/src/ble/gatt.c) Schreibzugriffe ab, die über das Ende des 7-Byte-Frames hinausgehen
(`BT_ATT_ERR_INVALID_ATTRIBUTE_LEN`).

**Fehlende Bytes.** Der Frame wird in `gatt.c` zwischengespeichert. Schreibt ein Client weniger Bytes, behalten die fehlenden Bytes den Wert
des vorherigen Schreibzugriffs. Ausgeführt wird der Befehl, sobald Byte 0 geschrieben wird. Ein Schreibzugriff, der erst bei einem
späteren Offset beginnt, füllt nur den Frame und löst nichts aus. Wer zum Beispiel nur das Befehlsbyte `0x02` schreibt, liest das maximale
Alter aus dem früheren Schreibzugriff.

**Befehlswarteschlange.** Die Befehle gehen über eine Warteschlange mit Platz für vier Einträge zur Work-Queue. Ist sie voll,
wird ein weiterer Befehl ohne Fehlermeldung verworfen (der Schreibzugriff selbst meldet trotzdem Erfolg). Während eines Auslesens
bleiben neue Befehle liegen, denn die Work-Queue ist dann mit dem Auslesen beschäftigt. Ein „stop“ kann ein laufendes Auslesen deshalb nicht unterbrechen.
Ein zweiter „dump“ (`0x02` oder `0x06`), solange einer wartet oder läuft, wird ignoriert.

Solange der Flash nicht geöffnet werden konnte (oder die Initialisierung noch läuft), werden alle Befehle verworfen.

### Lesen von `cddf1011`

Ein Lesezugriff liefert 37 Byte (`datalog_cfg_read()` in [gatt.c](../../app/src/ble/gatt.c), zusammengesetzt von `datalog_state_encode()`).
Die ersten 5 Byte sind dieselben wie in Firmware 1.1.x, die Bytes 5 bis 32 dieselben wie in 1.2.0, die Bytes 33 bis 36 sind neu.
Alle Zahlen little endian.

| Byte | Inhalt |
|------|--------|
| 0 | `0x01`, wenn der Umwelt-Logger läuft, sonst `0x00` |
| 1 | Sensormaske |
| 2 und 3 | Logintervall in Sekunden (uint16) |
| 4 | `1`, wenn BTHome an ist, sonst `0` |
| 5 | Betriebsart: 0 Umwelt, 1 Bewegung |
| 6 | Zustand der Bewegungsaufnahme: 0 Leerlauf, 1 vorbereitet (beginnt beim Trennen), 2 Startverzögerung läuft, 3 nimmt auf |
| 7 | wie die letzte Aufnahme endete (seit dem letzten Start): 0 –, 1 Handy verbunden, 2 Auto-Stopp, 3 Neustart, 4 Stopp-Befehl |
| 8 bis 11 | Sensoren, Rate, Messbereich Beschleunigung, Messbereich Drehrate, wie mit `0x05` geschrieben |
| 12 und 13 | Startverzögerung in Sekunden (uint16) |
| 14 bis 17 | neueste Aufnahme: gespeicherte Messzeitpunkte (uint32), so viele sendet `0x06` |
| 18 und 19 | Zahl der Aufnahmen im Log (uint16) |
| 20 bis 23 | neueste Aufnahme: Unix-Zeit des ersten gespeicherten Werts (uint32), 0 wenn unbekannt |
| 24 bis 27 | neueste Aufnahme: Dauer in ms (uint32) |
| 28 | Bit 0: Anfang der neuesten Aufnahme überschrieben, Bit 1: sie hat Lücken (FIFO-Überlauf) |
| 29 bis 32 | gemessene Periode der neuesten Aufnahme in ns (uint32) |
| 33 bis 36 | Messzeitpunkte, die der ganze Ring mit den eingestellten Sensoren fasst (uint32): 131 430 mit beiden, 262 860 mit einem |

Die Werte kommen aus einer Kopie, die `state_update()` nach jeder Änderung auf der Datalog-Work-Queue anlegt und `datalog_get_state()` unter einer Sperre liefert.
Vor Abschluss der Initialisierung und wenn der Flash nicht verfügbar ist, sind alle Bytes 0.
Ein Client ohne „long read“ bekommt bei der kleinsten ATT-MTU (23) nur die ersten 22 Byte; phyphox handelt eine größere MTU aus.

Vollständige Tabellen für Clients: [BLE-Schnittstelle, Datalogger](../ble-schnittstelle.md#control-datalog).

### Speicherung der Einstellungen

Sensormaske, Intervall, „läuft“ und BTHome liegen im Settings-Subsystem von Zephyr unter dem Schlüssel `datalog/cfg`,
Betriebsart und die Einstellungen der Bewegungsaufnahme (Sensoren, Rate, Messbereiche, Startverzögerung, 8 Byte) unter `datalog/motion`.
Der zweite Schlüssel wird erst geschrieben, wenn das Gerät einmal in der Betriebsart Bewegung war. Ein gespeicherter Wert mit unzulässigen Einstellungen wird beim Laden verworfen.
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

Der Parameter ist die Anzahl `n` der Datensätze. Die Funktion `envlog_test_fill()` hängt `n` erfundene Datensätze mit allen vier Werten an das Log an,
so als hätte der Logger `n` Intervalle lang bis jetzt gelaufen. Die Zeiten liegen im Abstand des eingestellten Intervalls
(bei Intervall 0: 1 s) und enden bei der aktuellen Logger-Zeit. Was danach aufgezeichnet wird, gehört nicht mehr zu dieser künstlichen Reihe (es beginnt mit einem neuen Header). Die Werte hängen vom Zähler `i` ab: CO₂ `400 + (i mod 600)` ppm, Temperatur `20 + (i mod 50) / 10` °C,
Luftfeuchtigkeit `40 + (i mod 30)` %RH, Druck `1000 + (i mod 20) / 10` hPa. Bestehende Datensätze werden nicht gelöscht. Beim ersten Schreibfehler hört die Funktion auf.
Der Zweck ist, ein volles Auslesen auf dem Labortisch zu testen.

## Datenformat

Auslesen über die Daten-Characteristic `cddf1010`. Die Datensätze werden hintereinander gepackt und auf Notifications verteilt.
Eine Notification ist ein Datenpaket, das das Gerät von sich aus an das Handy schickt. Sie ist höchstens 244 Byte lang und nie länger, als die Verbindung erlaubt (`ble_gatt_max_payload()`).
Ein Datensatz wird nie auf zwei Notifications geteilt.

| Feld | Typ | Bedeutung |
|------|-----|-----------|
| `t` | int32, s | Sekunden relativ zum Start der Messung, negativ für Datensätze davor (beim Auslesen aus den Segment-Headern zusammengesetzt, siehe [Auslesen](#auslesen)) |
| `co2` | float32, ppm | nur wenn Maskenbit 0 gesetzt |
| `temperature` | float32, °C | nur wenn Maskenbit 1 gesetzt |
| `humidity` | float32, %RH | nur wenn Maskenbit 2 gesetzt |
| `pressure` | float32, hPa | nur wenn Maskenbit 3 gesetzt |

Die Länge eines Datensatzes ist 4 plus 4 mal die Zahl der gesetzten Maskenbits. Die Felder folgen in der Reihenfolge der Bits.
Welche Maske gilt, bestimmt die **aktuelle Einstellung zum Zeitpunkt des Auslesens**, nicht der einzelne Datensatz im Flash.
Fehlt ein Wert in einem Datensatz (Sensor ausgefallen oder bei einer früheren Auswahl nicht gemessen), sendet das Gerät dafür `NAN` („keine Zahl“).
Ein Wert, den ein Datensatz hat, der aber nicht in der aktuellen Maske steht, wird nicht gesendet.

### Format im Flash (Format 2)

Aus [datalog_record.h](../../app/src/datalog/datalog_record.h): Die Partition ist ein Ring aus 4-KB-Sektoren (4096 Byte). Jeder Sektor ist in 409 Slots
zu je 10 Byte geteilt, die letzten 6 Byte des Sektors bleiben ungenutzt. Ein Slot trägt entweder einen Datensatz oder ein Drittel eines Segment-Headers.
Ein gelöschter Slot (alles `0xFF`) ist leer. Alle Werte little endian.

Ein Datensatz trägt **keine Zeit**. Die Zeit steht im Segment-Header davor.

| Datensatz (1 Slot) | Offset | Typ | Einheit | Wert „nicht verfügbar“ |
|--------------------|--------|-----|---------|------------------------|
| pressure | 0 | u24 | 0,1 Pa (1 hPa sind 1000 Einheiten), begrenzt auf 0 bis 2 000 000 | `0xFFFFFF` |
| co2 | 3 | u16 | ppm, begrenzt auf 0 bis 65 534 | `0xFFFF` |
| temp | 5 | i16 | 0,01 °C, begrenzt auf −32 767 bis 32 767 | `0x8000` |
| humidity | 7 | u16 | 0,01 %RH, begrenzt auf 0 bis 65 534 | `0xFFFF` |
| crc8 | 9 | u8 | Prüfsumme (Polynom `0x07`, Startwert `0xFF`) über die Bytes 0 bis 8 | – |

| Segment-Header (3 Slots, 30 Byte) | Offset | Typ | Bedeutung |
|-----------------------------------|--------|-----|-----------|
| marker | 0 | u24 | `0xFFFFFE` (steht dort, wo im Datensatz der Druck steht) |
| version | 3 | u8 | 2 |
| seq | 4 | u32 | Sequenznummer des Sektors, der zuletzt geschriebene Sektor hat die höchste |
| session | 8 | u16 | zählt die Neustarts (Sitzung) |
| interval | 10 | u16 | Sekunden zwischen zwei Datensätzen |
| mask | 12 | u8 | Sensormaske, also welche Werte angefordert waren |
| flags | 13 | u8 | Bit 0: `utc` ist gültig |
| clock | 14 | u32 | Logger-Zeit des nächsten Datensatzes in Sekunden |
| utc | 18 | u32 | Unix-Zeit (UTC) zu dieser Logger-Zeit in Sekunden, 0 wenn unbekannt |
| Füllbytes `0xFF` | 22 | 4 Byte | – |
| crc32 | 26 | u32 | Prüfsumme des Headers |

Ein „nicht verfügbarer“ Wert (zum Beispiel von einem Sensor, der nicht antwortet, oder ein Wert, der nicht in der Maske stand) wird mit dem Sonderwert gespeichert.
Ein Datensatz sieht dadurch nie wie ein leerer Slot (alles `0xFF`) aus. Der Startwert `0xFF` der Prüfsumme sorgt dafür, dass ein Slot aus lauter Nullen nicht als gültig durchgeht.
`datalog_record_decode()` unterscheidet leere Slots von beschädigten (Prüfsumme falsch, zum Beispiel Stromausfall beim Schreiben).
Beim Auslesen zählt ein beschädigter Slot als ein Datensatz ohne Werte: Er wird nicht gesendet, die Zeiten der Datensätze dahinter stimmen aber weiter.
Ein beschädigter Header lässt dagegen alle Datensätze bis zum nächsten Header aus (im Code so angelegt, nie provoziert).

Frühere Formate: Firmware v1 benutzte Slots von 32 Byte (Zeit und je ein float32 pro Wert). Format 1 dieser Firmware benutzte Slots von 16 Byte mit Zeit und Maske in jedem Datensatz.
Sektoren in einem früheren Format werden nicht erkannt: Beim ersten Start mit Format 2 ist das Log leer. Ein ausgeliefertes Gerät mit Format 1 gibt es nicht.

**Wann ein neuer Header geschrieben wird** (kostet 3 Slots, also 3 Datensätze Platz):

- beim ersten Datensatz nach einem Neustart (neue Sitzung),
- wenn sich Intervall oder Sensorauswahl ändern oder das Logging mit „start“ neu beginnt (das Raster beginnt dann neu),
- wenn der nächste Datensatz nicht genau ein Intervall nach dem vorigen liegt: Das Logging pausierte, solange ein Handy verbunden war, die Sensor-Work-Queue antwortete nicht rechtzeitig (dann gibt es für diesen Takt keinen Datensatz) oder die Datalog-Work-Queue kam um ein ganzes Intervall zu spät. Fallen nur die Sensoren selbst aus, entsteht ein Datensatz mit lauter „nicht verfügbar“ und kein neuer Header,
- wenn die erste Echtzeit einer Sitzung eintrifft (sofort geschrieben, auch wenn danach kein Datensatz mehr folgt),
- wenn ein Sektor voll ist (der nächste Sektor beginnt immer mit einem Header),
- nach „erase“.

Jeder Sektor beginnt mit einem Segment-Header. Weitere Header stehen mitten im Sektor, wenn sich Zeit oder Einstellungen ändern. Ein Header mitten im Sektor wird nur geschrieben, wenn danach
noch mindestens ein Datensatz hineinpasst, sonst beginnt der nächste Sektor.

Die Datensätze liegen auf einem festen Raster (Start plus n mal Intervall, gemessen in Betriebszeit), nicht „ein Intervall nach dem Schreiben des letzten Datensatzes“.

Zum Client geht weiter das Format von v1 (`datalog_record_export()`), siehe [Datenformat](#datenformat): int32-Zeit, dann je ein float32 für CO₂, Temperatur, Luftfeuchtigkeit, Druck [hPa] nach Maske, höchstens 20 Byte.

### Speicher

| | v1 | v2 (Devicetree) |
|--|-----|-----------------|
| Ort | externer SPI-Flash, Partition `datalog` | externer SPI-Flash, Partition `datalog` (Offset `0x7A000`) |
| Größe | – | 1560 KB (`0x186000` Byte) |
| Platz je Datensatz | 32 Byte (Slot) | 10 Byte (Slot) |
| Verhalten beim Start | Das Log wird bei jedem Start gelöscht (`init_datalog()`), nur die Einstellungen bleiben | Das Log wird beim Start nicht gelöscht, die Position wird aus dem Flash wiedergefunden |
| Neue Sensorauswahl | löscht das Log | löscht das Log nicht |

**Kapazität**, berechnet aus `datalog_partition` in [phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) (`reg = <0x0007a000 0x00186000>`)
und den Konstanten in [datalog_record.h](../../app/src/datalog/datalog_record.h):

1. Größe der Partition: `0x186000` Byte = 1 597 440 Byte.
2. Sektoren: 1 597 440 geteilt durch 4096 Byte ergibt **390 Sektoren**.
3. Slots je Sektor: 4096 geteilt durch 10 Byte ergibt **409 Slots** (6 Byte bleiben ungenutzt).
4. Ein Segment-Header braucht 3 Slots, bleiben **406 Datensätze je Sektor**, wenn ein Sektor nur seinen eigenen Header enthält.
5. Alle Sektoren zusammen: 390 mal 406 ergibt **höchstens 158 340 Datensätze**. Das sind 1 583 400 Byte. Dazu kommen 390 Header zu je 30 Byte (11 700 Byte) und 390 mal 6 ungenutzte Byte (2340 Byte): zusammen die 1 597 440 Byte der Partition.

**Jeder zusätzliche Segment-Header kostet 3 Datensätze.** 158 340 sind also die Obergrenze, die nur erreicht wird, wenn jeder Sektor genau einen Header hat. Häufige Neustarts, Pausen wegen eines
verbundenen Handys oder ein neues Intervall verbrauchen Platz.

Wenn der Ring voll ist, wird beim Weiterschreiben der älteste Sektor gelöscht. Danach sind es kurzzeitig nur 389 mal 406 = 157 934 Datensätze (mit einem Header je Sektor), bis der neue Sektor wieder gefüllt ist.
Im vollen Betrieb liegen also zwischen etwa 157 934 und 158 340 Datensätze im Flash, bei zusätzlichen Headern entsprechend weniger. Die Zeit, die der Ring abdeckt (Datensätze mal Intervall), bei
höchstens 158 340 Datensätzen und ohne zusätzliche Header:

| Intervall | Dauer bei 158 340 Datensätzen |
|-----------|-------------------------------|
| 30 s (Standard bei „start“ ohne Intervall) | 4 750 200 s, rund 55 Tage |
| 300 s (Standard beim ersten Start ohne Einstellungen) | 47 502 000 s, rund 550 Tage |

Die Datensatzgröße im Flash ist immer 10 Byte, unabhängig davon, wie viele Sensoren ausgewählt sind.

## Ring im Flash

Der Code in [ring.c](../../app/src/datalog/ring.c) und [envlog.c](../../app/src/datalog/envlog.c) benutzt die Partition Sektor für Sektor
(Bewegungssektoren: [Bewegungs-Logger](#bewegungs-logger)):

- **Schreiben.** Ein Datensatz kommt in den nächsten freien Slot des aktuellen Sektors. Ist der Sektor voll (oder das Log noch leer),
  wird der nächste Sektor des Rings (mit Umlauf von hinten nach vorn) zuerst gelöscht und bekommt dann einen Segment-Header mit einer um eins höheren Sequenznummer
  als der Sektor davor. Die allererste Sequenznummer ist 1. Ein Slot wird zwischen zwei Löschvorgängen nur einmal beschrieben. Schlägt ein Schreibzugriff fehl,
  gilt der Slot trotzdem als belegt.
- **Position nach einem Neustart finden.** `ring_scan()` liest den Header am Anfang jedes Sektors. Der Sektor mit der höchsten gültigen Sequenznummer ist der, in dem zuletzt geschrieben wurde.
  Darin liest der Code alle Slots bis zum ersten völlig leeren. Dort geht es weiter. Beschädigte Slots auf dem Weg zählen als belegt. Aus dem zuletzt gefundenen Header und der Zahl der Slots dahinter
  ergibt sich die Logger-Zeit, bei der es weitergeht (siehe [Zeit](#zeit)). Im Flash muss dafür nichts Zusätzliches
  gemerkt werden. Das Log übersteht deshalb Neustarts und Firmware-Updates, solange die Partition `datalog` nicht überschrieben wird.
- **Lesereihenfolge.** `envlog_dump()` beginnt beim ältesten Sektor, das ist der Sektor nach dem aktuellen. Ein Sektor gehört nur dann zum Ring (`ring_sector()` prüft das), wenn seine Sequenznummer genau der Zahl entspricht,
  die ein lückenlos beschriebener Ring an dieser Stelle hätte. Veraltete Sektoren aus früheren Läufen werden so nicht mitgelesen. Gelesen wird in Stücken zu je 16 Slots.
- **Ring voll.** Dann wird der älteste Sektor gelöscht und neu benutzt. Die ältesten Datensätze (bis zu 406) verschwinden auf einen Schlag. Es gibt keine Warnung.

### Was „Löschen“ wirklich tut

Der Befehl „erase“ (`ring_clear()`) löscht **nur einen einzigen Sektor**: den nächsten des Rings. Dieser Sektor bekommt einen Header, dessen Sequenznummer um die Zahl der Sektoren plus eins
höher ist als die bisher höchste (hier also um 391). Keiner der anderen Sektoren kann damit noch die erwartete Sequenznummer haben, und `ring_sector()` zählt sie nicht mehr zum Ring.
Die alten Datensätze stehen physisch weiter im Flash, bis ihre Sektoren wiederverwendet werden. Das Löschen ist also schnell, aber kein sicheres Entfernen der Daten.
Der neue Header trägt die aktuelle Logger-Zeit. Nach einem Neustart läuft die Logger-Zeit deshalb von diesem Header aus weiter (aus dem Code abgeleitet, nicht getestet).
Bei einem leeren Log tut der Befehl nichts. Ob das Löschen gelang, meldet der Code nicht zurück.

## Zeit

Das Gerät hat keine Echtzeituhr. Es gibt zwei Zeitangaben, die zusammen die Zeit eines Datensatzes ergeben.

### Logger-Zeit und Sitzungen

Die **Logger-Zeit** zählt ganze Sekunden. Sie berechnet sich als Basiswert plus Sekunden seit dem Einschalten (die Betriebszeit, im Code `uptime`).

- Nach einem Neustart ist der Basiswert die Logger-Zeit des Datensatzes, der auf den zuletzt gespeicherten folgen würde: Zeit im letzten Header plus Zahl der Slots dahinter mal Intervall.
  Die Logger-Zeit läuft also ein Intervall nach dem letzten Datensatz weiter (dazu kommt die Betriebszeit bis zum ersten neuen Datensatz). Gibt es keinen gültigen Header, ist der Basiswert 0.
- Die Zeit ist innerhalb eines Einschaltzyklus genau. Eine Pause ohne Strom taucht auf der Logger-Zeit als **keine Lücke** auf.
- Ein Einschaltzyklus heißt **Sitzung**. Jeder Neustart beginnt eine neue Sitzung. Die Sitzungsnummer steht in jedem Header.

Die Zeit eines Datensatzes wird aus dem Header davor berechnet: Der Datensatz an Position n hinter einem Header (n = 0, 1, …) wurde zur Logger-Zeit `clock + n * interval` aufgenommen.

### Echtzeit von phyphox

phyphox schickt bei jedem Ereignis die Systemzeit des Handys mit (17 Byte auf `cddf0004`, siehe [Run-Control](../ble-schnittstelle.md#control-run)).
Die Firmware übernimmt davon Folgendes:

- Sie nimmt die Systemzeit nur an, wenn sie zwischen dem 1. Januar 2020 und dem 1. Januar 2100 liegt. Little endian akzeptiert sie auch (verkehrt herum gelesen liegt eine Zeit nie in diesem Bereich).
  Ein Schreibzugriff von einem Byte (wie in den Testskripten) funktioniert wie bisher und trägt keine Zeit.
- Nur die **erste** Zeit einer Sitzung zählt. Sie wird in einem Segment-Header gespeichert, sofort und auch dann, wenn danach kein Datensatz mehr folgt, und **datiert alle Datensätze dieser Sitzung**, auch die,
  die vor ihrem Eintreffen aufgenommen wurden (die Betriebszeit läuft durch). Spätere Zeiten derselben Sitzung werden ignoriert.
- Die Zeit kommt über den Kanal `time_sync_chan` (gesendet von [gatt.c](../../app/src/ble/gatt.c), gehört von `datalog.c`). Die Auflösung ist eine Sekunde.
- Die Drift des 32-kHz-Quarzes wird nicht korrigiert. Sie ist nicht gemessen.

!!! warning "Noch nicht mit der phyphox-App geprüft"
    Das Byte-Layout des 17-Byte-Frames stammt aus der phyphox-Arduino-Bibliothek und ist mit der echten App (Android, iOS) auf dieser Firmware noch nicht ausprobiert.
    Getestet wurde mit einer Zeit, die ein Skript geschickt hat (siehe [Messungen am Board](#messungen-am-board)).

## Aufzeichnen

- **Start.** Die Initialisierung (`init_work_handler()`) läuft auf der Datalog-Work-Queue, damit sie das Hochfahren nicht aufhält. Sie öffnet die Partition, ruft `ring_scan()` auf, lädt oder
  importiert die Einstellungen und plant das erste Aufzeichnen. Lässt sich der Flash nicht öffnen, bleibt der Logger abgeschaltet (Fehlermeldung im Log).
- **Takt.** Die Datensätze liegen auf einem festen Raster in Betriebszeit (Start plus n mal Intervall). Der Aufzeichnungsauftrag plant sich als Erstes selbst für den nächsten Rasterpunkt ein.
  Das Intervall wird dadurch nicht um die Lesezeit länger. Kommt der Auftrag um ganze Intervalle zu spät, werden diese Rasterpunkte ausgelassen und es beginnt ein neuer Segment-Header.
  Läuft der Logger nicht, ist die Maske 0 oder das Intervall 0, plant er sich nicht neu.
- **Handy verbunden.** Dann tut der Auftrag nichts, weil die Sensoren der laufenden Messung gehören. Es entstehen Lücken im Log, der Takt läuft aber weiter. Dauerte die Verbindung länger als ein Intervall, steht der nächste Datensatz hinter einem neuen Header.
- **Sensoren lesen.** `phyfob_sensor_read_all()` in [sensor_common.c](../../app/src/sensors/sensor_common.c) bittet die Sensor-Work-Queue, jeden ausgewählten Sensor einmal zu lesen, und wartet darauf.
  Zuordnung: STCC4 liefert CO₂, HDC1080 Temperatur und Luftfeuchtigkeit, BMP581 den Druck. Die Temperatur des BMP581 und der LSM6DSR werden nicht geloggt. Die Sensoren werden in alphabetischer Reihenfolge
  ihrer Namen gelesen, damit der HDC1080 vor dem STCC4 kommt, der Temperatur und Luftfeuchtigkeit zur Korrektur seines CO₂-Werts nutzt (so steht es im Kommentar). Ist ein Sensor nicht bereit oder schlägt sein Lesen fehl, bleibt sein Wert `NAN`.
  Antwortet die Sensor-Work-Queue nicht innerhalb von `CONFIG_PHYFOB_SENSOR_READ_TIMEOUT_S` (Standard 10 s), gibt es für diesen Takt keinen Datensatz.
- **Schreiben.** `datalog_record_encode()` baut den 10-Byte-Datensatz, `log_append()` schreibt ihn und stellt bei Bedarf einen Segment-Header davor. Auch ein Datensatz ohne einen einzigen gültigen Wert (Maske 0) wird geschrieben.

### Einstellungen der Kconfig

| Option | Standard | Bedeutung |
|--------|----------|-----------|
| `PHYFOB_DATALOG_INIT_PRIORITY` | 60 | Start nach den Settings und nach der Sensor-Work-Queue |
| `PHYFOB_DATALOG_STACK_SIZE` | 2048 | Stapelspeicher der Datalog-Work-Queue in Byte |
| `PHYFOB_DATALOG_PRIORITY` | 10 | Thread-Priorität. Laut Kommentar weniger dringend als die Sensor-Work-Queue, damit ein Auslesen die Live-Daten nicht verzögert. |
| `PHYFOB_DATALOG_TEST_FILL` | aus | Testbefehl `0x7E` |
| `PHYFOB_DATALOG_LOG_LEVEL` | (aus der Vorlage für Log-Einstellungen) | Detailgrad der Logmeldungen |
| `PHYFOB_MOTIONLOG` | an (wenn der LSM6DSR-Treiber gebaut wird) | Betriebsart Bewegung |
| `PHYFOB_MOTIONLOG_AUTOSTOP_MIN` | 30 | Eine Bewegungsaufnahme endet spätestens nach so vielen Minuten |
| `PHYFOB_MOTIONLOG_WATERMARK` | 128 | FIFO-Wörter, bei denen der LSM6DSR den Interrupt auslöst (64 Messzeitpunkte mit beiden Sensoren) |
| `PHYFOB_MOTIONLOG_BLOCKS` | 4 | Plätze der Warteschlange `motion_q` |
| `PHYFOB_MOTIONLOG_BLOCK_SIZE` | 252 | Byte Messwerte je Block (21 Messzeitpunkte mit beiden Sensoren, 42 mit einem) |

## Auslesen

Der Befehl „dump“ startet `envlog_dump()` auf der Datalog-Work-Queue. Das Auslesen **läuft nur, solange eine Messung läuft**, das heißt, nachdem das Handy `0x01` auf die Run-Control-Characteristic `cddf0004` geschrieben hat
(Kanal `run_ctrl_chan`). Ohne laufende Messung, bei Maske 0 oder ohne geöffneten Flash kehrt `envlog_dump()` ohne Meldung an das Handy zurück.
Der Beginn der Messung ist der Nullpunkt der Zeit im ausgelesenen Format. Das Format auf dem Draht ist gegenüber Format 1 unverändert.

- **Reihenfolge.** Vom ältesten zum neuesten Datensatz.
- **Zeit.** Die Zeit eines Datensatzes im Paket sind Sekunden relativ zum Beginn der Messung. Datensätze von vor der Messung sind negativ. Wie die Zeit entsteht, hängt davon ab, aus welcher Sitzung der Datensatz stammt (nächster Abschnitt).
- **Alter.** Bei einem Alter ungleich 0 werden nur Datensätze gesendet, deren Zeit nicht älter ist als „jetzt minus Alter in Minuten mal 60“. „Jetzt“ ist die aktuelle Logger-Zeit, die Zeit der Datensätze ist die oben beschriebene.
  Das Alter bezieht sich also auch auf die verschobenen Zeiten früherer Sitzungen. Ist das Alter größer als die Logger-Zeit, gilt alles.
- **Pakete.** Die Notifications sind höchstens 244 Byte (und nicht größer als die Verbindung erlaubt). Ein Paket wird gesendet, wenn der nächste Datensatz mit seiner Höchstgröße von 20 Byte nicht mehr hineinpasst,
  die Pakete sind deshalb unter Umständen etwas kürzer als möglich. Ist die erlaubte Nutzlast kleiner als 20 Byte, wird nicht gesendet.
- **Takt (Flusskontrolle).** Jedes Paket geht über `ble_gatt_notify()` mit 5 s Wartezeit (siehe [Bluetooth, Flusskontrolle](ble.md#flusskontrolle)). Dem Bluetooth-Stack werden gleichzeitig höchstens so viele Notifications übergeben, wie die Option
  `PHYFOB_BLE_TX_IN_FLIGHT` erlaubt (Standard 8). Ein Platz wird erst frei, wenn der Stack das Paket als gesendet meldet. Das Auslesen läuft also im Tempo der Verbindung.
  Ist in 5 s kein Platz frei, bricht das Auslesen ab (und der Zähler der verworfenen Notifications in `cddf1021` steigt um eins).
- **Verbindung bricht ab oder Messung endet.** Nach jedem Datensatz prüft der Code, ob die Verbindung noch besteht und die Messung noch läuft. Sonst endet die Schleife. Fehlt die Verbindung, scheitert auch der Versuch, das letzte Paket zu senden
  (`-ENOTCONN`), und das Auslesen gilt als abgebrochen. Der Code merkt sich nicht, was schon gesendet wurde. Ein neuer „dump“ beginnt wieder beim Ältesten. Das Log selbst wird durch ein Auslesen nie verändert.
- **Ende.** Der Code sendet keine Abschlussmarke. Das Handy erkennt das Ende nur daran, dass keine Daten mehr kommen. Im Log der Firmware steht am Schluss die Zahl der gesendeten Datensätze und die Dauer in Millisekunden.
- **Keine Trennmarke zwischen Sitzungen.** Zwischen zwei Sitzungen steht kein Trenndatensatz, und die Zahl der Datensätze ohne Datum ist nirgends abrufbar. Beides war im Konzept angedacht und ist nicht gebaut (offen).

### Wo die Datensätze auf der Zeitachse liegen

Die Zeit eines Datensatzes wird beim Auslesen zusammengesetzt: Logger-Zeit aus dem Header (`clock + n * interval`), dazu je nach Fall eine Verschiebung. Drei Fälle:

| Fall | Wo die Datensätze liegen |
|------|--------------------------|
| **Laufende Sitzung** (seit dem letzten Neustart) | Genau, nach der Betriebszeit. Das gilt auch für Datensätze, die vor dem Bekanntwerden der Echtzeit aufgenommen wurden. |
| **Frühere Sitzung, die die Echtzeit kannte**, ausgelesen in einer Sitzung, die sie auch kennt | An ihrem wirklichen Abstand: Die Zeit ohne Strom zwischen den Sitzungen ist als Lücke sichtbar. |
| **Frühere Sitzung, die nie eine Zeit bekam**, oder ein Lesegerät, das keine Zeit schickt (Ereignis mit einem Byte) | Direkt vor der Sitzung, die auf sie folgt, ohne Lücke (die wirkliche Pause ist unbekannt). Schickt das Lesegerät keine Zeit, folgen alle früheren Sitzungen lückenlos aufeinander, wie in Format 1. |

Technisch bekommt eine Sitzung ohne Zeit die Verschiebung der nächsten Sitzung, die eine Zeit kennt (`look_ahead()` in `envlog.c`). Gibt es keine, bleibt sie dort, wo die Logger-Zeit sie hinlegt.
Das „Alter“ des Befehls „dump“ bezieht sich auf diese zusammengesetzten Zeiten.

## Bewegungs-Logger

Gebaut nach dem Vorbild von Firmware 1.2.0 (Branch `main`), mit demselben Protokoll und demselben Sektorformat.
Anders aufgeteilt: Die Hardware des LSM6DSR (FIFO, Interrupt, Zeitbasis) gehört allein dem Sensortreiber, der Logger kennt nur Blöcke von Messwerten.

!!! warning "Noch auf keinem Board gelaufen"
    Gebaut ohne Warnungen; die Unit-Tests (`motionlog_record`, `motionlog_sm`, `lsm6dsr_fifo`) lassen sich bauen, sind aber noch nicht gelaufen.
    Der BLE-Test `tests/ble/test_motionlog.py` ist portiert, aber noch nicht gelaufen. Ebenfalls nicht gemessen: wie lange das Löschen eines Sektors dauert. Davon hängt ab, ob der FIFO
    bei 208 Hz mit beiden Sensoren je überläuft (er reicht für etwa 1,2 s).

### Ablauf

1. Ein Handy schreibt `0x05` (Sensoren, Startverzögerung, Rate, Messbereiche). Kommt der Logger aus der Betriebsart Umwelt, wird das Log gelöscht.
   Andere Sensoren, Rate oder Messbereiche als bei der Aufnahme davor löschen es **nicht** (anders als in 1.2.0): Jeder Sektor sagt selbst, wie seine Werte entstanden sind.
2. Beim Trennen beginnt die Startverzögerung, danach die Aufnahme: Der Logger schickt auf `motion_ctrl_chan` einen Start an den LSM6DSR.
3. Der LSM6DSR schreibt seine Messwerte in den FIFO. Bei jedem Watermark-Interrupt liest die Sensor-Work-Queue ihn aus, setzt die Wörter zu
   Messzeitpunkten zusammen ([lsm6dsr_fifo.c](../../app/src/sensors/lsm6dsr/lsm6dsr_fifo.c)) und legt Blöcke in die Warteschlange `motion_q`.
   Ein Block trägt die Zeit seines ersten Werts und die Periode.
4. Die Datalog-Work-Queue wartet mit `k_work_poll` auf die Warteschlange und schreibt die Blöcke in Sektoren.
5. Die Aufnahme endet, wenn sich ein Handy verbindet, nach `PHYFOB_MOTIONLOG_AUTOSTOP_MIN` Minuten, mit `0x00` oder einem Neustart.
   Der LSM6DSR liest dann den Rest des FIFO und schickt einen letzten Block mit dem Merker „Ende“; erst dann schließt der Logger den Sektor.
   Kommt dieser Block nicht innerhalb von 5 s, schließt er ihn trotzdem.
6. Jede Aufnahme braucht einen neuen Startbefehl. Nach einem Neustart läuft keine weiter.

Konfiguriert phyphox in der nächsten Verbindung den LSM6DSR für eine Live-Messung, beendet der Treiber die Aufnahme vorher selbst (mit Ende-Block).

### Zustandsautomat

[motionlog_sm.c](../../app/src/datalog/motionlog_sm.c) entscheidet nur, die Aktionen (Startverzögerung, Aufnahme starten und beenden) stehen in `motionlog.c`.
Ein Unit-Test ersetzt sie durch Attrappen (`tests/unit/motionlog_sm`).

| Zustand | Ereignis | Nächster Zustand |
|---------|----------|------------------|
| Leerlauf | `0x05` | vorbereitet (verbunden) |
| vorbereitet | Trennen | Startverzögerung |
| vorbereitet | `0x00` | Leerlauf |
| Startverzögerung | abgelaufen | nimmt auf |
| Startverzögerung | Verbinden | vorbereitet (noch nichts aufgenommen) |
| Startverzögerung | `0x00` | Leerlauf |
| nimmt auf | Verbinden, Auto-Stopp, `0x00`, Sensor beendet | Leerlauf |

Die Verbindungsereignisse kommen über eine eigene kleine Warteschlange in derselben Reihenfolge an, in der sie geschehen sind, damit eine kurze Verbindung nicht verloren geht.
Der Kanal `conn_state_chan` meldet auch geänderte Verbindungsparameter; gezählt werden nur Wechsel zwischen verbunden und getrennt.

### Zeitbasis

Die Rate des LSM6DSR weicht bis zu etwa 8 % von der Nennrate ab (A14: 218 Hz bei „208 Hz“). Der Treiber misst deshalb die Periode:
Zum Zeitpunkt jedes Watermark-Interrupts weiß er, wie viele Wörter bis dahin im FIFO angekommen sind. Aus dem ersten und dem neuesten Interrupt ergibt sich die Periode,
gültig ab 64 Messzeitpunkten Abstand. Ein Interrupt, der während des Auslesens kommt, gibt keinen Zeitpunkt (der Füllstand hat sich dabei verändert).
Bis zur ersten Messung gilt die Nennrate, korrigiert um den Abgleichwert des Chips (`freq_fine`).

Der Header eines Sektors wird erst geschrieben, wenn die Periode gemessen ist. Die Messwerte kommen schon vorher in den Sektor, die Header-Bytes bleiben so lange gelöscht.
So springt die Zeit am Ende des ersten Sektors nicht zurück. Jeder Sektor ist ein neuer Bezugspunkt, Fehler der Periode summieren sich nicht.

Nach dem Einschalten verwirft der Treiber die ersten Messzeitpunkte (`PHYFOB_LSM6DSR_SETTLE_SAMPLES`, mit Drehrate mindestens die ersten
`PHYFOB_LSM6DSR_GYRO_SETTLE_MS` = 80 ms, das Gyroskop schwingt etwa 40 ms ein). Das gilt jetzt auch für Live-Messungen.

### Rückstau und Lücken

Ist die Warteschlange voll (der Flash löscht gerade einen Sektor), liest der Treiber den FIFO nicht weiter und versucht es nach 20 ms wieder.
Die Werte warten im FIFO (512 Wörter, bei 208 Hz mit beiden Sensoren etwa 1,2 s). Läuft der FIFO doch über, wirft der Treiber seinen Inhalt weg,
startet ihn neu und markiert den nächsten Block als Lücke. Der Logger beginnt dann einen neuen Sektor mit dem Merker `GAP`. Die gemessene Periode bleibt erhalten.

### Format im Flash

Aus [motionlog_record.h](../../app/src/datalog/motionlog_record.h), dasselbe Format wie in Firmware 1.2.0 (Kennung „PIMU“, Version 1).
Ein Sektor hat einen Header von 48 Byte, danach rohe int16-Werte (Beschleunigung x, y, z vor Drehrate x, y, z).

| Header | Offset | Typ | Bedeutung |
|--------|--------|-----|-----------|
| marker | 0 | u32 | „PIMU“ |
| version | 4 | u8 | 1 |
| sensors, odr | 5, 6 | u8 | Sensoren, Ratencode |
| ranges | 7 | u8 | Messbereiche Beschleunigung und Drehrate |
| seq | 8 | u32 | Sequenznummer, wie bei den Umwelt-Sektoren |
| session, rec | 12, 14 | u16 | Sitzung, Nummer der Aufnahme |
| clock_s, clock_frac | 16, 20 | u32, u16 | Logger-Zeit des ersten Werts, Bruchteil in 1/65536 s |
| flags | 22 | u8 | `FIRST` (erster Sektor einer Aufnahme), `GAP` (Werte davor fehlen) |
| freq_fine | 23 | i8 | Abgleichwert des Chips |
| period_ns | 24 | u32 | Periode |
| crc32 | 28 | u32 | über die Bytes 0 bis 27 |
| count | 32 | u16 + crc8 | Zahl der Werte, geschrieben beim Schließen |
| utc | 36 | u32 + crc8 | Unix-Zeit des ersten Werts, geschrieben, sobald die Zeit bekannt ist |

`count` und `utc` werden später in gelöschte Bytes programmiert. Fehlt `count` (Neustart während einer Aufnahme), zählt `motion_count()` die Werte bis zum ersten gelöschten.
Ein Ring enthält entweder nur Umwelt- oder nur Bewegungssektoren, sieht man vom Header ab, den `ring_clear()` schreibt.

**Kapazität.** (4096 − 48) / 12 = 337 Messzeitpunkte je Sektor mit beiden Sensoren, 674 mit einem. Mal 390 Sektoren: **131 430** beziehungsweise **262 860**,
bei 218 Hz mit beiden Sensoren etwa 10 Minuten. In Firmware 1.2.0 waren es 85 935 (255 Sektoren). Ist der Ring voll, wird wie bei Umwelt-Daten der älteste Sektor überschrieben,
der Zustand meldet dann Bit 0 in Byte 28.

### Auslesen einer Bewegungsaufnahme

`0x06` mit der Nummer der Aufnahme (0 die neueste) startet `motionlog_dump()`. Wie bei `0x02` nur, solange eine Messung läuft.
Je Messzeitpunkt ein Satz: float32 Zeit in s, dann die Werte in m/s² und °/s (28 Byte mit beiden Sensoren, 16 mit einem).
Die Zeit zählt ab dem ersten noch gespeicherten Wert der Aufnahme, nicht ab dem Start der Messung: Ein float32 bei −86 400 s (eine Aufnahme von gestern)
löst nur 8 ms auf, gröber als die 5 ms zwischen zwei Werten bei 200 Hz. Die Uhrzeit dieses ersten Werts steht im Zustand (Byte 20 bis 23).
Die Pakete teilen sich den Puffer mit dem Umwelt-Abruf (`dump_out_*()` in `datalog.c`).

## Messungen am Board

Alle Zahlen stammen von **einem Board (A50)**, mit einem **Debug-Build mit Testbefüllung** (`overlays/datalog_test.conf`, Befehl `0x7E`), am **11. November 2026**. Die Datensätze der Füllversuche sind künstlich, keine Sensorwerte.

| Versuch | Ergebnis |
|---------|----------|
| Drei Sitzungen (Skript, gefälschte Uhr: der letzten Sitzung wurde eine Zeit 3600 s in der Zukunft mitgeteilt) | Sitzung A (3 Datensätze vor, 3 nach dem Bekanntwerden der Zeit) kam 3602 s vor Sitzung B heraus. B (nie ein Handy gesehen, 9 Datensätze) lag direkt vor C (2 s Lücke = Neustart). C war exakt. |
| „dump“ mit maximalem Alter 1 min | Es kamen nur B und C zurück (38 von 52 Datensätzen). |
| Testbefüllung 3 × 65 535 Datensätze (der Ring läuft über), danach Neustart und Auslesen | 158 061 Datensätze kamen in 46,8 s zurück (3374 Datensätze/s). Alle Abstände waren 1 s, außer an den beiden Füllgrenzen und am Neustart. |
| Testbefüllung 1000 Datensätze | 1000 kamen zurück, alle 1 s auseinander. |
| Dauer der Testbefüllung | 65 535 Datensätze zu füllen dauerte etwa 57 s. Das schließt das Löschen von etwa 160 Sektoren ein. |

158 061 liegt unter dem Maximum von 158 340. Der Grund ist aus dem Code abgeleitet, nicht einzeln nachgeprüft: Beim Umlauf wurde der älteste Sektor gelöscht, und die Füllgrenzen
sowie der Neustart brauchten zusätzliche Header.
Die Dauer eines einzelnen Schreibzugriffs und eines einzelnen Sektor-Löschens ist nicht gemessen. Die Verbindungsparameter beim Auslesen sind in den Messdaten nicht festgehalten.

## Nicht getestet

- Die Zeit, die die **echte phyphox-App** (Android, iOS) schickt. Getestet wurde nur mit einem Skript.
- **Stromausfall während des Schreibens** (beschädigter Slot, beschädigter Header). Der Code behandelt beides, es wurde nie ausgelöst.
- **Mehr als drei Sitzungen**, Überlauf der Sequenznummer oder der Sitzungsnummer.
- Drift der Uhr (32-kHz-Quarz): nicht korrigiert, nicht gemessen.
- Alles Übrige auf dieser Seite (BTHome, Übernahme der v1-Einstellungen, Deep Power Down des Flash) beschreibt den Code. Dafür liegt hier keine Messung vor.

**Bewegungs-Logger, noch offen** (alles nur mit Board):

- **Löschzeit messen:** Dauer von Sektor-Löschen (4 KB) und Seiten-Programmieren des AT25FF161A, typisch und maximal, mit `k_cycle_get_32()` um
  `flash_area_erase()`/`flash_area_write()` in einem Testbuild. Davon hängen Watermark und Zahl der Blöcke ab und ob bei 208 Hz mit beiden Sensoren Lücken entstehen.
  Höhere Raten als 208 Hz erst danach erwägen.
- **Unit-Tests** `motionlog_record`, `motionlog_sm`, `lsm6dsr_fifo` am Board laufen lassen (`tests/unit/run_on_board.py`).
- **Ring-Test** mit Flash-Simulator (Scan nach Reset, Ring voll, `ring_clear()`, beschädigter Header, gemischte Sektorarten): nicht geschrieben.
- **BLE-Tests:** `test_motionlog.py` und `run_all.py --fast`; dazu Reset während einer Aufnahme, Auto-Stopp, Wechsel der Betriebsart,
  **Ringüberlauf** (mehr als 10 min bei 208 Hz), **Strom** während und nach einer Aufnahme, `Motion_Datalog.phyphox` in der App,
  alte Experimente gegenprüfen; `test_lsm6dsr.py` muss mit dem Einschwingen in Live-Messungen weiter bestehen.
- **Release:** `app/VERSION` prüfen, Build-Ordner löschen, komplett neu bauen, `version_MCUBOOT` im Manifest prüfen, CLAUDE.md nachziehen.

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
    Gemessen (A50, PPK2): Logger mit allen vier Sensoren alle 10 s, getrennt: 102 µA im Mittel, etwa 0,9 mC je
    Datensatz. Daraus gerechnet für das Standardintervall 300 s: etwa 16 µA ([Energie](../energie.md)). Ob der Flash
    zwischen den Datensätzen in den Deep Power Down geht, ist nicht einzeln geprüft; der Median von 7,3 µA in dieser
    Messung spricht dafür.

## Wo im Code?

- [app/src/datalog/](../../app/src/datalog/) – Modul
- [app/src/datalog/datalog.c](../../app/src/datalog/datalog.c) – Echtzeit (`sync_work_handler()`), `cmd_work_handler()`, `datalog_validate_cmd()`, `datalog_state_encode()`, `cfg_import_v1()`, `dump_out_*()`
- [app/src/datalog/ring.c](../../app/src/datalog/ring.c) – Ring (`ring_*`, `ring_scan()`, `motion_count()`), Logger-Zeit (`logger_now()`)
- [app/src/datalog/envlog.c](../../app/src/datalog/envlog.c) – `segment_begin()`, `log_append()`, `ring_clear()`, `tick_work_handler()`, `envlog_dump()`
- [app/src/datalog/motionlog.c](../../app/src/datalog/motionlog.c) – `block_in()`, `open_sector()`, `write_header()`, `motionlog_summary_update()`, `motionlog_dump()`
- [app/src/sensors/lsm6dsr/lsm6dsr.c](../../app/src/sensors/lsm6dsr/lsm6dsr.c) – `log_begin()`, `log_drain()`, `log_finish()` (FIFO-Seite der Bewegungsaufnahme)
- [app/src/ble/gatt.c](../../app/src/ble/gatt.c) – `datalog_cfg_read()`, `datalog_cfg_write()`, `ble_gatt_notify()` und `run_ctrl_write()` (veröffentlicht die Echtzeit auf `time_sync_chan`)
- [app/src/ble/bthome.c](../../app/src/ble/bthome.c) – BTHome-Nutzlast
- [app/src/app/app_sm.c](../../app/src/app/app_sm.c) – BTHome-Burst im Zustandsautomaten
- [app/src/app/app_settings.c](../../app/src/app/app_settings.c) – Settings laden
- [app/src/sensors/sensor_common.c](../../app/src/sensors/sensor_common.c) – `phyfob_sensor_read_all()`
- [boards/phyphox/phyfob/phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) – Flash-Partitionen (`datalog_partition`, `storage_partition`)
- [phyfob-interface.yaml](../../phyfob-interface.yaml) – Abschnitt `control.datalog`
