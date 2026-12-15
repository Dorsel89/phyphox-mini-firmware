# Events (zbus)

**zbus** ist der Nachrichtenbus von Zephyr. Ein **Kanal** hat genau einen Nachrichtentyp (eine C-Struktur).
Wer eine Nachricht senden will, ruft `zbus_chan_pub()`. Wer mithören will, hängt einen **Beobachter**
(Observer) an den Kanal. Die Kanäle sind in [events.c](../app/src/events/events.c) definiert, ihre
Nachrichtentypen in [events.h](../app/src/events/events.h).

## Alle Kanäle

Die Tabelle stammt aus dem Code (Suche nach `zbus_chan_pub` und `ZBUS_CHAN_ADD_OBS`). Maßgeblich ist die Tabelle im
Kopfkommentar von `events.h`. Zusätzlich liest `fota.c` mit `zbus_chan_read()` den aktuellen Wert von
`app_state_chan` und `battery_chan`, ohne den Kanal zu veröffentlichen.

| Kanal | Nachricht | Wer sendet | Wer hört zu |
|-------|-----------|------------|-------------|
| `conn_state_chan` | `struct conn_state_msg` (connected, interval, latency, timeout, mtu) | `ble_core.c` (bei Verbindung, Trennung, neuen Parametern, neuer MTU) | `app_sm.c`, `sensor_common.c`, `device_settings.c`, `datalog.c`, `battery.c` |
| `run_req_chan` | `struct run_req_msg` (cmd) | `gatt.c`, Write auf `cddf0004` | `app_sm.c` |
| `run_ctrl_chan` | `struct run_ctrl_msg` (running, t0_ticks) | `app_sm.c` (Eintritt und Austritt von `MEASURING`) | `sensor_common.c`, `datalog.c` |
| `app_state_chan` | `struct app_state_msg` (state) | `app_sm.c` (bei jedem Zustandswechsel) | `adv.c`, `fota.c` |
| `sensor_cfg_chan` | `struct sensor_cfg_msg` (id, len, raw[20]) | `gatt.c`, Write auf eine Config-Characteristic | `sensor_common.c`, `device_settings.c` |
| `sensor_data_chan` | `struct sensor_data_msg` (stream, buf, len) | `sensor_common.c` in `phyfob_sensor_publish()`, aufgerufen von den Sensor-Modulen | `gatt.c` |
| `datalog_cmd_chan` | `struct datalog_cmd_msg` (cmd, mask, param, odr, range_acc, range_gyr) | `gatt.c`, Write auf `cddf1011` | `datalog.c` |
| `bthome_chan` | `struct bthome_msg` (mask, co2_ppm, temperature_c, humidity_rh, pressure_hpa) | `datalog.c` | `adv.c`, `app_sm.c` |
| `battery_chan` | `struct battery_msg` (percent, millivolt) | `battery.c` (Ordner `power/`) | `ble_core.c` (setzt den Batteriestand im Battery Service) |
| `time_sync_chan` | `struct time_sync_msg` (utc_ms, uptime_ticks) | `gatt.c`, Write auf `cddf0004` (nur wenn der Frame eine plausible Systemzeit trägt) | `datalog.c` |
| `motion_ctrl_chan` | `struct motion_ctrl_msg` (start, gen, sensors, odr, range_acc, range_gyr) | `motionlog.c` (Beginn und Ende einer Bewegungsaufnahme) | `lsm6dsr.c` |

Die Nachrichten im Einzelnen:

- `conn_state_msg`: `interval` in Einheiten von 1,25 ms, `timeout` in Einheiten von 10 ms, `mtu` ist die
  ATT-MTU (eine Notification trägt höchstens `mtu - 3` Byte). Der Kanal wird auch bei bloßen Parameteränderungen
  veröffentlicht. Die Trennung wird erst gemeldet, wenn die Verbindung wieder frei ist (`recycled()`),
  weil das Advertising vorher nicht neu starten kann.
- `run_req_msg`: der Befehl so, wie phyphox ihn schickt (`0x00` pause, `0x01` start, `0x02` clear, `0xFF` sync),
  **noch nicht gegen den Zustand geprüft**.
- `run_ctrl_msg`: die **Entscheidung** des Zustandsautomaten. Zur Trennung von Anfrage und Entscheidung gibt es
  die zwei Kanäle `run_req_chan` und `run_ctrl_chan`.
