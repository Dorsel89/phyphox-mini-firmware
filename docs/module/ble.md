# Bluetooth

!!! note "Stand am Gerät"
    Am Board A50: BLE-Tests `device-info` (20/20) und `config` (66/66), Experimente in der phyphox-App.
    Hardware-Check (`tests/ble/hwcheck.py`, November 2026): Name, MTU und alle Characteristics an 45 Boards.

## Aufgabe

Das Modul `ble/` ist die Verbindung zur Außenwelt:

- startet den Bluetooth-Stack und meldet Verbindungen auf `conn_state_chan`,
- stellt den GATT-Server mit den Sensor-Characteristics bereit,
- steuert das Advertising (normal, schnell, BTHome),
- wählt die Verbindungsparameter selbst und verarbeitet die Geräteeinstellungen (`cddf1022`),
- verwaltet den Gerätenamen.

Die Write-Handler enthalten **keine Logik**. Sie prüfen einen Wert, veröffentlichen ihn auf einem zbus-Kanal und
kehren zurück. Das Modul, das zuständig ist, arbeitet in seinem eigenen Thread weiter.

## Dateien

| Datei | Aufgabe |
|-------|---------|
| [ble_core.c](../../app/src/ble/ble_core.c) | `bt_enable()`, Verbindungs-Callbacks, `conn_state_chan`, Batterie-Service |
| [gatt.c](../../app/src/ble/gatt.c) | GATT-Tabelle, UUIDs, Write-Handler, Notify mit Flusskontrolle |
| [adv.c](../../app/src/ble/adv.c) | Advertising-Daten und -Intervalle je Zustand |
| [bthome.c](../../app/src/ble/bthome.c), [bthome.h](../../app/src/ble/bthome.h) | BTHome-v2-Nutzlast |
| [device_name.c](../../app/src/ble/device_name.c) | Gerätename |
| [device_settings.c](../../app/src/ble/device_settings.c) | Geräteeinstellungen und automatische Verbindungsparameter |
| [ble.h](../../app/src/ble/ble.h), [ble_internal.h](../../app/src/ble/ble_internal.h) | öffentliche und modulinterne Schnittstelle |
| [Kconfig](../../app/src/ble/Kconfig) | Einstellungen des Moduls |

## Konfiguration

Kconfig-Optionen des Moduls ([app/src/ble/Kconfig](../../app/src/ble/Kconfig)):

| Option | Standard | Bedeutung |
|--------|----------|-----------|
| `PHYFOB_BLE_INIT_PRIORITY` | 90 | Bluetooth startet als letztes Modul. |
| `PHYFOB_BLE_TX_IN_FLIGHT` | 8 (Bereich 1 bis 10) | Wie viele Notifications gleichzeitig beim Stack liegen. Darf die Zahl der TX-Puffer nicht überschreiten. |
| `PHYFOB_BLE_AUTO_CONN_PARAMS` | `y` | Verbindungsparameter aus der Sensorlast wählen. |

Die Stack-Einstellungen stehen in [app/prj.conf](../../app/prj.conf): ATT-MTU 247, Link-Layer-Pakete mit 251 Byte, 2M-PHY,
ein Peripheral-Link (`CONFIG_BT_MAX_CONN=1`), Battery Service und Device Information Service.
Die BLE-Beschreibung für Clients steht auf der generierten Seite [BLE-Schnittstelle](../ble-schnittstelle.md).

### GATT-Aufbau

`gatt.c` definiert zwei eigene Services:

| Service | UUID | Inhalt |
|---------|------|--------|
| Sensor-Service | `cddf1100-30f7-4671-8b43-5e40ba53514a` | Daten (Notify) und Config (Read/Write) je Sensor, Datalog, Geräteinfo, Geräteeinstellungen |
| Run-Control-Service | `cddf0001-30f7-4671-8b43-5e40ba53514a` | Characteristic `cddf0004` (Write, Notify ungenutzt) |

Die Characteristic-UUIDs sind die von v1, weil die phyphox-Experimente sie direkt ansprechen. Neu ist die UUID des
Sensor-Service: In v1 war sie `cddf1001` und damit gleich der Beschleunigungs-Characteristic.

