# Zustandsautomat

Der Gerätezustand steckt in einem Zustandsautomaten mit dem **State Machine Framework (SMF)** von Zephyr.
Er ist hierarchisch: `ADVERTISING` und `LINK` sind Oberzustände (Parents). Ein Ereignis, das der Unterzustand
nicht behandelt, geht an den Oberzustand weiter. Damit muss „Verbindung steht“ nur einmal geschrieben werden und
gilt für alle drei Advertising-Zustände.

## Diagramm

```mermaid
stateDiagram-v2
    [*] --> BOOT
    BOOT --> ADVERTISING : Bluetooth bereit

    state ADVERTISING {
        [*] --> ADV_IDLE
        ADV_IDLE --> ADV_BTHOME : neue BTHome-Werte
        ADV_BTHOME --> ADV_BTHOME : neue Werte, Burst beginnt neu
        ADV_BTHOME --> ADV_IDLE : Timeout oder BTHome aus
        ADV_FAST --> ADV_IDLE : Timeout
    }

    state LINK {
        [*] --> CONNECTED
        CONNECTED --> MEASURING : Start 0x01
        MEASURING --> CONNECTED : Clear 0x02
    }

    ADVERTISING --> LINK : Verbindung steht
    LINK --> ADVERTISING : Verbindung getrennt, weiter mit ADV_FAST
```

Genauer, als Mermaid es zeichnen kann: Beim Start geht `BOOT` direkt nach `ADV_IDLE`. Nach dem Ende einer Verbindung
und nach einem fehlgeschlagenen Verbindungsversuch geht es nach `ADV_FAST` (nicht nach `ADV_IDLE`).

| Von | Ereignis | Nach |
|-----|----------|------|
| `BOOT` | Bluetooth bereit (erste Meldung „nicht verbunden“) | `ADV_IDLE` |
| `ADV_IDLE`, `ADV_FAST`, `ADV_BTHOME` | Verbindung steht | `CONNECTED` |
| `ADV_IDLE`, `ADV_FAST`, `ADV_BTHOME` | „nicht verbunden“ (Verbindungsversuch gescheitert) | `ADV_FAST` |
| `ADV_IDLE` | BTHome-Werte vorhanden | `ADV_BTHOME` |
| `ADV_FAST` | Timeout (`PHYFOB_ADV_FAST_SECONDS`, Standard 10 s) | `ADV_IDLE` |
| `ADV_BTHOME` | Timeout (`PHYFOB_BTHOME_BURST_SECONDS`, Standard 10 s) | `ADV_IDLE` |
| `ADV_BTHOME` | neue BTHome-Werte | `ADV_BTHOME` (Burst beginnt neu) |
| `ADV_BTHOME` | BTHome aus (Maske 0) | `ADV_IDLE` |
| `CONNECTED` | Run-Request `0x01` (start) | `MEASURING` |
| `MEASURING` | Run-Request `0x02` (clear) | `CONNECTED` |
| `CONNECTED`, `MEASURING` | Verbindung getrennt | `ADV_FAST` |

## Zustände

**BOOT.** Der Zustand beim Einschalten. Der Automat wartet, bis der Bluetooth-Stack bereit ist.
`ble_core.c` meldet das, indem es einmal „nicht verbunden“ auf `conn_state_chan` veröffentlicht.

**ADVERTISING.** Oberzustand der drei Advertising-Zustände. Er behandelt das, was für alle gilt:
Kommt eine Verbindung, geht es nach `CONNECTED`. Kommt „nicht verbunden“, ist ein Verbindungsversuch
gescheitert und der Stack hat das Advertising dafür beendet. Dann beginnt `ADV_FAST` neu.

**ADV_IDLE.** Ruhezustand: verbindbares Advertising mit 2 s Intervall. Die Knopfzelle sieht diesen Zustand den
größten Teil ihres Lebens. Beim Eintritt wird `APP_STATE_ADV_IDLE` veröffentlicht, und `adv.c` startet das
Advertising entsprechend.

**ADV_FAST.** Schnelles Advertising (50 ms) für eine kurze Zeit nach dem Trennen. Ein Handy, das sich
wieder verbinden will, findet das Gerät sofort. BTHome-Werte, die in dieser Zeit eintreffen, werden übersprungen,
weil ein Burst das Zeitfenster verkürzen würde. Der nächste Datensatz bringt neue Werte.

**ADV_BTHOME.** Ein Burst: Die Advertising-Pakete tragen einige Sekunden lang Sensorwerte (BTHome v2),
damit Empfänger ohne Verbindung sie lesen. Neue Werte starten den Burst neu, „aus“ beendet ihn.

