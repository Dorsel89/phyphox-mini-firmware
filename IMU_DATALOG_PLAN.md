# Plan: Beschleunigung und Drehrate im Datenlogger

Stand: 14.12.2026, Firmware 1.1.4 (`main`). Ziel ist Version **1.2.0**.

## Stand der Umsetzung (14.12.2026)

Umgesetzt und auf A14 getestet (Build `build_3v3_lsmfix`, VERSION noch 1.1.4):
- Schritt 0, 2–8 in der Firmware: `datalog.c` neu (Ring im Format 2, Bewegungssektoren, Logger-Uhr,
  Session, UTC aus dem 17-Byte-Event, MIMU-Datensatz, Befehle `0x05`/`0x06`, 33-Byte-Zustand),
  `datalog_record.c/h`, `motionlog_record.c/h`, FIFO-Modus in `lsm6dsr.c` (Mutex, `lsm_log_*`),
  Kconfig `PHYFOB_MOTIONLOG_AUTOSTOP_MIN`. RAM 82 %, Flash 201 KB.
- Getestet: Aufnahme 208 Hz beide Sensoren (Anzahl, Zeitachse, |a|, Drehrate, UTC), Aufnahme über
  Reset hinweg erhalten, Reset während der Aufnahme (Ende „Reset“, keine Fortsetzung), Auto-Stopp
  (Testbuild 1 min) mit Startverzögerung, Wechsel Bewegung ↔ Umwelt, `test_datalog.py` 14/14,
  `tests/test_motionlog.py` 22/22.
- `phyfob-interface.yaml` (firmware_version 1.2.0), `tests/minitest/spec.py`, `run_all.py`.
- `Motion_Datalog.phyphox` (Entwurf, noch nicht in der App getestet).

Befunde:
- Die realen Raten sind keine Zweierpotenz-Teiler: A14 208 Hz → 217,95 Hz, 104 Hz → 112,5 Hz.
  `INTERNAL_FREQ_FINE` taugt nur als Startwert. Der Kopf des ersten Sektors wird deshalb erst
  geschrieben, wenn die Periode gemessen ist (sonst −149 ms Zeitsprung an der Sektorgrenze).
- Das Gyroskop liefert nach dem Einschalten ~40 ms lang Unsinn (bis 270 °/s in Ruhe). Der Logger
  verwirft bei Drehrate die ersten 80 ms. **Der Live-Modus verwirft nur 2 Werte – dort tritt das
  Gleiche auf** (offen).
- Windows hält die Verbindung nach dem Trennen noch ~2–3 s; so lange beginnt die Aufnahme später.

Offen: Experiment in der App prüfen, Ringüberlauf-Test (> 6,5 min), Strommessung, FOTA-Probe,
README/CLAUDE.md, VERSION 1.2.0 + Neubau, Schritt 10.

## Ziel

Der Datenlogger des phyphox:mini bekommt eine zweite Betriebsart:

| Betriebsart | zeichnet auf | typisch |
|---|---|---|
| **Umwelt** (wie bisher) | CO₂, Temperatur, Luftfeuchte, Luftdruck | alle 1 s … 300 s |
| **Bewegung** (neu) | Beschleunigung und/oder Drehrate (LSM6DSR) | 12,5 … 208 Hz |

Es läuft immer **nur eine** Betriebsart. Beide nutzen denselben Speicher als **Ringpuffer**: Ist er voll,
werden die ältesten Werte überschrieben. Ein Wechsel der Betriebsart löscht den Speicher (so wie heute
eine geänderte Sensorauswahl). Über die UTC-Zeit, die phyphox bei jedem Event mitschickt, werden die
Werte einer Uhrzeit zugeordnet, wie im `rework`-Branch.

Ablauf im Unterricht (Bewegung):
1. Im Experiment Sensoren, Rate und Messbereich wählen und bei bestehender Verbindung „Starten“
   tippen. **Nur so beginnt eine Aufnahme** – kein Start durch Bewegung oder Zeitplan.