- `time_sync_msg`: die Echtzeit, die phyphox mit einem Ereignis schickt (Unix-Zeit in ms) und die Betriebszeit in Ticks, zu der sie eintraf.
  Sie wird vor `run_req_msg` veröffentlicht. Der Datalogger benutzt nur die erste Zeit einer Sitzung ([Datalogger, Zeit](module/datalog.md#zeit)).
- `sensor_data_msg`: nur eine Referenz auf den Puffer des Sensors. Er ist nur gültig, bis `zbus_chan_pub()` zurückkehrt.
- `motion_ctrl_msg`: `gen` zählt die Aufnahmen. Der LSM6DSR schreibt sie in jeden Block, so erkennt der Logger Blöcke einer früheren Aufnahme.

**Kein Kanal: `motion_q`.** Die Messwerte einer Bewegungsaufnahme (Blöcke `struct motion_block`, bis 268 Byte, bis zu ~10 je Sekunde)
gehen über eine `k_msgq` vom LSM6DSR (Sensor-Work-Queue) an den Datenlogger, nicht über zbus. Eine Warteschlange puffert, solange der Flash
einen Sektor löscht, und sagt dem Erzeuger, wann sie voll ist (Rückstau). Ein zbus-Listener müsste die Daten ohnehin in eine eigene Warteschlange kopieren.
Der Logger wartet darauf mit `k_work_poll` (`CONFIG_POLL`), ohne eigenen Thread.

## Reihenfolge der Beobachter

Hören mehrere Module auf einem Kanal, bestimmt die Priorität (letzte Zahl bei `ZBUS_CHAN_ADD_OBS`) die Reihenfolge.
Kleinere Zahlen kommen zuerst. Der Code nutzt das an vier Stellen. Die Gründe stehen bei den ersten beiden als Kommentar im Code, die letzten beiden Zeilen sind Beschreibungen ohne Kommentar:

| Kanal | Priorität 0 | Priorität 1 | Grund |
|-------|-------------|-------------|-------|
| `bthome_chan` | `adv.c` | `app_sm.c` | `adv.c` speichert die Werte, bevor der Zustandsautomat das Advertising auslöst |
| `sensor_cfg_chan` | `sensor_common.c` | `device_settings.c` | die neue Konfiguration muss gespeichert sein, bevor der Verbindungsbedarf berechnet wird |
| `conn_state_chan` | `app_sm.c`, `sensor_common.c`, `datalog.c` | `device_settings.c` (Priorität 1), `battery.c` (Priorität 2) | im Code ohne Kommentar; `device_settings.c` und `battery.c` kommen nach den anderen |
| `app_state_chan` | `adv.c` | `fota.c` (Priorität 3) | erst das Advertising starten, dann der Selbsttest nach einem Update |

## Warum alle Beobachter Listener sind

zbus kennt drei Arten von Beobachtern: **Listener**, **Subscriber** und **Message Subscriber**.
Ein Listener ist nur eine Callback-Funktion. Sie läuft **direkt in `zbus_chan_pub()`**, im Thread des Absenders.
Subscriber und Message Subscriber haben dagegen eine Warteschlange und einen eigenen Thread.

Die Firmware nimmt nur Listener (siehe Kommentar in `events.h`), aus diesen Gründen:

- **Kein Kopieren, keine Queue.** Die Daten der Sensoren gehen als Zeiger durch den Bus. `events.h` sagt: „nothing is copied on the bus“. Der Zeiger ist gültig, weil alle Listener fertig sind,
  bevor `zbus_chan_pub()` zurückkehrt.
- **Wenig RAM.** Es gibt keine zusätzlichen Threads und Stacks (nRF52832: 64 KB RAM).
- **Klare Regel für den Code:** Ein Callback kopiert nur, was er braucht, und gibt die eigentliche Arbeit an sein
  eigenes Work Item weiter. Er darf nicht blockieren. Beispiel: `app_state_cb` in `adv.c` ruft nicht
  `bt_le_adv_start()` auf (das kann blockieren), sondern reiht `adv_work` ein.

Die Folge: Ein langsamer Listener bremst den Absender. Deshalb gilt für neue Listener die Regel „kopieren, einreihen, zurückkehren“.

Der Absender wartet höchstens `PHYFOB_PUB_TIMEOUT` (100 ms), falls der Kanal gerade belegt ist.

!!! note "Noch offen"
    Der Arbeitsplan (Schritt B1) verlangt, zu prüfen, ob zbus für die höchsten LSM6DSR-Datenraten geeignet ist oder
    ein direkter Ringpuffer besser wäre, und die Entscheidung zu dokumentieren. Das Ergebnis steht noch nicht
    fest. Das Modul `lsm6dsr.c` ist geschrieben, aber nicht auf Hardware geprüft.

## Wo im Code?

- [app/src/events/events.h](../app/src/events/events.h) – Nachrichtentypen, Tabelle der Kanäle
- [app/src/events/events.c](../app/src/events/events.c) – `ZBUS_CHAN_DEFINE` je Kanal
- Beobachter: [app_sm.c](../app/src/app/app_sm.c), [sensor_common.c](../app/src/sensors/sensor_common.c),
  [adv.c](../app/src/ble/adv.c), [ble_core.c](../app/src/ble/ble_core.c),
  [gatt.c](../app/src/ble/gatt.c), [device_settings.c](../app/src/ble/device_settings.c),
  [datalog.c](../app/src/datalog/datalog.c), [battery.c](../app/src/power/battery.c),
  [fota.c](../app/src/fota/fota.c)
