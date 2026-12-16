# tools/

## flash_v2.py

Flasht die Firmware v2 mit Bootloader per J-Link (`nrfjprog`), für den einmaligen
Umstieg von v1 und für neue Boards. Der Gerätename im UICR bleibt erhalten.
**Noch nicht an einem Board ausprobiert**, nur im Probelauf (`--dry-run`).

```
python tools/flash_v2.py [--build-dir build_v2_fota] [--serial A19|AB19] [--snr NR]
                         [--loop] [--allow-dev-key] [--dry-run] [--history DATEI]
```

- Ohne `--serial` bleibt der Name, wie er ist. `--serial` schreibt die Seriennummer
  (ein oder zwei Buchstaben + zwei Ziffern, z. B. `A19` oder `AB19`) nur auf ein Board,
  das noch keine hat.
- `--loop`: viele Boards nacheinander, Enter für das nächste. Ohne `--serial` behält jedes Board
  seinen Namen. Mit `--serial W01` bekommen neue Boards W01, W02, W03, …: Die Nummer zählt nur nach
  einem erfolgreich geflashten Board weiter, nach 99 ist Schluss. Statt Enter lässt sich eine andere
  Nummer eintippen (z. B. `W07` + Enter); das Board wird dann sofort damit geflasht und von dort aus weitergezählt.
- `--allow-dev-key`: nötig, solange der Build mit dem öffentlichen Schlüssel von
  MCUboot signiert ist. Solche Boards nicht ausliefern.
- Protokoll in `tools/flash_v2_history.csv` (wird nur ergänzt).
- Exit-Code 1, wenn ein Board fehlschlug.

Ablauf und Hintergründe: `docs/bauen-und-flashen.md`, Abschnitt „Flashen“.

## check_experiments.py

Prüft alle phyphox-Experimente (`*.phyphox`) gegen die BLE-Beschreibung
`phyfob-interface.yaml`. So fällt sofort auf, wenn eine Firmware-Änderung ein
Experiment bricht. Gedacht für die lokale Kontrolle und für CI.

Voraussetzung: Python 3.10+, `pip install pyyaml` (XML über die Standardbibliothek).

### Aufruf

```
python tools/check_experiments.py [--interface phyfob-interface.yaml]
                                  [--experiments DIR] [--json report.json] [--strict]
```

- Standard für `--interface`: `phyfob-interface.yaml` im Repo-Stamm.
- Standard für `--experiments`: `../phyphox_phyfob_experiments` neben dem Repo
  (relativ zum Skript, nicht zum aktuellen Ordner). Unterordner werden mit
  durchsucht, `Claude outputs` und alles außer `*.phyphox` wird übersprungen.
- `--json` schreibt denselben Bericht maschinenlesbar.
- Exit-Code 1 bei mindestens einem Fehler (mit `--strict` auch bei Warnungen),
  2 wenn YAML oder Experimenteordner nicht lesbar sind, sonst 0.

### Was geprüft wird

1. Jede verwendete Characteristic-UUID steht im YAML (Sensor-Daten/-Config,
   Run-Control, Datalogger, Geräteeinstellungen `cddf1022`, Batterie).
2. `<config>`-Hexstrings: gültiges Hex, jedes Byte gegen die Felder des YAML
   (erlaubte Werte, Bitmasken, Bereiche, `event_size` je nach Format). Überzählige
   Bytes hinter den beschriebenen Feldern sind eine Warnung. Bei `cddf1022` werden
   Verbindungsparameter (Intervall in 1,25 ms, Latenz, Timeout in 10 ms) und
   benutzerdefinierter Name entschlüsselt.
3. Datenkanäle (`<output>` im Eingang): `offset` + Größe der Konvertierung muss in
   den Frame passen (beim LSM6DSR int16-Format Header + Frame), `repeating` muss
   der Framegröße entsprechen, Typ (float/int) muss zum Feld passen. Zusätzlich:
   Sensor im Experiment konfiguriert und aktiviert, Modus `notification`/`poll`
   passt zu den Properties, `mtu` reicht für die größte Notification.
4. Schreibzugriffe (`<input>` in Ausgabe-Blöcken, z. B. Datalog_Config, Set_Device_Name):
   Offsets liegen im Schreib-Frame; Anfangswerte der Container werden gegen die
   erlaubten Werte geprüft (bei `static="true"` Fehler, sonst Warnung).
5. Nur Bericht, kein Fehler: schreibt das Experiment selbst `cddf0004`
   (Run-Control) oder überlässt es phyphox.

### Ausgabe lesen

Je Experiment eine Kopfzeile mit Run-Control-Hinweis, dann je Gerät (`<bluetooth>`-Blöcke
mit gleicher `id` aus Eingang und Ausgang zählen als ein Gerät; Blöcke ohne `id`
sind je ein eigenes Gerät `#input0`, `#input1`, ...) eine Tabelle:
Characteristic, Bedeutung, Art (`config write`, `output`, `write`) und entschlüsselt,
z. B. `LSM6DSR: acc, 6667 Hz, 16 g, 4000 dps, int16, 40 samples/packet`.
Darunter die Befunde:

- `ERROR`: Experiment passt nicht zur Schnittstelle, muss behoben werden.
- `WARN`: auffällig (z. B. Bytes, die das YAML nicht beschreibt, zu kleiner `mtu`,
  vom Firmware-Minimum abgeschnittene Werte). Mit `--strict` wie Fehler behandelt.