2. Verbindung trennen. Ab dann (optional nach einer Wartezeit) zeichnet das Board auf.
3. Die Aufnahme endet, wenn sich wieder ein Handy verbindet oder spätestens **30 min** nach ihrem
   Beginn (Auto-Stopp). Die Daten bleiben in beiden Fällen erhalten.
4. Neu verbinden, auslesen, auswerten. Für die nächste Aufnahme wieder „Starten“.

## Rahmenbedingungen

### Alles muss per FOTA übertragbar sein

Per FOTA wird nur die App ersetzt. MCUboot bleibt, und mit ihm die Lage des Update-Slots.

| Bereich | Lage | per FOTA änderbar? |
|---|---|---|
| MCUboot (intern) | `0x0–0xC000` | nein |
| App-Slot (intern) | `0xC000–0x80000` (464 KB) | Inhalt ja, Lage/Größe nein |
| Datalog (extern) | `0x000000–0x100000` (1 MB) | Inhalt ja |
| Update-Slot (extern) | `0x100000–0x174000` | nein, MCUboot kennt die Adresse fest |
| ungenutzt (extern) | `0x174000–0x200000` (560 KB) | siehe Schritt 10 |

Daraus folgt:
- **`pm_static.yml` bleibt unverändert.** Verschiebt sich der Update-Slot, finden die ausgelieferten
  Bootloader ihn nicht mehr. Deshalb fassen wir die Partitionstabelle gar nicht an.
- Der Ring liegt im vorhandenen Datalog-Bereich. Dessen letzter Sektor bleibt der
  Konfigurationsspeicher (`cfg_base`); für Messdaten bleiben 255 Sektoren à 4 KB.
- Das App-Image muss in den Slot passen: heute 191 KB von 464 KB, genug Reserve.
- **Die gespeicherten Logger-Einstellungen (Format Version 1) bleiben gültig.** Neue Einstellungen
  kommen als zusätzlicher Datensatz mit eigener Kennung in denselben Sektor (Schritt 3). Ein per FOTA
  aktualisiertes Board loggt danach weiter wie vorher (Betriebsart Umwelt); eine ältere Firmware
  überspringt den neuen Datensatz als „ungültig“, ein Downgrade bleibt also möglich.
- Nach dem Update steht im Ring noch das alte 32-Byte-Format. Die neue Firmware erkennt es am
  fehlenden Kopf und löscht es einmalig (das tut 1.1.4 bei jedem Booten ohnehin).
- Ein Board, dessen Bootloader älter als Commit 7cad835 ist, braucht ohnehin einmal das Kabel
  (siehe Memory „FOTA how-to“). Daran ändert dieser Plan nichts.
- Während eines FOTA-Uploads schreibt MCUmgr in den Update-Slot. Der Logger läuft nur ohne Verbindung,
  der Upload nur mit – das schließt sich aus. Trotzdem prüft der Logger jede Schreib- und
  Löschadresse gegen die Grenzen des Rings.

### RAM

Die App belegt 63 850 von 65 536 Byte (97,4 %). Das alte RAM-Log des BMP (`LOG.data`,
176 × 70 = 12 320 Byte) wird nicht mehr gebraucht und fällt weg (Schritt 0). Danach ist genug Platz
für die Puffer des Loggers (unter 1 KB).

### Zeit: Logger-Uhr, Intervall und UTC (wie im `rework`-Branch)

Vorbild sind `app/src/datalog/datalog_record.h` („format 2“) und `datalog.c` im `rework`-Branch:
- **Datensätze tragen keine Zeit.** Ein Segment-Kopf sagt, wann der erste Wert dahinter aufgenommen
  wurde (`clock`) und wie weit die Werte auseinanderliegen (`interval`). Wert n stammt von
  `clock + n · interval`.
- **Logger-Uhr:** läuft mit der Uptime und setzt nach einem Reset dort fort, wo der zuletzt
  gespeicherte Wert aufhört. Der Ring wird beim Booten nicht mehr gelöscht.
- **Session:** zählt die Stromzyklen. Innerhalb einer Session ist die Logger-Uhr exakt; wie lange das
  Board ohne Strom war, weiß es nicht.
