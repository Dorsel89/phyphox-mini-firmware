# Architektur

Die Firmware besteht aus Modulen, die nur über **zbus-Kanäle** miteinander sprechen. Ein Modul sendet
eine Nachricht auf einen Kanal. Jedes Modul, das sich dafür interessiert, hört auf dem Kanal mit.
So muss das Bluetooth-Modul die Sensoren nicht kennen und die Sensoren nicht das Bluetooth-Modul.

## Modulübersicht

Alle Pfeile gibt es im Code. Das FOTA-Modul hört auf `app_state_chan` mit (durchgezogener Pfeil) und liest
`battery_chan` nur bei Bedarf mit `zbus_chan_read()` (gepunkteter Pfeil), es hört dort nicht mit. Die Beschriftung der Kanäle ist die Liste aus
[events.h](../app/src/events/events.h), siehe auch [Events](events.md).

```mermaid
flowchart LR
    subgraph BLE["ble/ (Bluetooth)"]
        CORE["ble_core.c<br>Verbindung, Batterie"]
        GATT["gatt.c<br>GATT-Tabelle, Notify"]
        ADV["adv.c<br>Advertising + BTHome"]
        PAR["device_settings.c<br>Verbindungsparameter, Name"]
    end
    subgraph BUS["zbus-Kanäle"]
        CONN[(conn_state_chan)]
        REQ[(run_req_chan)]
        CTRL[(run_ctrl_chan)]
        STATE[(app_state_chan)]
        CFG[(sensor_cfg_chan)]
        DATA[(sensor_data_chan)]
        DLC[(datalog_cmd_chan)]
        BTH[(bthome_chan)]
        BAT[(battery_chan)]
        TIME[(time_sync_chan)]
        MCTL[(motion_ctrl_chan)]
        MQ[["motion_q (k_msgq)"]]
    end
    SM["app/<br>Zustandsautomat (SMF)"]
    SENS["sensors/<br>sensor_common + Module<br>bmp581, lsm6dsr, hdc1080, stcc4"]
    LOG["datalog/<br>Datenlogger"]
    PWR["power/<br>Batterie"]
    FOTA["fota/"]

    CORE --> CONN
    CONN --> SM
    CONN --> SENS
    CONN --> PAR
    GATT --> REQ --> SM
    SM --> CTRL --> SENS
    SM --> STATE --> ADV
    GATT --> CFG
    CFG --> SENS
    CFG --> PAR
    SENS --> DATA --> GATT
    GATT --> DLC
    DLC --> LOG
    GATT --> TIME --> LOG
    LOG --> BTH
    BTH --> ADV
    BTH --> SM
    PWR --> BAT
    BAT --> CORE
    STATE --> FOTA
    BAT -.-> FOTA
    CONN --> LOG
    LOG --> MCTL --> SENS
    SENS --> MQ --> LOG
    CONN --> PWR
    CTRL --> LOG
```

Zwei Dinge sind im Diagramm vereinfacht. Die Sensor-Module hängen nicht selbst an zbus: Nur
`sensor_common.c` hört auf den Kanälen, die Module melden ihre Pakete über
`phyfob_sensor_publish()`. Und `device_settings.c` (Verbindungsparameter) hört auf `conn_state_chan` und
`sensor_cfg_chan`, weil die Parameter vom Sensorbedarf abhängen.

## Ordnerstruktur

```text
phyphox-mini-firmware/
├── west.yml                  Workspace-Manifest (NCS-Version gepinnt)
├── app/                      die Anwendung
│   ├── CMakeLists.txt, Kconfig, prj.conf, VERSION
│   ├── overlays/debug.conf   Zusatz für Debug-Builds (RTT-Logging)
│   ├── sysbuild/             Konfiguration für MCUboot (mcuboot.conf)
│   └── src/
│       ├── main.c            nur Start-Meldung, alles andere läuft über SYS_INIT
│       ├── events/           zbus-Kanäle und Nachrichtentypen
│       ├── app/              Zustandsautomat, Zeitbasis, Settings
│       ├── ble/              GATT, Advertising, BTHome, Verbindungsparameter, Name
│       ├── sensors/          sensor_common + je Sensor ein Ordner
│       ├── datalog/          Datenlogger (Umwelt und Bewegung)
│       ├── power/            Batterie
│       └── fota/             Firmware-Update
├── boards/phyphox/phyfob/    Board-Definition (Devicetree, Defconfig)
├── drivers/                  eigene Zephyr-Treiber (STCC4)
├── include/                  Header der eigenen Treiber
├── dts/bindings/             Devicetree-Bindings
├── zephyr/module.yml         macht das Repository zu einem Zephyr-Modul
├── tools/                    Skripte (Umgebung, Doku, Experimente prüfen, Strommessung)
├── tests/                    Python-Tests über BLE (bleak)
└── docs/                     diese Dokumentation
```

!!! note "Altlasten im Wurzelordner"
    Dateien der Firmware v1 (`src/`, `prj*.conf`, `CMakeLists.txt`, `Kconfig`, `sysbuild*`, `pm_static.yml`,
    `flash.bat`) liegen noch im Wurzelordner. v2 benutzt sie nicht mehr (Stand laut Arbeitsplan).

Jedes Modul hat einen eigenen Ordner mit `CMakeLists.txt` und `Kconfig`. Header werden als
`"<modul>/<header>.h"` eingebunden (`target_include_directories(app PRIVATE src)` in
[app/CMakeLists.txt](../app/CMakeLists.txt)).

## Start des Systems

Es gibt kein Hauptprogramm, das alles aufruft. Jedes Modul startet sich selbst mit `SYS_INIT(...)`
und einer Priorität aus seiner Kconfig. Kleinere Zahlen starten früher:

