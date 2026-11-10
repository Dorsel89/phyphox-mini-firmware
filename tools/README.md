# tools/

## flash_v2.py

Flasht die Firmware v2 mit Bootloader per J-Link (`nrfjprog`), für den einmaligen
Umstieg von v1 und für neue Boards. Der Gerätename im UICR bleibt erhalten.
**Noch nicht an einem Board ausprobiert**, nur im Probelauf (`--dry-run`).

```
python tools/flash_v2.py [--build-dir build_v2_fota] [--serial A19] [--snr NR]
                         [--loop] [--allow-dev-key] [--dry-run] [--history DATEI]
```

- Ohne `--serial` bleibt der Name, wie er ist. `--serial` schreibt die Seriennummer
  nur auf ein Board, das noch keine hat.
- `--loop`: viele Boards nacheinander, Enter für das nächste.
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