- **UTC:** phyphox schreibt bei jedem Event auf `cddf0004` 17 Byte: Typ, Experimentzeit und
  Systemzeit (Unix-Zeit), beide int64 in ms, big endian. Die erste Zeit einer Session wird gespeichert
  und datiert alle Werte dieser Session, auch die davor. Eine Session ohne Kontakt zu einem Handy wird
  direkt vor die nächste datierte gelegt (`look_ahead()` / `utc_shift()` im `rework`).
  Auslesen und Plausibilitätsprüfung (nur 2020–2100) wie `app_time_utc_from_event()` in `app_time.c`.
- **Löschen** wie `ring_clear()` im `rework`: Es wird nur ein Sektor gelöscht, die Sequenznummer springt
  um die Ringgröße. Alle älteren Sektoren passen dann nicht mehr in die Folge und gelten als leer. Ein
  Wechsel der Betriebsart ist dadurch in Sekundenbruchteilen erledigt.

Für die Betriebsart Bewegung muss das Verfahren angepasst werden:
- Das Intervall liegt im Millisekundenbereich und **weicht von der Nennrate ab** (A14: Faktor 1,083
  bei Stufe 208 Hz). Der Kopf speichert deshalb die **gemessene** Periode in ns. Gemessen wird sie aus
  Interrupt-Zeit und FIFO-Füllstand. Gegenprobe ist das Register `INTERNAL_FREQ_FINE` (0x63), das die
  Abweichung des Sensortakts angibt (Formel im Datenblatt prüfen).
- Jeder Sektor beginnt mit einem neuen Kopf mit der Zeit seines ersten Werts. Bei 200 Hz und beiden
  Sensoren ist das etwa alle 1,7 s ein neuer Bezugspunkt. Fehler der Periode summieren sich also nicht.
- Rohwerte (int16) können jedes Bitmuster haben, auch das eines Kopfes oder eines gelöschten
  Bereichs. Köpfe stehen in Bewegungs-Sektoren deshalb **nur am Sektoranfang** (in Umwelt-Sektoren wie
  im `rework` auch mitten im Sektor). Ändert sich etwas (FIFO-Überlauf, neue Aufnahme), beginnt ein
  neuer Sektor.
- `count` und `utc` des Kopfes bleiben beim Anlegen gelöscht (`0xFF…`) und werden später
  **nachprogrammiert** (NOR-Flash erlaubt das einmal): `count` beim Schließen des Sektors, `utc`, sobald
  sich ein Handy verbindet. Eine Bewegungsaufnahme läuft nur ohne Verbindung, die Uhrzeit kommt also
  immer erst danach. So kostet die Datierung keinen zusätzlichen Sektor.

## Speicherformate

Jeder Sektor beginnt mit einem Kopf. Dessen Kennung sagt, welches Format folgt. Weil ein Wechsel der
Betriebsart den Ring löscht, stehen nie beide Formate gleichzeitig darin.

### Betriebsart Umwelt

Format 2 aus dem `rework` unverändert übernehmen: 10-Byte-Slots, 409 je Sektor, Segment-Kopf =
3 Slots, also **406 Datensätze je Sektor** (heute 128).

| Datensatz (1 Slot) | Segment-Kopf (3 Slots) |
|---|---|
| 0 Druck u24 (0,1 Pa) | 0 Marker u24 `0xFFFFFE` |
| 3 CO₂ u16 (ppm) | 3 Version u8 = 2 |
| 5 Temperatur i16 (0,01 °C) | 4 seq u32 |
| 7 Feuchte u16 (0,01 %rF) | 8 Session u16 |
| 9 crc8 | 10 Intervall u16 (s) |
| | 12 Maske u8 · 13 Flags u8 (bit 0 UTC gültig) |
| | 14 clock u32 (s) · 18 utc u32 (s) · 22 `0xFF` × 4 · 26 crc32 |

### Betriebsart Bewegung

Sektor (4096 Byte) = Kopf (48 Byte) + Werte (4048 Byte).