- `info`: Hinweis ohne Wertung.

Die letzte Zeile fasst Fehler, Warnungen und Hinweise zusammen. Unbekannte
Konstrukte in den Experimenten führen zu einer Warnung, nie zu einem Absturz.

## fota_update.py

Spielt ein neues Image per Bluetooth (MCUmgr/SMP) auf ein phyphox:mini mit Firmware v2:
Image in den zweiten Slot laden, als „test“ markieren, Reset, warten, Image-Liste prüfen.
Anders als `ble_ota_flasher/batch_ota_update.py` (Firmware v1) bestätigt das Skript das neue Image
**nie von außen**: Firmware v2 bestätigt sich nach einem Selbsttest selbst. Bleibt die Bestätigung aus,
kehrt der Bootloader beim nächsten Reset zur alten Version zurück.

```
python tools/fota_update.py <dfu_application.zip | app.signed.bin> (--board A50 | --address ADRESSE)
                            [--expect confirmed|rollback] [--wait SEK] [--scan SEK]
python tools/fota_update.py (--board A50 | --address ADRESSE) --list
python tools/fota_update.py (--board A50 | --address ADRESSE) --reset
```

- `--board` ist der Name ohne Präfix (z. B. `A50`), `--address` die BLE-Adresse. Eines von beiden ist nötig.
- `--list` zeigt nur die Image-Liste, `--reset` sendet nur einen Reset und zeigt danach die Image-Liste.
- `--expect confirmed` (Standard): Das neue Image muss laufen und bestätigt sein.
  `--expect rollback`: für den Rückfall-Test mit einem Image, das sich nicht bestätigt
  (`overlays/fota_no_confirm.conf`). Das neue Image muss unbestätigt laufen, nach einem zweiten Reset
  muss wieder die alte Version laufen.
- `--wait` (Standard 240 s): so lange auf das Board warten (Tausch der Slots, Selbsttest).
  `--scan` (Standard 60 s): Suchdauer.
- Braucht `pip install smpclient bleak`. Exit-Code 0, wenn die Erwartung erfüllt ist.

## rtt_log.py

Zeichnet das RTT-Log des Debug-Builds auf, auf Wunsch ab einem Reset. Farbcodes werden entfernt.

```
python tools/rtt_log.py [--seconds 15] [--reset] [--out DATEI] [--grep REGEX]
                        [--device NRF52832_XXAA] [--build build_v2_debug]
```

- `--seconds`: Aufnahmedauer nach dem Anhängen oder Reset (Standard 15 s).
- `--reset`: Board vor der Aufnahme über die Debug-Schnittstelle zurücksetzen. Das Log beginnt dann mit der
  ersten Zeile nach dem Start. Davor kann der Rest eines älteren Logs stehen, der noch im Puffer lag.
- `--out`: das bereinigte Log zusätzlich in eine Datei schreiben. `--grep`: nur Zeilen zeigen, die auf den regulären Ausdruck passen.
- `--build`: Build-Ordner der Firmware auf dem Board. Aus der Map-Datei wird die Adresse des RTT-Blocks gelesen.
  Ohne sie sucht die J-Link-Software im RAM und findet unter Umständen den Rest einer früher geflashten Firmware.
- Braucht die SEGGER J-Link-Software und `pip install pylink-square`.
- Gelesen wird über `tools/jlink_rtt.py` mit 1000 kHz SWD-Takt, nicht mit `JLinkRTTLogger`. Grund: Hält die
  J-Link-Software den Chip für lesegeschützt, fragt sie, ob sie ihn entsperren soll, und das löscht Flash und
  UICR (also auch den Gerätenamen). `jlink_rtt.py` beantwortet die Frage mit Nein, gibt ihren Text aus, und
  das Skript bricht ab. Bei 3000 und 4000 kHz traten am Board A50 Lesefehler auf und einmal in 150
  Verbindungen diese Frage, bei 1000 und 2000 kHz nicht (gemessen am 12. November 2026).

## tests/unit/run_on_board.py

Liegt nicht in `tools/`, gehört aber dazu: Flasht die Unit-Test-Apps aus `build_ut_hex/` nacheinander auf ein
Board und sammelt ihre Ausgabe über SEGGER RTT.

```
source tools/env.sh && tests/unit/build_for_board.sh      # zuerst bauen
python tests/unit/run_on_board.py [TEST ...] [--timeout 60]
```

- Ohne Namen laufen alle Tests, sonst nur die genannten (z. B. `bthome app_sm`). `--timeout`: Sekunden je Test.
- Die Ausgabe jedes Tests steht in `build_ut_hex/<name>.rtt.log`.
- Braucht `nrfjprog`, die SEGGER J-Link-Software und `pip install pylink-square`. RTT wird wie bei `rtt_log.py`
  über `tools/jlink_rtt.py` gelesen.
- Eine Test-App ersetzt die Firmware auf dem Board: danach die Firmware neu flashen. Das UICR mit dem Namen
  bleibt. Das Skript liest das Wort mit der Seriennummer vor dem ersten und nach dem letzten Test und endet
  mit Exit-Code 2, wenn es sich geändert hat.
- Exit-Code 0 nur, wenn alle Tests bestanden sind.
