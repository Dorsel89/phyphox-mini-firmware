# Strommessung mit dem PPK2

Misst den Stromverbrauch des phyphox:mini in benannten Zuständen mit dem
Nordic Power Profiler Kit II (PPK2, 100 kHz Abtastrate).

## Installation

```
pip install ppk2-api numpy
```

Python 3.10 oder neuer. Das PPK2 per USB anschließen (erscheint als COM-Port).

## Verkabelung (Source-Meter)

1. **Knopfzelle zuerst entfernen!** Nie Zelle und PPK2 gleichzeitig anschließen.
2. PPK2 `VOUT` an den Pluspol-Kontakt, `GND` an den Minuspol-Kontakt des Boards.
3. Das PPK2 liefert 3,0 V (Standard, `--voltage-mv` ändert das). Es bleibt nach
   der Messung eingeschaltet, damit das Board seinen Zustand behält
   (`--power-off-after` schaltet ab).

Mit `--ampere-mode` arbeitet das PPK2 als reines Amperemeter in Reihe mit einer
externen Versorgung (z. B. Labornetzteil) an `VIN`; das Board hängt an `VOUT`.
`--voltage-mv` ist dann die Spannung an `VIN` (geht in die Umrechnung ein).

Das PPK2 schaltet `VOUT` ab, sobald das Skript den Port schließt; das Board
startet bei jedem Aufruf neu (Einschaltspitze ca. 145 mA). Mehrere Zustände
ohne Neustart dazwischen also in einem Lauf messen (`--plan`).

Das J-Link-Kabel während der Messung vom Board abziehen.

Hinweis: Das PPK2 liefert im Source-Meter-Modus bis 1 A, die Strombegrenzung
von mindestens 100 mA ist damit unkritisch. Mit schwachen Quellen (ESP32,
Netzteil mit kleiner Strombegrenzung) startet das Board beim Löschen des
Datalog-Speichers oder bei hohen Datenraten neu (Brown-out).

## Beispiele

```
# Selbsttest ohne Hardware
python measure.py --selftest

# Ein Zustand: 120 s, 5 s Einschwingzeit
python measure.py --state advertising_idle --seconds 120 --settle 5 --note "Board A19"

# Ganzer Messplan, Rohdaten mitspeichern
python measure.py --plan plan_v1_baseline.json --keep-raw --port COM5
```

Im Plan wird vor jedem Zustand der Hinweistext gezeigt; Enter startet die
Messung, `s` überspringt den Zustand (`--no-prompt` überspringt die Abfrage).
Ein Eintrag kann `"command"` enthalten (z. B. ein Testskript aus `tests/`);
es wird vor der Einschwingzeit gestartet und nach der Messung beendet.
Strg+C bricht ab und speichert die bis dahin gemessenen Daten.

Das Skript holt die Daten alle 10 ms ab. Bei 50 ms gingen unter Windows ein
Drittel der Samples verloren (65 000 statt 100 000/s), womit auch die Zeitachse
nicht mehr stimmte. Kommen weniger als 97 % an, gibt das Skript eine Warnung aus.

## Ausgabe (Standard: `tools/power/results/`, per `--out` änderbar)

- `<Zeitstempel>_<zustand>.json`: Zustand, Bemerkung, Zeitstempel, Spannung,
  Dauer, Anzahl Samples, Mittel/Median/Min/Max/p99 in µA, Ladung in µC und ein
  auf 1 kHz heruntergerechneter Verlauf (`trace_mean_ua` = Mittel je Intervall,
  `trace_max_ua` = Maximum je Intervall, damit kurze Sendespitzen sichtbar bleiben).
- `<Zeitstempel>_<zustand>.npz`: nur mit `--keep-raw`, volle 100 kHz, komprimiert.
- `summary.csv`: eine Zeile je Messung (timestamp, state, seconds, voltage_mv,
  mean_ua, median_ua, max_ua, p99_ua, note).