| Byte | Feld | Inhalt |
|---|---|---|
| 0 | marker u32 | `0x554D4950` („PIMU“) |
| 4 | version u8 | 1 |
| 5 | sensors u8 | bit 0 Beschleunigung, bit 1 Drehrate |
| 6 | odr u8 | Ratencode wie Byte 1 von `cddf1002` |
| 7 | ranges u8 | Bits 0–3 Code Beschleunigung, Bits 4–7 Code Drehrate |
| 8 | seq u32 | Sequenznummer des Sektors |
| 12 | session u16 | Stromzyklus |
| 14 | rec u16 | Nummer der Aufnahme (eine Aufnahme = ein Start-Befehl, endet beim Verbinden, Auto-Stopp oder Reset) |
| 16 | clock_s u32 | Logger-Uhr des ersten Werts, ganze Sekunden |
| 20 | clock_frac u16 | Bruchteil der Sekunde in 1/65536 s |
| 22 | flags u8 | bit 0 erster Sektor der Aufnahme, bit 1 Lücke davor (FIFO-Überlauf) |
| 23 | freq_fine i8 | Rohwert `INTERNAL_FREQ_FINE` |
| 24 | period_ns u32 | gemessene Abtastperiode |
| 28 | crc32 | über Byte 0–27 |
| 32 | count u16 + crc8 | Anzahl Werte, nachprogrammiert beim Schließen |
| 35 | – | `0xFF` |
| 36 | utc u32 + crc8 | Unix-Zeit zu `clock_s`, nachprogrammiert sobald bekannt |
| 41 | – | `0xFF` × 7 |

**Werte:** je Abtastung 6 Byte je Sensor (x, y, z als int16 roh), Beschleunigung vor Drehrate. Beide
Sensoren: 12 Byte, 337 Abtastungen je Sektor. Ein Sensor: 6 Byte, 674 je Sektor.

Ein Sektor ohne `count` (Stromausfall mitten in der Aufnahme) wird beim Lesen von hinten nach Blöcken
durchsucht, die komplett `0xFF` sind. Dass echte Werte genau so aussehen (alle Achsen exakt −1), ist
vernachlässigbar unwahrscheinlich.

## Kapazität

**Bewegung** (255 Sektoren; Stufe 208 Hz läuft real mit ~225 Hz, gemessen an A14):

| Aufzeichnung | Abtastungen | 200 Hz | real ~225 Hz |
|---|---|---|---|
| Beschleunigung + Drehrate | 85 935 | 7 min 10 s | 6 min 22 s |
| nur Beschleunigung oder nur Drehrate | 171 870 | 14 min 19 s | 12 min 44 s |

Beide Sensoren bei niedrigeren Raten (Nennrate; real 6–8 % kürzer): 104 Hz 13,8 min · 52 Hz 27,5 min ·
26 Hz 55 min · 12,5 Hz 1,9 h.

**Umwelt** (255 Sektoren à 406 = 103 530 Datensätze, heute 32 640):

| Intervall | neu | heute |
|---|---|---|
| 1 s | 28,8 h | 9,1 h |
| 10 s | 12 Tage | 3,8 Tage |
| 60 s | 72 Tage | 22,7 Tage |
| 300 s | 359 Tage | 113 Tage |

**Auslesen:** Eine volle Bewegungsaufnahme (85 935 Abtastungen × 28 Byte) sind ≈ 2,4 MB, bei
~80 KB/s etwa 30 s.

**Batterie:** Der LSM braucht mit beiden Sensoren im High-Performance-Modus etwa 1 mA (Datenblatt-Wert,
in Schritt 9 messen). Eine CR2032 (~220 mAh) würde damit gut eine Woche Daueraufnahme durchhalten.
Der Auto-Stopp nach 30 min begrenzt eine vergessene Aufnahme auf etwa 0,5 mAh. Bei 200 Hz und beiden
Sensoren behält der Ring davon die letzten ~7 min.

## Schritte