Die Tabelle der Characteristics hat eine Zeile je Sensor (Makros `DATA_CHRC` und `CFG_CHRC`):

| Characteristic | UUID (Anfang) | Eigenschaften |
|----------------|---------------|---------------|
| BMP581 Daten / Config | `cddf1007` / `cddf1008` | Notify / Read, Write |
| LSM6DSR Gyro / Beschleunigung | `cddf1000` / `cddf1001` | Notify |
| LSM6DSR Config | `cddf1002` | Read, Write |
| HDC1080 Daten / Config | `cddf1005` / `cddf1006` | Notify / Read, Write |
| STCC4 Daten / Config | `cddf100b` / `cddf100c` | Notify / Read, Write |
| Datalog Daten / Config | `cddf1010` / `cddf1011` | Notify / Read, Write |
| Geräteinfo | `cddf1021` | Read |
| Geräteeinstellungen | `cddf1022` | Write |
| Run-Control | `cddf0004` | Write, Notify |

**Neu in v2:** Die Config-Characteristics lassen sich **lesen** und liefern die zuletzt angenommene Konfiguration.
Die Geräteinfo `cddf1021` hat 8 Byte: Byte 0 Protokollversion (`PHYFOB_PROTOCOL_VERSION`, aktuell 2), Byte 1 bis 3
Firmware-Version (Major, Minor, Patch), Byte 4 bis 7 Zahl der verworfenen Notifications (uint32, little endian).

### Schreiben und Fehler

- **Sensor-Config** (`cfg_write`): Der Write wird mit dem bisherigen Stand zusammengeführt (nicht geschriebene Bytes
  behalten den alten Wert, wie in v1) und vom Sensor-Modul geprüft. Ein Offset über 20 Byte gibt
  `BT_ATT_ERR_INVALID_OFFSET`, ein ungültiger Wert `BT_ATT_ERR_VALUE_NOT_ALLOWED`.