**LINK.** Oberzustand von `CONNECTED` und `MEASURING`. Er behandelt „Verbindung getrennt“ für beide und
geht nach `ADV_FAST`. Dieses Ereignis behandelt `MEASURING` nicht selbst. Die Austrittsfunktion von `MEASURING`
läuft aber trotzdem, siehe unten.

**CONNECTED.** Ein Handy ist verbunden, es wird nicht gemessen. Hier konfiguriert phyphox die Sensoren.
Nur aus diesem Zustand führt der Start-Befehl in die Messung.

**MEASURING.** Es wird gemessen. Beim Eintritt setzt der Automat Zeit null (`app_time_set_t0()`), veröffentlicht
`APP_STATE_MEASURING` und `run_ctrl_chan` mit `running = true`. Beim Austritt veröffentlicht er `running = false`.
Das geschieht auch, wenn die Verbindung mitten in der Messung abbricht.

## Regeln für Run-Control

phyphox schreibt die Befehle auf die Characteristic `cddf0004`. Der Automat wendet diese Regeln an
(wie in v1):

- **Start (`0x01`) gilt nur im Zustand `CONNECTED`.** In jedem anderen Zustand hat er keine Wirkung.
- **Ein zweiter Start während der Messung wird ignoriert.** Zeit null bleibt, wo sie ist.
- **Nur Clear (`0x02`) beendet eine Messung.** Danach ist der Automat wieder in `CONNECTED` und ein neuer Start
  ist möglich. Clear in `CONNECTED` bewirkt nichts.
- **Pause (`0x00`) und Sync (`0xFF`) haben keine Wirkung.** Der Automat behandelt sie nicht.
- **Verbindungsende beendet die Messung.** Alle Sensoren werden ausgeschaltet (`sensor_common.c` hört auf
  `conn_state_chan`), die nächste Verbindung beginnt in `CONNECTED`.

## Technik

- **Ereignisse** kommen nur über zbus (`conn_state_chan`, `run_req_chan`, `bthome_chan`) und aus einem internen
  Timeout. Die Listener (siehe [Events](events.md)) reihen sie nur in eine Queue (`k_msgq`, 8 Einträge) ein.
- Der Automat selbst läuft auf der **System-Work-Queue**, ein Ereignis nach dem anderen (`sm_work_handler`).
  Zustandsfunktionen brauchen deshalb keine Sperren.
- Die Zeitüberschreitungen von `ADV_FAST` und `ADV_BTHOME` kommen von einem `k_work_delayable`.
  Es wird beim Verlassen des Zustands abgebrochen.
- Der Automat sagt dem Rest der Firmware, was zu tun ist: `app_state_chan` (Advertising folgt)
  und `run_ctrl_chan` (Sensoren folgen).

!!! note "Noch offen"
    Der Arbeitsplan (Schritt B2) verlangt Unit-Tests für alle Übergänge auf `native_sim`. Die Tests
    stehen in `tests/unit/app_sm` (16 Tests). Gelaufen sind sie am Board (A50, 11. November 2026, alle
    bestanden), nicht auf `native_sim`. Der Plan nennt außerdem einen optionalen Unterzustand
    `READOUT` für das Auslesen des Datalogs. Er ist nicht umgesetzt.

## Zweiter Automat: Bewegungsaufnahme

Wann eine Bewegungsaufnahme des Datenloggers beginnt und endet, entscheidet ein eigener, kleiner SMF-Automat in
[motionlog_sm.c](../app/src/datalog/motionlog_sm.c) mit den Zuständen Leerlauf, vorbereitet, Startverzögerung und nimmt auf.
Er läuft auf der Datalog-Work-Queue, nicht auf der System-Work-Queue, und ist vom Gerätezustand oben unabhängig: Er sieht nur
Verbindung ja/nein, die Befehle `0x05`/`0x00` und seine Zeitgeber. Übergänge: [Datalogger, Zustandsautomat](module/datalog.md#zustandsautomat),
Unit-Tests in `tests/unit/motionlog_sm` (mit Attrappen für die Aktionen).

## Wo im Code?

- [app/src/app/app_sm.c](../app/src/app/app_sm.c) – Zustände, Übergänge, Listener
- [app/src/app/app_time.c](../app/src/app/app_time.c), [app_time.h](../app/src/app/app_time.h) – Zeit null
- [app/src/app/Kconfig](../app/src/app/Kconfig) – `PHYFOB_ADV_FAST_SECONDS`, `PHYFOB_BTHOME_BURST_SECONDS`
- [app/src/ble/adv.c](../app/src/ble/adv.c) – folgt dem Zustand beim Advertising