### Schritt 0: Aufräumen und RAM freimachen
- [ ] Altes BMP-RAM-Log entfernen: `DATALOGGING LOG` in `ble.c`, `LOG.data` / `LOG_MULTIPLIER` in
      `sensors.h`, `start_logging()`, `bmp_data.logging`, der Zweig `config[0]==4` in
      `submit_config_bmp()`, `memset(LOG.data…)` in `init_ble()`.
- [ ] Im Interface-YAML und im README den BMP-Modus 4 als entfernt kennzeichnen.
- [ ] RAM-Belegung nach dem Build notieren (Ziel: deutlich unter 90 %).

### Schritt 1: Hardware erproben
Ein kurzer Testbuild, nicht für das Release. RTT-Ausgabe nur über `tools/rtt_log.py`
(siehe Memory zum J-Link).
- [ ] LSM-FIFO im Continuous-Modus, Beschleunigung und Drehrate bei 208 Hz, Watermark-Interrupt auf
      INT1. Prüfen: tatsächliche FIFO-Größe (Datenblatt: bis 9 KB), Reihenfolge der Tags, Überlauf-Flag
      `FIFO_STATUS2`, Abstand der Watermark-Interrupts.
- [ ] `INTERNAL_FREQ_FINE` auslesen und mit der aus Zeitstempeln gemessenen Rate vergleichen.
- [ ] AT25FF161A: Dauer von Sektor-Löschen und Seiten-Programmieren messen, typisch und maximal. Der
      FIFO muss das Löschen überbrücken.
- [ ] Nachprogrammieren eines Feldes im Kopf ausprobieren (gelöschte Bytes einmal beschreiben,
      Nachbarbytes unverändert).

### Schritt 2: Logger-Uhr, Session und UTC
- [ ] Event-Characteristic: Die 17 Byte passen in `config_data[20]`. Systemzeit aus Byte 9–16 lesen
      (int64 ms, big endian), Prüfung wie `app_time_utc_from_event()` im `rework`.
- [ ] Logger-Uhr (`logger_time_at()`) und Session-Zähler aus dem `rework` übernehmen. Nach dem Booten
      setzt die Uhr beim spätesten gespeicherten Wert fort.
- [ ] Erste UTC-Zeit einer Session merken (`utc.offset`) und datieren: in der Betriebsart Umwelt mit
      einem datierten Segment-Kopf (wie `sync_work_handler()`), in der Betriebsart Bewegung durch
      Nachprogrammieren von `utc` im letzten Sektor dieser Session.

### Schritt 3: Einstellungen
- [ ] Konfigurationssektor: Der bisherige Datensatz („MCFG“, Version 1, 16 Byte) bleibt
      unverändert und beschreibt weiter den Umwelt-Logger. Neu ist ein zweiter Datensatz „MIMU“
      (16 Byte): magic u32, version u8, Betriebsart u8, sensors u8, odr u8, ranges u8,
      Startverzögerung in s u16, reserviert u8, crc32. Die Einstellungen werden gespeichert, damit das
      Experiment sie nach einem Batteriewechsel anzeigen kann. **Ob eine Aufnahme vorbereitet ist oder
      läuft, wird nicht gespeichert:** Nach einem Reset beginnt keine Aufnahme von selbst, eine laufende
      endet (die Daten bis dahin bleiben).
- [ ] Laden: je Kennung der letzte gültige Datensatz. Fehlt „MIMU“ (FOTA von 1.1.4), gilt Betriebsart
      Umwelt – das Board verhält sich wie vorher.
- [ ] Immer nur eine Betriebsart ist aktiv: Ein Start in der einen stoppt die andere (`running` im
      MCFG-Datensatz passend speichern). Die Betriebsart Bewegung bleibt auch nach dem Auto-Stopp
      aktiv, bis jemand den Umwelt-Logger startet.
- [ ] Ist der Konfigurationssektor voll, beim Löschen **beide** Datensätze neu schreiben (heute wird nur
      der eine geschrieben, der gerade gespeichert wird).
- [ ] Jede Schreib- und Löschadresse des Rings gegen `ring_size` prüfen (`__ASSERT` plus
      Laufzeitprüfung), damit nie der Konfigurationssektor oder etwas dahinter getroffen wird.