- **Run-Control** (`cddf0004`): phyphox schreibt 17 Byte: den Typ, die Messzeit und die Systemzeit (beide int64 in ms, big endian).
  Der Befehl ist das erste Byte. Aus der Systemzeit nimmt die Firmware die Echtzeit für den Datalogger, die Messzeit wird ignoriert
  ([Datalogger, Zeit](datalog.md#zeit)). Das Layout ist mit der phyphox-App noch nicht geprüft. Ein Schreibzugriff von nur einem Byte funktioniert weiter und trägt keine Zeit.
- **Datalog-Config** (`cddf1011`): 4-Byte-Befehl (Befehl, Maske, Parameter als uint16). Fehlende Bytes behalten den Wert des
  vorherigen Writes. Der Befehl wird beim Schreiben von Byte 0 ausgeführt.

## Datenformat

Eine Notification trägt höchstens `MTU - 3` Byte. Bei der Standard-MTU 247 sind das 244 Byte
(`ble_gatt_max_payload()`). Die Formate der einzelnen Sensoren stehen auf den
[Sensor-Seiten](bmp581.md) und in der [BLE-Schnittstelle](../ble-schnittstelle.md).

### Flusskontrolle

`ble_gatt_notify()` in `gatt.c` zählt mit einem Semaphor (`tx_slots`), wie viele Notifications noch zum Stack dürfen
(`PHYFOB_BLE_TX_IN_FLIGHT`). Ein Platz wird frei, wenn der Stack das Paket als gesendet meldet (`notify_sent`).

- Live-Daten der Sensoren rufen mit `K_NO_WAIT`: Ist kein Platz frei, wird das Paket **verworfen und gezählt**,
  denn zu späte Daten sind wertlos. Der Zähler steht in `cddf1021` (Byte 4 bis 7) und wird bei jeder neuen Verbindung
  auf 0 gesetzt.
- Mit einem Timeout wartet der Aufruf stattdessen auf einen freien Platz. Das ist für das Auslesen des Datalogs gedacht,
  bei dem nichts verloren gehen darf.

## Advertising

`adv.c` folgt dem Gerätezustand (`app_state_chan`, siehe [Zustandsautomat](../zustandsautomat.md)):

| Zustand | Intervall | Nutzlast |
|---------|-----------|----------|
| `ADV_IDLE` | 2000 bis 2100 ms | normal |
| `ADV_FAST` | 50 bis 62,5 ms | normal |
| `ADV_BTHOME` | 500 bis 550 ms | BTHome |
| `CONNECTED`, `MEASURING` | aus | – |

Alle Advertising-Arten sind verbindbar. Die Intervalle stehen im Code in Einheiten von 0,625 ms (3200 bis 3360, 80 bis 100, 800 bis 880).
Der BTHome-Burst nutzt 500 ms statt 2 s, damit ein Empfänger, der nur zeitweise lauscht (zum Beispiel ein ESPHome-Bluetooth-Proxy),
mehrere Pakete eines Bursts fängt.

Die Nutzlast ist je 31 Byte groß:

| | Normal (`ADV_IDLE`, `ADV_FAST`) | BTHome (`ADV_BTHOME`) |
|--|-------------------------------|----------------------|
| Advertising | Flags, Battery-Service-UUID (`0x180F`), Gerätename | Flags, BTHome-Service-Data |
| Scan Response | UUID des MCUmgr-SMP-Service (`8d53dc1d-…`, für FOTA) | Gerätename |

Der Name passt nicht neben die BTHome-Daten und steht deshalb im Burst in der Scan Response. phyphox scannt aktiv und findet
das Gerät trotzdem über den Namen. Nur die SMP-UUID fehlt in dieser Zeit.

### BTHome-Daten

`bthome_build()` baut den Service-Data-Block (UUID `0xFCD2`, Device-Info-Byte `0x40`, danach das Objekt Paket-ID und die
Objekte der gewählten Sensoren in aufsteigender Id-Reihenfolge):

| Objekt-Id | Wert | Format |
|-----------|------|--------|
| `0x00` | Paket-ID | uint8 |
| `0x02` | Temperatur | int16, 0,01 °C |
| `0x03` | Luftfeuchtigkeit | uint16, 0,01 % |
| `0x04` | Luftdruck | uint24, 0,01 hPa |
| `0x12` | CO₂ | uint16, 1 ppm |

Nur Werte aus der Maske der Nachricht kommen in das Paket. Eine Maske ohne Wert ergibt Länge 0 (kein Burst). Die Paket-ID wird für
jeden neuen Datensatz erhöht. Alle Wiederholungen eines Datensatzes tragen dieselbe ID. Maximale Länge: 18 Byte (`BTHOME_MAX_LEN`).

## Verbindungsparameter

Die Firmware wählt Intervall und Latenz selbst ([device_settings.c](../../app/src/ble/device_settings.c)), je nachdem, wie schnell
die eingeschalteten Sensoren Daten brauchen. Jedes Sensor-Modul meldet über `max_conn_interval_ms()` das längste Intervall, mit dem es
auskommt. Das kürzeste davon gilt (0 = alle Sensoren aus).

| Bedarf | Auswahl | Intervall | Latenz | Timeout |
|--------|---------|-----------|--------|---------|
| bis 15 ms | schnell | 7,5 bis 15 ms | 0 | 4 s |
| bis 40 ms | mittel | 15 bis 30 ms | 0 | 4 s |
| alles andere, auch alle Sensoren aus | entspannt | 30 bis 50 ms | 9 | 4 s |

Mit Peripheral Latency darf der Funk Verbindungsereignisse überspringen, solange nichts zu senden ist. Daten, die bereit sind, gehen
im nächsten Ereignis hinaus.

Wann die Anfrage an das Handy geht:

- **5 s nach dem Verbindungsaufbau.** Bis dahin bestimmt das Handy die Parameter, meist schnelle. Das passt zur Service-Erkennung und zu
  den ersten Config-Writes.
- **1 s nach einer neuen Sensor-Config**, wenn nicht schon eine Anfrage ansteht.
- **200 ms nach einem manuellen Befehl** (`cddf1022`, Befehl `0x01`). Handparameter gelten bis zum Ende der Verbindung und haben Vorrang.
  Zulässig sind: Intervall-Minimum mindestens 6 (7,5 ms), Minimum höchstens Maximum, Timeout mindestens 10 (100 ms).

Ist `PHYFOB_BLE_AUTO_CONN_PARAMS=n` gesetzt, passiert ohne manuellen Befehl nichts.

## Geräteeinstellungen (`cddf1022`)

Byte 0 wählt den Befehl:

| Befehl | Bedeutung |
|--------|-----------|
| `0x01` | Verbindungsparameter: Intervall min, Intervall max (je 1,25 ms), Latenz, Timeout (10 ms), je ein Byte |
| `0x02` | Eigener Name, **vier** Zeichen in umgekehrter Reihenfolge (v1-Format) |
| `0x03` | Eigener Name, 1 bis 8 Zeichen in normaler Reihenfolge. Kein Zeichen stellt den Standardnamen wieder her. **Neu in v2.** |

Das Speichern des Namens schreibt in den Flash und läuft deshalb nicht im Bluetooth-Thread, sondern auf der System-Work-Queue.
Anders als in v1 gibt es keinen Neustart mehr.

## Gerätename

Der Name hat die Form `phyphox:mini <Suffix>` (höchstens 8 Zeichen Suffix, **ohne** Zeilenumbruch am Ende, anders als in v1).
`ble_name_apply()` wählt das Suffix in dieser Reihenfolge:

1. **Eigener Name** aus dem Settings-Schlüssel `ble/name`, gesetzt über Befehl `0x02` oder `0x03`. Nur druckbare ASCII-Zeichen sind erlaubt.
2. **Eigener Name aus v1** im UICR-Register `0x10001084` (vier Zeichen), solange v2 keinen eigenen Namen gespeichert hat.
3. **Seriennummer** aus dem UICR-Register `0x10001080`: ein Buchstabe (Bits 16 bis 23), eine Nummer (untere 16 Bit)
   und optional ein vorangestellter erster Buchstabe (Bits 24 bis 31), formatiert als ein oder zwei Buchstaben plus
   zweistellige Nummer, zum Beispiel `A19` (`0x00410013`) oder `AB19` (`0x41420013`). Ist Byte 3 `0x00` oder kein
   druckbares Zeichen – so bei allen älteren Boards –, gilt das Format mit einem Buchstaben. Ist das Register nie
   beschrieben worden, heißt das Gerät `#00`.

Der neue Name gilt im GAP-Gerätenamen sofort, im Advertising ab dem nächsten Start des Advertisings.

## Stromsparen

Was im Code dafür vorgesehen ist:

- `ADV_IDLE` mit 2 s Intervall, die längste Zeit des Gerätelebens.
- Entspannte Verbindungsparameter mit Peripheral Latency 9, wenn kein Sensor schnelle Daten braucht.
- Die schnelle Phase `ADV_FAST` dauert nur 10 s (Standardwert).
- Die Verbindungsanfrage wird verzögert (5 s), damit nicht dauernd Parameter ausgehandelt werden.

!!! note "Noch offen"
    Es gibt keine Messung der Wirkung in v2. Die Referenz aus v1 und die Messanleitung stehen auf der Seite [Energie](../energie.md).

## Wo im Code?

- [app/src/ble/](../../app/src/ble/) – das ganze Modul
- [app/src/ble/gatt.c](../../app/src/ble/gatt.c) – GATT-Tabelle (UUID-Tabellen oben, `BT_GATT_SERVICE_DEFINE` unten)
- [app/src/ble/adv.c](../../app/src/ble/adv.c) – Intervalle und Nutzlasten
- [app/src/ble/device_settings.c](../../app/src/ble/device_settings.c) – Verbindungsparameter
- [app/src/ble/device_name.c](../../app/src/ble/device_name.c) – Name
- [app/prj.conf](../../app/prj.conf) – `CONFIG_BT_*`
- [phyfob-interface.yaml](../../phyfob-interface.yaml) – Beschreibung für Clients (Stand v1.1.3)