| Priorität | Modul | Kconfig |
|-----------|-------|---------|
| 10 | Zustandsautomat | `PHYFOB_APP_INIT_PRIORITY` |
| 20 | Settings laden | `PHYFOB_SETTINGS_INIT_PRIORITY` |
| 50 | Sensor-Work-Queue | `PHYFOB_SENSORS_INIT_PRIORITY` |
| 60 | Datalogger | `PHYFOB_DATALOG_INIT_PRIORITY` |
| 70 | Batteriemessung | `PHYFOB_BATTERY_INIT_PRIORITY` |
| 80 | Firmware-Update (nur im Build mit Bootloader) | `PHYFOB_FOTA_INIT_PRIORITY` |
| 90 | Bluetooth | `PHYFOB_BLE_INIT_PRIORITY` |

Bluetooth startet zuletzt. Wenn es „bereit“ meldet, beginnt das Advertising. Dann müssen alle anderen
Module bereits zuhören. Die Sensoren werden auf ihrer Work Queue initialisiert, damit ein langsamer
Sensor das Advertising nicht verzögert.

## Was passiert, wenn phyphox auf ▶ drückt?

Vorher hat phyphox schon die Sensoren konfiguriert: Jeder Config-Write läuft über `cfg_write()` in
`gatt.c`, wird von `phyfob_sensor_merge_config()` geprüft und als `sensor_cfg_chan` veröffentlicht.
`sensor_common.c` reiht daraufhin `apply_config()` des Sensors ein. Danach schreibt phyphox den Start
auf die Run-Control-Characteristic `cddf0004`:

```mermaid
sequenceDiagram
    participant P as phyphox (Handy)
    participant G as gatt.c<br>(Bluetooth-Thread)
    participant Z as zbus
    participant S as app_sm.c<br>(System-Work-Queue)
    participant C as sensor_common.c<br>(Sensor-Work-Queue)
    participant M as Sensor-Modul

    P->>G: GATT-Write cddf0004 = 0x01
    G->>Z: pub run_req_chan {cmd = 0x01}
    Z-->>S: Listener run_req_cb: Event einreihen, Work auslösen
    Note over S: Zustand CONNECTED + START<br>wechselt nach MEASURING
    S->>S: app_time_set_t0(k_uptime_ticks())
    S->>Z: pub app_state_chan {MEASURING}
    S->>Z: pub run_ctrl_chan {running = true, t0}
    Z-->>C: Listener run_ctrl_cb: run_work einreihen
    C->>M: run_work_handler: ops->run_started()
    C->>C: running = 1 (jetzt dürfen Pakete raus)
    loop jede Messung (Work Item oder Interrupt des Sensors)
        M->>C: phyfob_sensor_publish(stream, buf, len)
        C->>Z: pub sensor_data_chan {stream, buf, len}
        Z-->>G: Listener sensor_data_cb
        G->>P: ble_gatt_notify() → Notification
    end
```

Schritt für Schritt:

1. **Write.** `run_ctrl_write()` in [gatt.c](../app/src/ble/gatt.c) liest das erste Byte (den Befehl) und
   veröffentlicht es als `run_req_msg`. Enthält der 17-Byte-Frame von phyphox eine plausible Systemzeit, geht sie vorher als
   `time_sync_msg` auf `time_sync_chan` an den Datalogger ([Datalogger, Zeit](module/datalog.md#zeit)). Eine Logik gibt es dort nicht.
2. **Zustandsautomat.** Der Listener `run_req_cb` in [app_sm.c](../app/src/app/app_sm.c) reiht ein Event
   in eine Queue und löst ein Work Item aus. Das Work Item läuft auf der System-Work-Queue. Im Zustand
   `CONNECTED` führt `START` nach `MEASURING`. `measuring_entry()` setzt Zeit null und veröffentlicht
   `run_ctrl_chan`. Siehe [Zustandsautomat](zustandsautomat.md).
3. **Sensoren.** `run_ctrl_cb` in [sensor_common.c](../app/src/sensors/sensor_common.c) reiht
   `run_work` auf der Sensor-Work-Queue ein. `run_work_handler` ruft bei jedem Sensor `run_started()` auf
   (halbvolle Pakete verwerfen) und setzt erst dann `running`. So enthält das erste Paket nur Messwerte
   nach Zeit null.
4. **Messwerte.** Ein Sensor ruft `phyfob_sensor_publish()` auf. Die Funktion verwirft das Paket, solange
   nicht gemessen wird, sonst veröffentlicht sie `sensor_data_chan`.
5. **Notify.** `sensor_data_cb` in `gatt.c` ruft `ble_gatt_notify()` mit `K_NO_WAIT`. Ist kein
   Sendeplatz frei, wird das Paket verworfen und gezählt (Flusskontrolle, siehe [Bluetooth](module/ble.md)).

Der Weg zurück: `0x02` („clear“) führt von `MEASURING` nach `CONNECTED`. `measuring_exit()` veröffentlicht
`run_ctrl_chan` mit `running = false`. Ein Verbindungsabbruch hat dieselbe Wirkung und schaltet
zusätzlich alle Sensoren aus.

## Wo im Code?

- [app/src/events/events.h](../app/src/events/events.h), [events.c](../app/src/events/events.c) – Kanäle
- [app/src/app/app_sm.c](../app/src/app/app_sm.c) – Zustandsautomat
- [app/src/ble/gatt.c](../app/src/ble/gatt.c) – GATT und Notify
- [app/src/sensors/sensor_common.c](../app/src/sensors/sensor_common.c) – Sensor-Work-Queue, Gating
- [app/src/main.c](../app/src/main.c), [app/CMakeLists.txt](../app/CMakeLists.txt) – Start und Module