### Schritt 4: Ring und Umwelt-Logger auf das `rework`-Format umstellen
- [ ] `datalog_record.c/h` (Format 2) übernehmen und an die Datenstrukturen von `main` anpassen.
- [ ] Ring-Scan, `segment_begin()`, `log_append()`, `ring_clear()`, Raster der Messzeitpunkte
      (`tick_work_handler()`) und Auslesen mit `look_ahead()` / `segment_shift()` übernehmen.
- [ ] Ring-Scan erkennt beide Kopf-Arten (Marker `0xFFFFFE` bzw. „PIMU“) und reicht den Sektor an den
      passenden Decoder weiter. Die Sequenznummer ist für beide Formate dieselbe Folge.
- [ ] Löschen beim Booten entfällt. Steht im Ring das alte 32-Byte-Format (kein gültiger Kopf), einmal
      löschen.
- [ ] **Ausleseformat unverändert** (int32 Zeit relativ zum Start der phyphox-Messung + float32 je
      Größe), damit `Datalog_Readout.phyphox` weiter funktioniert.
- [ ] BTHome-Veröffentlichung wie bisher beibehalten.

### Schritt 5: LSM-Treiber um einen FIFO-Modus erweitern
Aufbau wie seit 1.1.4: Was den Sensor anfasst, läuft in der System-Workqueue; andere Threads stellen
nur Aufträge ein.
- [ ] Zwei Betriebsarten des Treibers: `LIVE` (Data-ready wie bisher) und `LOG` (FIFO + Watermark).
      Beide nutzen INT1; es läuft immer nur eine, umgeschaltet über die Config-Workqueue.
- [ ] Beim Trennen: Ist eine Aufnahme vorbereitet (Start-Befehl in dieser Verbindung oder einer
      früheren, seitdem kein Reset), übernimmt der Logger den Sensor nach der Startverzögerung, statt
      ihn mit `lsm_request_off()` abzuschalten. Sonst bleibt der LSM aus.
- [ ] Beim Verbinden: FIFO leeren, aktuellen Sektor schließen, Aufnahme beenden (nicht nur pausieren),
      zurück in den Live-Modus. Beim nächsten Trennen wird nur aufgezeichnet, wenn vorher wieder
      gestartet wurde.
- [ ] Watermark so wählen, dass ein Abruf ~0,5 s Daten liefert; in Häppchen von ~250 Byte lesen (RAM).
- [ ] Die ersten 2 Werte nach dem Einschalten verwerfen (`LSM_DISCARD_AFTER_ENABLE`).
- [ ] FIFO-Überlauf erkennen: neuen Sektor mit Flag „Lücke“ beginnen.

### Schritt 6: Bewegung aufzeichnen
- [ ] Reine Funktionen für Kopf und Werte (`imulog_record.c`: encode/decode, CRC, Zeit von Wert n),
      getrennt vom Flash-Zugriff, damit sie sich auf dem PC testen lassen.
- [ ] Blöcke aus dem LSM-Treiber per `k_msgq` an die Datalog-Workqueue. Die schreibt seitenweise
      (256 Byte) und löscht den nächsten Sektor rechtzeitig. Ist der Ring voll, ist das der Sektor mit
      der niedrigsten Sequenznummer – die ältesten Werte werden überschrieben.
- [ ] Periode laufend messen (Ticks zwischen Watermark-Interrupts / Anzahl Werte, geglättet) und in
      jeden neuen Kopf schreiben. `clock` des Sektors = Interrupt-Zeit − (Füllstand − 1) × Periode,
      umgerechnet auf die Logger-Uhr.
- [ ] Auto-Stopp 30 min nach Beginn der Aufnahme (ab dem ersten gespeicherten Wert, also nach der
      Startverzögerung), fest als Kconfig-Wert `PHYFOB_MOTIONLOG_AUTOSTOP_MIN` (Standard 30). Danach:
      Sektor schließen, LSM in Power-down, Betriebsart Bewegung bleibt, Daten bleiben.

