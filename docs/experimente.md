# Experimente

Die phyphox-Experimente für das phyphox:mini liegen im Experimente-Repository
`Dorsel89/phyphox-mini-experiments` (Branch `renaming`, für v2 ist ein Branch `v2` vorgesehen).
Sie sind der wichtigste **Kompatibilitätstest** der Firmware v2: Sie schreiben feste Hex-Konfigurationen
(zum Beispiel `cddf1002` = `010A0101012800`) und teilweise Verbindungsparameter über `cddf1022`.
Jedes Experiment muss deshalb mit v2 am echten Gerät laufen.

## Checkliste

Die Liste stammt aus dem Arbeitsplan (Abschnitt 0). Ein Haken bedeutet: mit der Firmware v2 am Gerät getestet.
Bisher wurde **nichts** getestet.

| Experiment | benötigte Sensoren | mit v2 getestet |
|------------|--------------------|-----------------|
| `BMP581_Pressure` | BMP581 | [ ] |
| `Pressure_2_Sensors` | BMP581 (zwei Geräte gleichzeitig) | [ ] |
| `IMU_lsm6dsr_float` | LSM6DSR | [ ] |
| `IMU_lsm6dsr_int` | LSM6DSR | [ ] |
| `IMU_lsm6dsr_int_FFT` | LSM6DSR | [ ] |
| `IMU_lsm6dsr_int_ios` | LSM6DSR | [ ] |
| `Earth_Rotation_LSM6DSR` | LSM6DSR | [ ] |
| `frisbee` | LSM6DSR | [ ] |
| `Coupled_Pendulum_2x` | LSM6DSR (zwei Geräte gleichzeitig) | [ ] |
| `HDC_Temperature_Humidity` | HDC1080 | [ ] |
| `STCC4` | STCC4 | [ ] |
| `STCC4_Calibration` | STCC4 | [ ] |
| `Temp_Humidity_Pressure_Co2` | HDC1080, BMP581, STCC4 (gleichzeitig) | [ ] |
| `Datalog_Config` | Datalogger (`cddf1010/1011`) | [ ] |
| `Datalog_Readout` | Datalogger (`cddf1010/1011`) | [ ] |
| `Set_Device_Name` | Geräteeinstellungen (`cddf1022`) | [ ] |
| `phypox_mini_survey` | keine (Umfrage) | [ ] |

Zuordnung der Characteristics: [BLE-Schnittstelle](ble-schnittstelle.md).

## Worauf bei v2 zu achten ist

- **Datalogger:** Der Datalogger ist umgesetzt ([Datalogger](module/datalog.md)). `Datalog_Config` und `Datalog_Readout`
  sind mit v2 noch nicht in der phyphox-App ausprobiert.
- **Gerätename:** `Set_Device_Name` schreibt im Branch `rework` den neuen Befehl `0x03` (vier Zeichen in normaler Reihenfolge,
  druckbares ASCII; „Zurücksetzen“ schreibt `0x03` ohne Zeichen). Das Gerät startet dabei nicht mehr neu, der Name erscheint nach dem
  Trennen im Advertising ([Bluetooth](module/ble.md)). Firmware v1 kennt `0x03` nicht – für v1-Boards das Experiment aus `main` nehmen.
  Am Gerät noch nicht getestet. Mehr als vier Zeichen (v2 erlaubt 1–8) bietet das Experiment nicht an: phyphox kann die Länge eines
  Schreibvorgangs nicht zuverlässig variieren (iOS füllt fehlende Bytes mit 0 auf), und die Firmware schneidet Leerzeichen am Ende nicht ab.
- **Verbindungsparameter:** Die festen Parameter in den Experimenten (`cddf1022`, Befehl `0x01`) sollen überprüft werden. Wenn
  die automatische Wahl der Parameter gut funktioniert, können sie entfallen.
- **Sensor-Config:** v2 lehnt ungültige Config-Writes ab (ATT-Fehler). Ein Experiment mit einem Wert außerhalb der erlaubten Bereiche
  fällt dadurch auf, wo v1 ihn still akzeptiert hätte.

## Automatische Prüfung

Das Skript [tools/check_experiments.py](../tools/check_experiments.py) prüft alle `*.phyphox`-Dateien gegen
[phyfob-interface.yaml](../phyfob-interface.yaml): bekannte UUIDs, erlaubte Konfigurationswerte, Offsets und Größen der Datenkanäle.
Es ersetzt den Test am Gerät nicht, findet aber Brüche durch Schnittstellenänderungen sofort.

```bash
python tools/check_experiments.py
```

Standardmäßig sucht es die Experimente in `../phyphox_phyfob_experiments` neben dem Repository (anderer Ort: `--experiments DIR`).

## Wo im Code?

- [tools/check_experiments.py](../tools/check_experiments.py), [tools/README.md](../tools/README.md) – automatische Prüfung
- [phyfob-interface.yaml](../phyfob-interface.yaml) – Schnittstelle, gegen die geprüft wird
- [phyphox-mini-firmware-v2-plan.md](../phyphox-mini-firmware-v2-plan.md) – Plan, Schritte H0 bis H2