### Schritt 7: Protokoll auf `cddf1011`
Bestehende Befehle `0x00`–`0x04` bleiben bitgenau gleich, alte Experimente funktionieren weiter.
`0x01` (Start Umwelt) schaltet dabei in die Betriebsart Umwelt.

| Befehl | Byte 1 | Byte 2–3 | Byte 4 ff. |
|---|---|---|---|
| `0x05` Bewegung starten | Sensoren (bit 0 Beschl., bit 1 Drehrate) | Startverzögerung in s (u16) | 4 Rate · 5 Bereich Beschl. · 6 Bereich Drehrate |
| `0x06` Bewegung auslesen | – | Aufnahme (0 = neueste, 1 = davor, …) | – |

- [ ] Wechsel der Betriebsart (`0x01` während Bewegung, `0x05` während Umwelt) löscht den Ring.
      Gleiche Betriebsart mit anderen Einstellungen (Rate, Sensoren, Maske) ebenfalls, wie heute bei
      geänderter Maske.
- [ ] `0x05` wird nur über eine bestehende Verbindung angenommen (anders geht es ohnehin nicht) und
      bereitet genau eine Aufnahme vor. Sie beginnt beim nächsten Trennen.
- [ ] `0x00` (Stopp) stoppt die laufende Betriebsart, egal welche; eine vorbereitete Aufnahme wird
      verworfen.
- [ ] `0x02` liest nur in der Betriebsart Umwelt etwas aus. So deutet das alte `Datalog_Readout` nie
      Bewegungsdaten als Umweltwerte.
- [ ] Ungültige Eingaben ablehnen: unbekannte Codes, Sensoren = 0.
- [ ] Lesen von `cddf1011` liefert zusätzlich: Betriebsart, Zustand (bereit / vorbereitet / nimmt auf),
      wie die letzte Aufnahme endete (Verbinden / Auto-Stopp / Reset),
      Anzahl gespeicherter Werte, Anzahl Aufnahmen, und für die neueste Aufnahme Start als Unix-Zeit
      (0 = unbekannt), Dauer und ob ihr Anfang schon überschrieben ist.

### Schritt 8: Bewegung auslesen
- [ ] Ausleseformat je Abtastung, float32: `t, ax, ay, az, gx, gy, gz` (bzw. nur die aufgenommenen
      Sensoren), umgerechnet in m/s² und °/s, 8 Abtastungen je 244-Byte-Paket.
- [ ] **Zeitachse: Sekunden seit Beginn der gewählten Aufnahme.** Relativ zum Start der phyphox-Messung
      wie beim Umwelt-Logger ginge nicht: Liegt die Aufnahme einen Tag zurück, ist ein float32 bei
      −86 400 s nur noch auf 8 ms genau – gröber als die 5 ms Abtastabstand bei 200 Hz. Die Uhrzeit der
      Aufnahme steht im Zustand von `cddf1011` (Schritt 7).
- [ ] Ist der Anfang der Aufnahme schon überschrieben, beginnt t = 0 beim ältesten noch vorhandenen
      Wert.
- [ ] Lücken (FIFO-Überlauf) bleiben als Sprung in der Zeitachse sichtbar.

### Schritt 9: phyphox-Experimente, Tests, Doku, Release
phyphox-Experimente in `phyphox_phyfob_experiments/`, Konventionen aus CLAUDE.md (englisch mit
deutscher Übersetzung, Farbe, Kategorie `phyphox:mini tools`, Icon über
`icons_generator/make_icons.py`).
- [ ] Neu `Motion_Datalog.phyphox`: Sensoren, Rate, Messbereich, Startverzögerung;
      Knöpfe „Starten“, „Stoppen“, „Auslesen“, Hinweistext zum Auto-Stopp nach 30 min. **Je Knopf eine eigene `triggerId` mit festen
      Containern**, variable Werte aus Bedienelementen (Muster: `Datalog_Config.phyphox`,
      `Datalog_Readout.phyphox`). Hinweis, dass der Start Umweltdaten löscht.
- [ ] Anzeige der Kapazität für die gewählte Einstellung (Formel aus diesem Plan).
- [ ] Graphen Beschleunigung und Drehrate über der Zeit seit Aufnahmebeginn, mit Einheiten.
- [ ] `Datalog_Config.phyphox`: Hinweis, dass der Start Bewegungsdaten löscht.

Tests:
- [ ] PC-Tests für beide Formate: encode/decode, Ring-Scan, Ringüberlauf, Sektor ohne `count`,
      Zeitberechnung, UTC-Zuordnung über mehrere Sessions (Fälle aus den Tests im `rework` übernehmen).
- [ ] `tests/test_datalog.py`: Bewegung 60 s bei 208 Hz ohne Verbindung. Prüfen: Anzahl ≈ Dauer ×
      reale Rate, keine Lücken, Zeit streng steigend mit konstantem Abstand, Betrag in Ruhe ≈ 1 g,
      Drehrate ≈ 0.
- [ ] Ringüberlauf: so lange aufnehmen, bis der Ring zweimal umgelaufen ist; die neuesten Werte sind
      lückenlos da.
- [ ] Wechsel der Betriebsart in beide Richtungen: danach nur noch Werte der neuen Betriebsart.
- [ ] Reset während der Aufnahme (Spannung kurz weg): Daten bis dahin auslesbar, keine neue Aufnahme
      ohne Start-Befehl, Uhr läuft weiter, UTC-Zuordnung nach dem nächsten Verbinden.
- [ ] Auto-Stopp: mit kurzem Testwert (Kconfig im Testbuild, z. B. 2 min) prüfen, dass die Aufnahme
      endet, der LSM in Power-down geht (Strom messen) und die Daten auslesbar bleiben.
- [ ] Ohne Start-Befehl verbinden und trennen: Es wird nichts aufgezeichnet.
- [ ] Alte Experimente gegenprüfen: `Datalog_Readout` und `Datalog_Config` unverändert lauffähig,
      `run_all.py --fast` ohne Fehler.
- [ ] Stromaufnahme messen (Power Profiler): während der Bewegungsaufnahme, danach Ruhestrom
      (~5,5 µA power down).
- [ ] FOTA-Probe: zwei Boards mit Logger-Einstellungen von 1.1.4 mit `ble_ota_flasher` auf 1.2.0.
      Einstellungen bleiben erhalten, Umwelt-Logger läuft weiter, Update wird bestätigt.

Abschluss:
- [ ] Doku: `phyfob-interface.yaml` (maßgeblich), README, CLAUDE.md.
- [ ] `VERSION` auf 1.2.0, Build-Ordner löschen, komplett neu bauen, `version_MCUBOOT` im
      `manifest.json` prüfen.

### Schritt 10 (optional, später): ungenutzten Flash-Bereich nutzen
Hinter dem Update-Slot liegen 560 KB (`0x174000–0x200000`), die in keiner Partition stehen. Man
könnte sie ohne Änderung der Partitionstabelle direkt über das Flash-Gerät ansprechen (nicht über
`flash_area`) und den Ring verlängern: +140 Sektoren, bei 200 Hz und beiden Sensoren 11 statt 7 Minuten.
- [ ] Nur mit `BUILD_ASSERT(PM_MCUBOOT_SECONDARY_END_ADDRESS <= 0x174000)`, damit ein späterer Build
      den Bereich nie mit dem Update-Slot überlappt.
- [ ] Erst angehen, wenn Schritt 0–9 auf mehreren Boards laufen.

## Festgelegt

- **Auto-Stopp:** 30 min nach Beginn einer Aufnahme ohne Verbindung.
- **Start:** nur per Befehl über eine aktive phyphox-Verbindung; die Aufnahme beginnt beim Trennen
  (optional nach einer Startverzögerung). Kein Start durch Bewegung, keine Fortsetzung nach einem Reset.
- **Nach dem Auto-Stopp:** Das Board bleibt in der Betriebsart Bewegung, die Daten bleiben erhalten, bis
  jemand den Umwelt-Logger startet (das löscht den Ring).
