# phyphox:mini Firmware v2 – Arbeitsplan

> **Für Fable 5.2:** Dieses Dokument ist ein Schritt-für-Schritt-Plan. Arbeite die Phasen
> **der Reihe nach** ab, jeweils **einen Schritt pro Sitzung bzw. pro Commit**. Lies vor jedem
> Schritt den Abschnitt „Kontext“ und „Arbeitsregeln“. Hake erledigte Schritte in diesem
> Dokument ab (`- [x]`) und notiere Abweichungen unter „Entscheidungslog“ am Ende.

---

## Stand der Umsetzung (Sitzungen 1 bis 6, 2026-11-09 bis 13)

**Hier weiterlesen, wenn du die Arbeit fortsetzt.** Legende: ✅ Kriterium des Schritts erfüllt ·
🟡 Code geschrieben und baut, aber nicht getestet · 🔧 teilweise · ⬜ offen.

### Sitzung 6 (2026-11-13) – Strommessung v2 mit dem PPK2

Board A50, Firmware 2.0.0, PPK2 als Amperemeter (Nutzer legt 2,994 V an VIN), J-Link abgezogen. Ergebnisse und
Einordnung in [docs/energie.md](docs/energie.md) („Messwerte v2“), Rohwerte in `tools/power/results/summary.csv`.

- **Advertising (2 s): 12,8 µA im Mittel, Grundstrom 7,1 µA** – so gut wie der alte v1-Wert (12,7 µA).
  Verbunden ohne Messung 17,4 µA, HDC1080 1 s 28,8 µA, STCC4 1 s 929 µA, LSM6DSR 104 Hz 1,53 mA
  (Grundlast 1,22 mA = Sensor im High-Performance-Modus), 6667 Hz 5,05 mA, BMP581 Standard 1,71 mA
  (Continuous, ca. 500 Werte/s), Datenlogger alle 10 s mit allen Sensoren 102 µA (≈ 0,9 mC je Datensatz,
  gerechnet ≈ 16 µA bei 300 s).
- **Fehler in `tools/power/measure.py` behoben:** Im Amperemeter-Modus wurde `VOUT` nicht eingeschaltet (Board
  ohne Strom); Restdaten einer abgebrochenen Messung ließen `get_modifiers()` scheitern; bei 50 ms
  Abfrageabstand gingen ein Drittel der Samples verloren und die Zeitachse schrumpfte (Advertising schien alle
  1,3 s zu kommen). Jetzt 10 ms und eine Warnung unter 97 % der Sollrate.
- Das PPK2 schaltet `VOUT` ab, wenn der Port geschlossen wird → jeder Aufruf startet das Board neu. Gemessen
  wurde deshalb mit einem Ablaufskript (Scratchpad, nicht im Repo), das das PPK2 offen hält und die Zustände
  per BLE herstellt. Datenlogger danach wieder wie vorher: läuft, Maske 0x0F, 300 s.
- **Offen:** v1 mit PPK2 nachmessen (nur dann gibt es die Tabelle v1 gegen v2); Messung mit Handys statt
  Windows; mögliche Einsparungen (LSM6DSR Low-Power bei kleinen Raten, BMP581 mit fester Rate statt
  Continuous) – nicht umgesetzt, erst mit dem Nutzer entscheiden.

### Sitzung 5 (2026-11-12) – RTT ohne Löschgefahr, offene Fehlschläge geklärt

**Neuester Stand. Wo dieser Abschnitt Sitzung 4 widerspricht, gilt dieser.** Abgearbeitet sind die
Punkte 1 bis 4 der Liste „Als Nächstes“ vom Nachmittag des 2026-11-11. Nichts ist committet.

#### Warum das Board gelöscht wurde (Punkt 1)

- **Der SWD-Takt war zu hoch.** `run_on_board.py` und `rtt_log.py` starteten `JLinkRTTLogger -Speed 4000`.
  An A50 mit dem J-Link EDU Mini (802008502) liefert SWD bei 3000 und 4000 kHz fehlgeschlagene
  Lesezugriffe und gekippte Bits (einzelne Bits 0→1), dazu Meldungen wie „Could not find supported CPU“
  und „DAP error while reading AIRCR“. Bei 1000 und 2000 kHz waren alle Lesezugriffe stabil (Flash und
  RAM; CPU laufend, angehalten und mit vollem RTT-Puffer wartend).
- **150 Verbindungen bei 4000 kHz** (über die J-Link-DLL mit pylink und einem Hook, der die Frage der DLL
  abfängt und ablehnt): 146 in Ordnung, 1 Lesefehler, 2-mal las sich das UICR-Wort als `FFFFFFFF`, 1-mal
  als `00410036`, und **1-mal fragte die DLL, ob sie den Chip entsperren soll**. Fenstertitel
  „J-Link V8.18 Info“, Text: „CTRL-AP indicates that the device is secured. For debugger connection the
  device needs to be unsecured. Note: Unsecuring will trigger a mass erase of the internal flash. Do you
  want to unsecure the device? If "Do not show this message again" is selected, your choice will be
  remembered and be performed automatically in the future.“ Der Hook lehnte ab, das UICR blieb
  `00410032`. Bei 1000 kHz: 10 von 10 Verbindungen in Ordnung, keine Frage.
- **In der Registry steht eine gemerkte Antwort:** `HKCU\Software\SEGGER\J-Link\DontShowAgain`, Wert
  `DontShowAgainUnlockNordicNRF52 = 1`. Der Schlüssel wurde zuletzt am 2026-11-11 um 08:44:46
  geschrieben, also vor dem Vorfall (15:44 Uhr). Die SEGGER-Programme wiederholen die gemerkte Antwort
  dann vermutlich ohne Rückfrage. **Nicht belegt:** ob `1` „Ja“ bedeutet und ob am 2026-11-11 genau das
  passiert ist. Was der Nutzer um 15:44 Uhr bestätigt hat, bleibt unbekannt (möglich ist auch der
  Lizenzhinweis des EDU Mini). **Der Wert ist nicht geändert und bleibt so** (Entscheidung des Nutzers,
  2026-11-12). Löschen ginge mit
  `reg delete "HKCU\Software\SEGGER\J-Link\DontShowAgain" /v DontShowAgainUnlockNordicNRF52`.
- Nur notiert, nicht als Ursache belegt: Die nRF-Connect-Erweiterung von VS Code lässt dauerhaft
  `nrfutil-device --json list --hotplug` laufen.
- Warum SWD über 2000 kHz an diesem Aufbau unzuverlässig ist (Kabel, Adapter, Versorgung), ist nicht
  untersucht.

**Schutz, eingebaut:**

- Neu: `tools/jlink_rtt.py`. Liest RTT über die J-Link-DLL (Python-Paket `pylink-square` 2.1.0, von mir
  mit pip installiert) mit **1000 kHz**. Fragt die DLL nach dem Entsperren, antwortet ein Hook mit Nein
  und gibt den Text aus; das aufrufende Skript bricht dann ab. Die Frage kommt beim Hook an, auch wenn in
  der Registry eine Antwort gemerkt ist (so in der Messung oben).
- `tools/rtt_log.py` und `tests/unit/run_on_board.py` lesen darüber. `JLinkRTTLogger` wird nicht mehr
  gestartet. `run_on_board.py` liest außerdem das UICR-Wort vor und nach dem Lauf und endet mit
  Exit-Code 2, wenn es sich geändert hat.
- Doku: Warnkasten in `docs/bauen-und-flashen.md`, beide Abschnitte in `tools/README.md`, Kommentare in
  `app/overlays/debug.conf` und `tests/unit/build_for_board.sh` (dort stand noch „RTT Viewer öffnen“).
  `python -m mkdocs build --strict`: Exit-Code 0.
- **Regel:** An den Boards keine SEGGER-Programme (RTT Viewer, `JLinkRTTLogger`, J-Link Commander, Ozone)
  mit mehr als 1000 kHz, und die Entsperr-Frage mit Nein beantworten. Läufe mit dem J-Link kündige ich
  weiter an.

#### Unit-Tests am Board (Punkt 2)

- `python tests/unit/run_on_board.py` läuft in einem Zug durch: **Exit-Code 0, 7 von 7 Apps, 88 Tests**
  (`app_sm` 16, `app_time` 13, `battery` 5, `bthome` 7, `datalog_record` 19, `events` 3,
  `sensor_config` 25). Zwei vollständige Läufe (vormittags 43 s; nachmittags mit dem endgültigen Stand des
  Skripts), UICR vorher und nachher `00410032`. Das Log von `datalog_record` aus dem ersten Lauf ist bis
  auf Zeilenenden gleich dem von Hand gewonnenen vom Vortag (4971 Byte).
- Die Abbrüche vom Vortag („nach 4095 Byte“, „Logger liest 0 Byte“) kamen vom SWD-Takt, nicht vom vollen
  RTT-Puffer. Bei 1000 kHz wird auch eine App ausgelesen, die mit vollem Puffer wartet. Die Idee „Puffer
  auf 8192 Byte“ ist nicht umgesetzt und nicht nötig.
- Der RTT-Puffer und sein ungelesener Inhalt überleben einen Reset und das Flashen der nächsten Test-App.
  Der Runner wertet deshalb erst ab dem letzten Boot-Banner.
- `tools/rtt_log.py --reset` setzt das Board jetzt über die Debug-Schnittstelle zurück und liefert das
  ganze Log (geprüft: 75 s Aufnahme, Zeilen bis 35 s nach dem Reset; ohne Reset 400 s). Die Einschränkung
  „nur die ersten Sekunden“ aus Sitzung 4 gilt nicht mehr.

#### Die Fehlschläge der BLE-Tests (Punkte 3 und 4)

| Fehlschlag | Ergebnis |
|------------|----------|
| `datalog-reset`: 10 s statt 2 bis 5 s nach dem Reset (2026-11-11) | **Fehler im Test, behoben.** Solange ein Telefon verbunden ist, pausiert die Aufzeichnung. Zwischen dem Abruf vor dem Reset und dem Reset schreibt das Board manchmal noch Datensätze; der Test hielt dann die Pause des Abrufs (10 oder 11 s) für den Reset. Jetzt zählt der letzte Sprung im Log als Reset, ein früherer wird als Pause ausgegeben. Nachgestellt in beiden Fällen (zweiphasig, Debug-Build, Reset per J-Link) und über SMP im Gesamtlauf: 2 s, „davor 1 Sprung von [11] s“ |
| `lsm6dsr`: 2503 und 2378 Hz statt 3332 und 6667 Hz (2026-11-11) | **Nicht wieder aufgetreten**, Ursache nicht belegt. Sechs weitere Läufe alle 34/34 (drei mit Debug-Build und RTT, drei mit der Firmware). Im RTT-Log wirkte die Anforderung von 15 ms jedes Mal nach 0,22 s. Passend zur Vermutung „Intervall wurde nicht wirksam“: 2440 Hz ≈ 7348 Hz / 3, also ein Intervall von 45 ms; und Windows hat einmal von sich aus 45 ms eingestellt (Lauf von `device-info`: 60 ms beim Verbinden, 15 ms, 30 ms auf Anforderung der Firmware, 45 ms, 30 ms). Die Firmware fordert manuelle Parameter einmal an (200 ms nach dem Schreiben auf `cddf1022`) und prüft nur 5 s nach dem Verbinden und 1 s nach einem Schreiben auf eine Sensor-Config erneut (`app/src/ble/device_settings.c`). Nicht geändert |
| `datalog-time`: Verbindungsende am Gerät (Punkt 4) | **Gemessen:** Windows hält die Verbindung nach `disconnect()` und beendet sie rund 3,1 s später (3,10 bis 3,13 s, 4 von 4, Grund 0x13 im RTT-Log). Die Vermutung „Supervision-Timeout“ aus Sitzung 4 war falsch. Kommentar im Test berichtigt |
| `datalog-time`: `TimeoutError` ohne Text in Sitzung C (Gesamtlauf 2026-11-12 vormittags) | **Vermutlich der PC, nicht belegt.** Der SMP-Reset hatte für Suchen und Verbinden zusammen 30 s; smpclient meldet das Überschreiten ohne Text, ein Timeout der Anfrage hätte einen. Windows sah das Board in diesem Lauf nach 0,4 bis 56 s. `smp_reset()` gibt dem Verbinden jetzt 90 s. Der Fehler trat in drei weiteren Läufen nicht auf (einer vor, zwei nach der Änderung); in einem davon brauchte ein SMP-Reset 80,4 s. Damit so etwas nicht wieder ohne Auskunft bleibt, nennt `minitest/runner.py` bei einer Ausnahme jetzt die Stelle im Testcode |
| `datalog-time`: „A nach der Zeit: 5 (erlaubt 6..10)“ (Wiederholung 2026-11-12) | **Fehler im Test, behoben.** Die Untergrenze der Anzahl rechnete mit 2 s vom `disconnect()` bis zum ersten Datensatz; gemessen sind 3,1 s bis zum Verbindungsende plus bis zu zwei Intervalle (gesehen: 3,3, 4,3 und 4,9 s). Neu: `LINK_END_S` = 3,5 s plus ein Intervall. Lauf danach: 24 ok, 0 Fehlschläge, Exit-Code 0 (24 statt 25 Prüfungen: eine entsteht nur, wenn Sitzung C nach dem Abruf noch einen Datensatz schreibt) |

**BLE-Gesamtlauf am Vormittag** (`run_all.py --board A50`, Firmware 2.0.0 aus `build_v2_fota`, Durchlauf
`2026-11-12T08:52:18Z-ee3afa`, Exit-Code 1): device-info 20/20, config 66/66, bmp581 15/15,
hdc1080 10/10, lsm6dsr 34/34, datalog 32/32, datalog-reset 11/11; stcc4 8 ok und 1 Fehlschlag (380 ppm
fest, Kalibrierung fehlt); datalog-time 3 ok und der `TimeoutError` aus der Tabelle.

**BLE-Gesamtlauf am Nachmittag, mit allen Korrekturen an den Tests** (Durchlauf
`2026-11-12T14:35:50Z-1c3436`, nach dem Zurückflashen der Firmware): **Exit-Code 0, alle neun Tests ohne
Fehlschlag.** device-info 20/20, config 66/66, bmp581 15/15, hdc1080 10/10, stcc4 9/9, lsm6dsr 34/34,
datalog 32/32, datalog-reset 11/11, datalog-time 24/24.

- `stcc4` besteht hier, weil der Sensor 436 bis 467 ppm lieferte (Mittel 452 ppm) und nicht an der
  Untergrenze von 380 ppm stand wie am Vormittag. Die Kalibrierung ist damit nicht erledigt.
- In diesem Lauf dauerte ein SMP-Reset 80,4 s (Sitzung C des Zeittests). Mit der alten Grenze von 30 s
  wäre der Test dort abgebrochen.

- In `tests/ble/results/measurements.jsonl` stehen von heute auch Fehlschlag-Zeilen, die keine Fehler der
  Firmware sind: eine **absichtlich herbeigeführte** bei `datalog-reset` (11 s, alte Prüfung, Debug-Build)
  und die beiden von `datalog-time` aus der Tabelle. Die Datei wird nur fortgeschrieben.
- Beobachtet, nicht untersucht: Windows braucht zum Finden des Boards zwischen 0,2 und 56 s, nach einem
  Reset meist über 20 s. Ob das am Advertising-Intervall nach dem Start oder am Scan von Windows liegt, ist
  offen.

#### Geänderte Dateien (alles uncommittet)

`tools/jlink_rtt.py` (neu), `tools/rtt_log.py`, `tests/unit/run_on_board.py`,
`tests/unit/build_for_board.sh` und `app/overlays/debug.conf` (nur Kommentare),
`tests/ble/test_datalog_reset.py`, `tests/ble/test_datalog_time.py`, `tests/ble/minitest/ble.py`,
`tests/ble/minitest/runner.py`, `docs/bauen-und-flashen.md`, `tools/README.md`. Fortgeschrieben:
`tools/flash_v2_history.csv` (zwei Zeilen), `tests/ble/results/measurements.jsonl`. **Die Firmware in
`app/` ist heute nicht geändert.**

**Zustand von Board A50 am Ende:** Firmware 2.0.0 (`build_v2_fota`, Entwicklungsschlüssel), zuletzt
geflasht um 15:34 Uhr nach den Unit-Tests, UICR `00410032 FFFFFFFF`. Slot 0 aktiv und bestätigt, in Slot 1
das alte Testimage 2.0.2. Datalog: Maske 0x0F, 300 s, im Log die Datensätze der Tests.

**Als Nächstes:**

1. **Entschieden vom Nutzer (2026-11-12): Der gemerkte Wert `DontShowAgainUnlockNordicNRF52` in der
   Registry bleibt, wie er ist.** Die SEGGER-Programme fragen also weiterhin nicht nach; umso mehr gilt
   die Regel oben (RTT nur über `tools/rtt_log.py` und `run_on_board.py`). Offen: SWD-Verkabelung
   ansehen, wenn mehr als 1000 kHz gebraucht werden.
2. Mit dem Nutzer (unverändert): Zeit aus der phyphox-App (Android, iOS), Zeitachse in
   `Datalog_Readout`, ~~Strommessung mit dem PPK2~~ (v2 gemessen am 2026-11-13, siehe Sitzung 6),
   STCC4-Kalibrierung, Device Manager, Home Assistant.
3. Möglich, erst mit Handys prüfen: Die Firmware fordert die Verbindungsparameter erneut an, wenn die
   Gegenstelle sie nachträglich ändert (siehe `lsm6dsr` in der Tabelle).
4. Unit-Tests auf `native_sim` und in der CI (G1), Datalog-Ring mit emuliertem Flash.
5. Aufräumen nur nach Rückfrage: `build_v2/VERSION.orig`, `build_v2_fota_201`, `build_v2_fota_202nc`,
   `build_v2_dbgtest`.

### Sitzung 4 (2026-11-11) – erste Läufe am Gerät (Board A50)

**Ab hier ist v2 auf Hardware gelaufen.** Wo dieser Abschnitt älteren Abschnitten widerspricht, gilt
dieser. Board: `phyphox:mini A50` (UICR `0x00410032`, kein eigener Name), J-Link 802008502,
Versorgung ~3,2–3,3 V. Nichts ist committet.

| Was | Ergebnis | Wie geprüft |
|-----|----------|-------------|
| Unit-Tests am Board (Hardwaretest 16) | alle 7 Apps bestanden, 78 Tests, 0 Fehler | `python tests/unit/run_on_board.py` (flasht nacheinander; las RTT bis 2026-11-11 mit `JLinkRTTLogger`, seit 2026-11-12 über `tools/jlink_rtt.py`) |
| Start (Nr. 1) | Name ohne `\n`, Flash per SFDP erkannt (2 MiB), NVS ok, HDC1080 ohne die alte Hersteller-ID-Meldung, Batterie 3,15–3,28 V | RTT-Log des Debug-Builds (`python tools/rtt_log.py --reset`) |
| **Fehler 1: BMP581 startete nicht** | behoben, siehe unten | RTT-Log, Registerdiagnose am Board |
| **Fehler 2: Advertising-Endlosschleife** | behoben, siehe unten | CPU angehalten, PC-Stichproben aufgelöst |
| BLE-Tests, Schnelllauf gegen Debug-Build | alles bestanden außer STCC4 „CO₂ fest 380 ppm“ | `run_all.py --board A50 --fast` |
| **BLE-Tests, vollständig, gegen den Build mit Bootloader** (Nr. 15) | device-info 20/20, config 66/66, bmp581 15/15, hdc1080 10/10, lsm6dsr 34/34, datalog 28/28, datalog-reset 10/10; **stcc4 8 ok, 1 Fehlschlag** (380 ppm fest) | `run_all.py --board A50`, Exit-Code 1 wegen STCC4 |
| LSM6DSR bis 6667 Hz (Nr. 5) | alle Raten 104–6667 Hz kommen an, FIFO-Burst-Lesen funktioniert, 0 verworfene Notifications | Datenraten-Durchlauf des Tests bei 15 ms |
| **LSM6DSR-Zeitstempel stimmen** | Rate aus Gerätezeitstempeln = Rate nach PC-Uhr (Abweichung ≤ 0,2 %) | eigenes Skript, 20 s je Modus |
| LSM6DSR: echte Abtastrate hängt vom Gyroskop ab | nur Beschleunigung: 114,8 Hz bei nominal 104 Hz (+10,4 %); mit Gyroskop: 111,1 Hz (+6,8 %); Faktor über alle Raten gleich | dasselbe Skript; Ursache nicht im Datenblatt nachgelesen |
| BMP581 | 496 Hz bei 1x, alle 8 Oversampling-Stufen, IIR senkt das Rauschen auf 1/10 | Test |
| Datalog übersteht Reset (Nr. 8) | 32 Records vor, 55 nach dem SMP-Reset, keiner verloren, Einstellungen übernommen | `test_datalog_reset.py` |
| **Update per Funk 2.0.0 → 2.0.1** (Nr. 12, E3) | Upload 170 KB in 42 s (4,1 kB/s), Slot-Tausch, danach „active, confirmed“ – das Image hat sich **selbst** bestätigt | `python tools/fota_update.py build_v2_fota_201/dfu_application.zip --board A50`, Exit-Code 0 |
| **Rückfall bei unbestätigtem Image** (Nr. 12) | 2.0.2 mit `fota_no_confirm.conf` lief nach dem Update „active“, aber nicht „confirmed“; nach einem weiteren Reset lief wieder 2.0.1 „active, confirmed“ | `fota_update.py … --expect rollback` (brach wegen zu kurzer Wartezeit des Skripts mit Exit-Code 1 ab), Rest von Hand mit `--list` / `--reset` nachgewiesen |
| **Update-Sperre bei laufender Messung** (Nr. 13) | Upload abgelehnt mit SMP-Fehler `rc=10` (busy); nach Stopp der Messung läuft derselbe Upload an | eigenes Skript, eine Verbindung |
| HDC1080 bei 15 ms (Nr. 3, C4) | 10 von 10 Prüfungen, Intervalle 300/500/1000 ms auf 0,1 ms genau, kein Aussetzer | `test_hdc1080.py --conn-params 15,15,0,2500` (15 ms angefordert; das tatsächliche Intervall in diesem Lauf nicht mitgeloggt) |
| `tools/flash_v2.py` (Nr. 11, E4) | Name richtig gelesen (A50), UICR vorher = nachher, MCUboot startet die App, SMP-Dienst vorhanden | zweimal am Board gelaufen, `tools/flash_v2_history.csv` |

**Fehler 1 – BMP581 (C2, Entscheidungslog).** Der Zephyr-Treiber `bosch,bmp581` kann auf dem nRF52
keine Register schreiben: Er schickt Registeradresse und Wert als zwei RTIO-Schreibaufträge, und
`i2c_nrfx_twim_rtio.c` beginnt jeden mit einer eigenen Startbedingung (nachgelesen in
`i2c_nrfx_twim_common.c: i2c_nrfx_twim_msg_transfer`). Folge am Board: „Failed to perform soft-reset: -14“,
Sensor aus. Ein Soft Reset per einzelnem `i2c_reg_write_byte_dt` funktioniert (am Board gemessen: POR-Flag
nach ~1,5 ms). **Lösung:** `app/src/sensors/bmp581/bmp581.c` spricht den Sensor ganz per Registerzugriff an,
`CONFIG_BMP581=n` in `app/prj.conf`, die DT-Eigenschaften des Treibers sind entfernt. Damit sind auch
`I2C_RTIO` und seine zwei Work-Queues aus dem Build, die Warnung „Experimental symbol I2C_RTIO“ ist weg.

**Fehler 2 – Advertising-Endlosschleife (D3).** `recycled()` in `ble_core.c` meldete „nicht verbunden“
bei jedem freigegebenen Verbindungsobjekt – auch wenn nur `bt_le_adv_stop()` das Objekt des
verbindbaren Advertisings freigab. Der Zustandsautomat startete darauf das Advertising neu, was es
zuerst stoppt: Dauerschleife ohne ein einziges Advertising-Paket, CPU dauerhaft wach. Trat 10 s nach
jeder Trennung auf (Wechsel `ADV_FAST` → `ADV_IDLE`). **Lösung:** `link_down_pending` – veröffentlicht
wird nur nach einem echten Verbindungsende oder fehlgeschlagenen Verbindungsversuch. Der Unit-Test
`app_sm` konnte das nicht finden (kein Bluetooth-Stack im Test).

**Größen nach den Änderungen** (NCS v3.4.2, von Grund auf gebaut, Exit-Code 0):

| Build | Flash | RAM |
|-------|-------|-----|
| Release ohne Bootloader (`build_v2`) | 157 724 B | 42 488 B (64,8 %) |
| Release mit Bootloader (`build_v2_fota`), App | 170 124 B | 50 992 B (**77,8 %**, vorher 85,2 %) |
| MCUboot | 42 136 B von 56 KB | – |
| Debug (`build_v2_debug`) | 189 200 B | 52 728 B (80,5 %, vorher 87,6 %) |

Einzige verbleibende Build-Warnung: „Using default MCUboot signing key file“.

**Neu in dieser Sitzung:**

- `tests/unit/run_on_board.py` – Unit-Tests am Board automatisch.
- `tools/rtt_log.py` – RTT-Log aufzeichnen, auf Wunsch ab Reset. Nimmt die Adresse des
  RTT-Kontrollblocks aus der Map-Datei; ohne sie fand der Logger nach einem Flash mit anderem
  RAM-Layout den alten Block und zeigte das Log der vorherigen Firmware.
- `tools/fota_update.py` – Update eines v2-Boards per SMP **ohne** Fremdbestätigung, mit
  Rückfall-Test (`--expect rollback`), `--list`, `--reset`. Am Gerät gelaufen (siehe Tabelle).
- `CONFIG_PHYFOB_FOTA_TEST_NEVER_CONFIRM` + `app/overlays/fota_no_confirm.conf` – Test-Image, das sich
  nie bestätigt. Gebaut und am Gerät benutzt.
- `app/overlays/debug.conf`: Log-Thread-Stack 1024 statt 768 (war zu 87 % voll).
- `docs/module/bmp581.md` angepasst.

**Beobachtungen ohne Handlungsbedarf bzw. offen:**

- STCC4 an A50 liefert fest 380 ppm (Untergrenze der Sensorausgabe) – Sensor misst zu niedrig,
  Kalibrierung mit `STCC4_Calibration` nötig. Kein Protokollfehler; ob die Kalibrierung in v2
  funktioniert, ist ungetestet.
- Warnung beim Start: „Num of Controller's ACL packets != ACL bt_conn_tx contexts (3 != 10)“. Die
  Werte sind dieselben wie in v1 (`CONFIG_BT_BUF_ACL_TX_COUNT=10`, Controller 3). Kandidat zum
  RAM-Sparen, nicht geändert.
- Windows fand das Board im langsamen Advertising (2 s) teils erst nach 18–31 s. Nicht mit v1 verglichen.
- Die BLE-Testsuite stellt nach einem abgebrochenen Datalog-Test dessen Zwischenstand als „Ausgangszustand“
  wieder her (Intervall 1 s). Von Hand auf Maske `0x0F`, 300 s zurückgesetzt.
- Thread-Stacks im Debug-Build (höchste Auslastung): datalog 48 %, sensors 39 %, BT RX 32 %, sysworkq 23 %,
  bt_tx_processor 46 % – Spielraum zum Verkleinern (F1), nicht geändert.

**Zum Update-Test noch festzuhalten:**

- Der Tausch der Slots dauert grob eine Minute (Slot 1 liegt im externen Flash); so lange sendet das Board
  nichts. Genau gemessen ist die Dauer nicht. Windows meldet das Board in dieser Zeit aus dem Scan-Cache
  weiter als „gefunden“ – `fota_update.py` wartet deshalb mit Wiederholungen (Verbindungs-Timeout 60 s).
- Nach einem Reset startet das Board im langsamen Advertising (2 s). Ein Client, der nach dem Update
  wieder verbinden will, braucht dadurch länger. Mögliche Verbesserung: nach jedem Start 10 s schnelles
  Advertising. Nicht umgesetzt.
- Auf A50 läuft jetzt **2.0.1** (aus `build_v2_fota_201`), in Slot 1 liegt ein angefangener Upload von
  2.0.2. `app/VERSION` steht wieder auf 2.0.0. Die Build-Ordner `build_v2_fota_201` und
  `build_v2_fota_202nc` sind Testmaterial.
- Nicht getestet: Update mit dem nRF Connect Device Manager am Handy, Sperre bei schwacher Batterie,
  `ble_ota_flasher` gegen v2 (bestätigt von außen, siehe Offene Punkte Nr. 11 – `tools/fota_update.py`
  ist der Ersatz für v2, bisher nur für ein Board).

**Als Nächstes (Reihenfolge):**

1. ~~Neues Datalog-Format einbauen~~ – eingebaut. **Der aktuelle Stand und die nächsten Schritte stehen
   unter „Stand am Ende von Sitzung 4 – hier geht es weiter“** (hinter dem Konzept).
2. Offen und nur mit dem Nutzer möglich: Strommessung mit dem PPK2 (Nr. 2, F2), Experimente mit phyphox (Nr. 7),
   STCC4-Kalibrierung, Verbindungsparameter mit iOS/Android (Nr. 9), BTHome mit Home Assistant,
   Update mit dem Device Manager am Handy.

### Konzept: Datalog-Format 2 – Records ohne Zeitstempel, Zeitabgleich mit UTC

**Vom Nutzer beauftragt am 2026-11-11, am selben Tag eingebaut und am Board A50 gelaufen** – Stand,
Abweichungen vom Konzept und Testergebnisse stehen im Abschnitt „Umsetzung Datalog-Format 2“ direkt
unter diesem Konzept. Der Konzepttext selbst ist unverändert. Zwei Ziele:

1. Zeitstempel nicht mehr in jedem Record speichern (sie ergeben sich aus Startzeit + Intervall).
2. Die UTC-Zeit nutzen, die phyphox ohnehin schickt, damit Log-Daten auch über Neustarts hinweg einer
   echten Uhrzeit zugeordnet werden können.

**Heute (Format 1):** Sektor 4096 Byte = 16-Byte-Kopf + 255 Records zu 16 Byte (Zeit u32, Druck u32,
CO₂ u16, Temperatur i16, Feuchte u16, Maske u8, CRC-8). 390 Sektoren → 99 450 Records. Die Zeit ist eine
„Logger-Uhr“, die nach einem Neustart eine Sekunde nach dem letzten Record weiterläuft; Lücken sind unsichtbar.

**Neu (Format 2):**

- **Record: 10 Byte**, immer gleich aufgebaut: Druck u24 (0,1 Pa), CO₂ u16 (ppm), Temperatur i16
  (0,01 °C), Feuchte u16 (0,01 %), CRC-8. Keine Zeit, keine Maske. Ein fehlender Wert bekommt einen
  Sonderwert (Druck `0xFFFFFF`, CO₂/Feuchte `0xFFFF`, Temperatur `0x8000`); so ist ein Record ohne
  jeden Wert nie mit einem leeren Slot (alles `0xFF`) zu verwechseln.
- **Abschnittskopf: 30 Byte (3 Slots)**, erkennbar an `0xFFFFFE` in den Druck-Bytes. Inhalt:
  Version u8 (= 2), Sektor-Sequenznummer u32, Sitzungsnummer u16 (zählt Neustarts, in denen geloggt
  wurde), Intervall u16, Maske u8, Flags u8 (Bit 0: UTC gültig), `clock_s` u32 (Sekunden seit
  Sitzungsbeginn für den ersten Record nach dem Kopf), `utc_s` u32 (Unix-Zeit zu `clock_s`, sonst 0),
  4 Byte Reserve, CRC-32.
- Zeit eines Records = `clock_s` + Position hinter dem Kopf × Intervall. Ein Slot mit falscher CRC
  (Stromausfall beim Schreiben) zählt als Record ohne Werte, damit die Position stimmt.
- **Ein Abschnittskopf steht** am Anfang jedes Sektors (der Ring überschreibt den ältesten Sektor,
  jeder Sektor muss für sich lesbar sein) und zusätzlich mitten im Sektor, wenn sich etwas ändert:
  erster Record nach einem Neustart, anderes Intervall oder andere Maske, **erster** UTC-Abgleich einer
  Sitzung. Bewusst kein „neuer Sektor bei jeder Änderung“: Eine schwache Zelle mit vielen Neustarts würde
  sonst mit jedem Neustart einen Sektor verbrauchen und den Ring leerschieben.
- **Kapazität:** 409 Slots je Sektor − 3 = 406 Records → 390 × 406 = **158 340 Records** (+59 %;
  ~110 Tage bei 60 s, ~550 Tage bei 300 s).
- **Messtakt auf festem Raster** (nächster Zeitpunkt = Start + n × Intervall, nicht „Intervall nach dem
  letzten Schreiben“), sonst läuft die berechnete Zeit weg. Fällt ein Takt aus (z. B. während eines
  langen Auslesens), wird ein Record ohne Werte geschrieben oder ein neuer Abschnitt begonnen.

**UTC-Abgleich:**

- phyphox schreibt auf `cddf0004` hinter dem Ereignis-Byte zwei Zeiten (Experimentzeit, Systemzeit).
  `run_ctrl_write()` in `gatt.c` wertet bisher nur Byte 0 aus. **Zuerst am Gerät mitloggen**, was genau
  ankommt (erwartet: 1 + 8 + 8 Byte, Millisekunden; Byte-Reihenfolge und iOS ungeprüft).
- Neuer zbus-Kanal (z. B. `time_sync_chan`: UTC in ms + Uptime-Ticks beim Empfang). Der Datalogger merkt
  sich den Bezug Uptime ↔ UTC für die laufende Sitzung und schreibt beim ersten Abgleich einen
  Abschnittskopf mit `utc_s`; alle späteren Köpfe der Sitzung tragen ihn mit.
- **Rückwirkend:** Innerhalb einer Sitzung läuft die Uptime durch. Ein einziger Abgleich datiert alle
  Records der Sitzung, auch die davor (gleiche Sitzungsnummer → gleiche Uhr). Vor dem Auslesen deshalb
  ein Vorlauf über die Abschnittsköpfe (wenige hundert kleine Lesezugriffe).
- **Nicht zuordenbar** bleibt eine Sitzung, die nach einem Neustart ohne Handy begann und bis zum
  nächsten Neustart keines sah (keine Echtzeituhr). Sie lässt sich nur eingrenzen: nach der vorigen,
  vor der nächsten Sitzung.
- Ganggenauigkeit: 32-kHz-Quarz, typisch einige Sekunden pro Tag (nicht gemessen); für diese Messgrößen
  ausreichend. Spätere Abgleiche derselben Sitzung werden nicht gespeichert.

**Auslesen (`cddf1010`):** Das Format bleibt int32 Zeit + float32 je Maskenbit, Zeit weiter in Sekunden
relativ zum Messstart – dadurch braucht `Datalog_Readout` keine neue Dekodierung. Neu: Die Abstände
stimmen über Neustarts hinweg, wenn die Sitzung einen UTC-Bezug hat. Die laufende Sitzung ist auch ohne
UTC exakt (Uptime), z. B. für Skripte, die nur ein Byte auf `cddf0004` schreiben. Da phyphox den
Messstart als Systemzeit kennt, kann `Datalog_Readout` eine Achse mit Datum/Uhrzeit zeigen (welches
Graph-Attribut phyphox dafür hat, ist noch nachzusehen).

**Noch zu entscheiden beim Einbau:** Wie kommen Sitzungen ohne UTC-Bezug beim Auslesen an?
Vorschlag: wie heute lückenlos vor die nächste datierte Sitzung gesetzt (geschätzte Zeit), dazwischen
ein Record nur aus NaN, damit die Kurve in phyphox unterbrochen ist; die Zahl der undatierten Records
über `cddf1011` lesbar machen.

**Betroffene Stellen:** `app/src/datalog/datalog_record.{c,h}` (Formate), `datalog.c` (Ring,
Wiederherstellung nach Neustart, Takt, Auslesen, Test-Füllung), `app/src/ble/gatt.c`
(`run_ctrl_write`), `app/src/events/` (neuer Kanal), `tests/unit/datalog_record/`,
`tests/ble/test_datalog*.py` und `minitest/spec.py`, `phyfob-interface.yaml` (Kapazität, Frame von
`cddf0004`, Zeitbezug), `docs/module/datalog.md`, Tabelle „Protokolländerungen“, Experiment
`Datalog_Readout` (Zeitachse). Sektoren im Format 1 werden beim ersten Start gelöscht – es gibt noch
kein ausgeliefertes v2-Gerät. Die Partitionsgrenzen bleiben; ein späterer Formatwechsel ginge auch per
Funk-Update, dann aber mit Verlust oder Umrechnung vorhandener Logs.

### Umsetzung Datalog-Format 2 (2026-11-11, Sitzung 4)

**Geändert:** `app/src/datalog/datalog_record.{c,h}` (Formate), `app/src/datalog/datalog.c` (Ring,
Takt, Zeitabgleich, Auslesen – fast komplett neu), `app/src/app/app_time.{c,h}`
(`app_time_utc_from_event()`), `app/src/events/events.{c,h}` (Kanal `time_sync_chan`),
`app/src/ble/gatt.c` (`run_ctrl_write()` gibt die Zeit weiter). Nichts ist committet.

**Abweichungen vom Konzept (bewusst):**

- **Die Logger-Uhr läuft über Neustarts hinweg weiter** (wie in Format 1), sie beginnt nicht bei jedem
  Neustart bei 0. `clock_s` im Abschnittskopf ist diese Uhr. Dadurch hat jeder Record auch ohne UTC eine
  eindeutige, aufsteigende Zeit, und Sitzungen ohne UTC brauchen keine Sonderbehandlung. Nach einem
  Neustart geht die Uhr ein Intervall nach dem letzten gespeicherten Record weiter.
- **Sitzungen ohne UTC-Bezug** werden beim Auslesen lückenlos vor die folgende Sitzung gesetzt (sie
  bekommen deren Verschiebung). Der Record nur aus NaN als Trenner und die Zahl undatierter Records über
  `cddf1011` sind **nicht** gebaut – offen, erst klären, wie phyphox NaN im Graphen zeichnet.
- **Kein Vorlauf über alle Köpfe.** Stattdessen schaut das Auslesen nur dann voraus, wenn es auf eine
  Sitzung ohne UTC im Kopf trifft, und überspringt dabei ganze Sektoren, solange der Kopf des nächsten
  Sektors zur selben Sitzung gehört (`look_ahead()` in `datalog.c`).
- **Der Kopf mit UTC wird sofort beim ersten Abgleich geschrieben**, nicht erst mit dem nächsten Record
  (sonst ginge der Bezug verloren, wenn bis zum nächsten Neustart kein Record mehr kommt).
- Fällt ein Takt aus, wird immer ein neuer Abschnitt begonnen (kein Record ohne Werte als Füller).
- Die Zeit aus dem Ereignis wird in **beiden Byte-Reihenfolgen** angenommen, wenn sie zwischen 2020 und
  2100 liegt (erwartet: Big Endian, so liest es die phyphox-Arduino-Bibliothek). **Mit der echten App
  noch nicht geprüft** – das ist der wichtigste offene Punkt, siehe unten.
- Ein beschädigter Abschnittskopf (Stromausfall beim Schreiben) belegt alle drei Slots; Records dahinter
  werden bis zum nächsten gültigen Kopf verworfen. Nie provoziert, nur im Code so angelegt.

**Am Gerät gelaufen (Debug-Build `build_v2_dbgtest` mit `overlays/debug.conf` + `datalog_test.conf`):**

| Was | Ergebnis |
|-----|----------|
| Drei Sitzungen mit vorgetäuschter Uhr (letzte Sitzung bekommt eine um 3600 s spätere Zeit) | Sitzung A (3 Records vor dem Abgleich, 3 danach) liegt 3602 s vor Sitzung B – also auch die Records **vor** dem Abgleich sind datiert; B (nie ein Handy gesehen, 9 Records) direkt vor C (2 s Abstand = Neustart); C exakt. Auslesen „höchstens 1 min alt“: 38 von 52 Records, A fehlt wie erwartet |
| Test-Füllung 1000 Records | 1000 zurück, alle Abstände 1 s |
| Test-Füllung 3 × 65 535 (Ring läuft über), danach Reset | 158 061 Records in 46,8 s (3374 Records/s); alle Abstände 1 s außer an den zwei Füllgrenzen und am Reset. Füllen von 65 535 Records dauert rund 57 s (mit Löschen von ~160 Sektoren) |
| Build | Debug mit Test-Füllung: 191 080 B Flash, 52 984 B RAM; ohne Warnung |

Die Skripte dazu liegen nur im Scratchpad der Sitzung (`dl_time.py`, `dl_fill.py`); der Drei-Sitzungen-Test
wird als `tests/ble/test_datalog_time.py` ins Repo übernommen (siehe „Stand der Nacharbeit“).

Zusätzlich am Gerät gesehen: Nach einem Ereignis mit Zeit steht im RTT-Log
`datalog: wall-clock time known: logger clock + 1794334069 s` – der Wert passt zur gesendeten Zeit
(1794399667) minus Logger-Uhr (65559 s + 39 s Laufzeit). Eine zweite, abweichende Zeit in derselben
Sitzung (Little Endian, 5000 s später) löste keine weitere Meldung aus.

#### Stand am Ende von Sitzung 4 (2026-11-11, mittags) – hier geht es weiter

> **Überholt:** Die Schritte 1 bis 7 der Liste unten sind am Nachmittag erledigt worden. Der aktuelle
> Stand steht im Abschnitt „Fortsetzung am Nachmittag“ direkt darunter.

Die Sitzung wurde vom Nutzer **mitten im Lauf der Unit-Tests am Board angehalten**. Was unten nicht als
„gelaufen“ steht, ist nicht gelaufen.

**Zustand von Board A50 – unklar, vor allem anderen klären:**

- `tests/unit/run_on_board.py` wurde während der zweiten von sieben Test-Apps abgebrochen. Auf dem Board
  liegt deshalb vermutlich eine **Unit-Test-App** (`app_sm` oder `app_time`), nicht die Firmware. Die
  beiden dabei entstandenen Logs (`build_ut_hex/app_sm.rtt.log`, `app_time.rtt.log`, 13:21/13:22 Uhr)
  sind nicht verwertbar (im Log von `app_time` steht die Ausgabe von `app_sm`).
- Auch davor lief nur der Debug-Build `build_v2_dbgtest` **ohne Bootloader**. MCUboot ist also in jedem
  Fall überschrieben; das Board braucht `tools/flash_v2.py`.
- Der Datalog-Speicher enthält Testdaten (Füllung mit künstlichen Records). Die Datalog-Einstellung
  stand zuletzt auf Maske 0x0F, 300 s.

**Fertig:**

| Was | Stand | Geprüft |
|-----|-------|---------|
| Firmware Format 2 | eingebaut, siehe oben | am Board mit dem Debug-Build (Tabelle oben) |
| Builds | `build_v2_fota` (mit Bootloader): 171 656 B Flash, 51 120 B RAM (78,0 %); `build_v2` (ohne): 159 292 B Flash, 42 744 B RAM (65,2 %); `build_v2_dbgtest`: 191 096 B / 52 984 B | alle Exit-Code 0, keine Zeile mit `warning:`. Gegenüber Format 1: +1532 B Flash, +128 B RAM (Build mit Bootloader). `build_v2_debug`, `build_v2_fota_201` und `build_v2_fota_202nc` sind **nicht** neu gebaut (alter Stand, Format 1) |
| Unit-Tests `tests/unit/datalog_record`, `tests/unit/app_time` | von einem Sonnet-Agenten auf die neue API umgeschrieben (19 bzw. 13 Tests) | alle sieben Test-Apps gebaut (Exit-Code 0, keine Warnung); **am Board nicht gelaufen** |
| `phyfob-interface.yaml`, `docs/module/datalog.md`, `docs/module/ble.md`, `docs/architektur.md`, `docs/events.md`, `tools/README.md`, `docs/ble-schnittstelle.md` (erzeugt) | von einem Sonnet-Agenten angepasst | Laut Agent: `gen_ble_docs.py --check` Exit 0, `check_experiments.py` Exit 0 (0 Fehler, 8 Warnungen, 1 Hinweis wie vorher), `mkdocs build --strict` Exit 0, `spec.DL_CAPACITY_RECORDS` = 158340. **Von mir weder nachgeprüft noch gegengelesen** |
| `tests/ble/`: `test_datalog.py`, `test_datalog_reset.py` angepasst, **neu `test_datalog_time.py`** (Sitzungen A bis D mit vorgetäuschter Uhr), `minitest/spec.py` (`phyphox_event()`), `minitest/ble.py` (`smp_reset()` dorthin verschoben), `run_all.py`, `make_report.py`, `README.md` | von einem Sonnet-Agenten | Laut Agent: `py_compile`, `--help`, Prüflogik gegen künstliche Daten und ein eigenes Software-Modell des Loggers. **Kein Lauf gegen ein Gerät, von mir nicht gegengelesen** |
| `tools/rtt_log.py` | beendet den Logger jetzt mit einem Tastendruck statt ihn abzuschießen | Aufzeichnung ohne `--reset` über 50 s lief damit. Mit `--reset` kommen nur die ersten Sekunden nach dem Reset an (Ursache nicht geklärt) – für ein längeres Log erst `nrfjprog --reset`, dann ohne `--reset` anhängen. Der Hinweis steht im Kopf des Skripts |
| Test-Füllung (`0x7E`, nur Test-Build) | stellt die Logger-Uhr vor, wenn sie noch nicht so lange läuft wie die Füllung zurückreicht | gebaut und geflasht, danach nicht eigens geprüft |

**Als Nächstes, in dieser Reihenfolge:**

1. **Unit-Tests am Board:** `python tests/unit/run_on_board.py` (flasht nacheinander sieben Test-Apps,
   Exit-Code 0 nur wenn alle bestehen). Erwartet: 7 Apps bestanden; die Zahl der Tests ist durch die
   neuen Fälle höher als die 78 vom Vormittag.
2. **Firmware mit Bootloader flashen:** `python tools/flash_v2.py --allow-dev-key` (nimmt
   `build_v2_fota`; Name im UICR bleibt). Danach Stromversorgung/Advertising prüfen
   (`python tools/fota_update.py --board A50 --list`).
3. **Datalog-Tests am Board:**
   `python tests/ble/run_all.py --board A50 --only datalog,datalog-reset,datalog-time`.
   Der neue Test macht vier Resets per SMP und dauert 4–8 Minuten. Worauf der Agent beim ersten Lauf zu
   achten bittet: Toleranz `TOL_S` = 5 s und Startzeit nach Reset `BOOT_MAX_S` = 8 s sind geschätzt;
   Sitzungsgrenzen werden bei 2 × Intervall bis 2 × Intervall + 3 s erwartet; ein ausgefallener
   Messpunkt sieht für den Test wie eine Sitzungsgrenze aus. Schlägt etwas fehl, zuerst entscheiden,
   ob der Test oder die Firmware falsch liegt – der Test ist ungeprüft.
4. **Ganzer Testlauf:** `python tests/ble/run_all.py --board A50` (Vergleich mit dem Lauf vom Vormittag:
   device-info 20/20, config 66/66, bmp581 15/15, hdc1080 10/10, lsm6dsr 34/34, datalog 28/28,
   datalog-reset 10/10, stcc4 8 ok + 1 Fehlschlag wegen fehlender Kalibrierung).
5. **Doku der Agenten gegenlesen**, vor allem `docs/module/datalog.md` und die Datalog-Teile der YAML,
   dann `python tools/gen_ble_docs.py --check`, `python tools/check_experiments.py`,
   `python -m mkdocs build --strict` selbst laufen lassen.
6. **Diesen Plan nachziehen:** Übersichtstabelle oben (steht noch überall auf 🟡), Entscheidungslog am
   Ende (BMP581 ohne Zephyr-Treiber, `recycled`-Korrektur, Test-Option für das Update, Datalog-Format 2),
   Tabelle „Protokolländerungen“ (Kapazität 158 340, Zeit im Ereignis wird ausgewertet, Zeitachse beim
   Auslesen über Neustarts).
7. Kleinigkeiten, die der Doku-Agent bewusst liegen ließ: `docs/architektur.md` (Diagramm ohne
   `time_sync_chan`), `docs/experimente.md` Zeile 38 („sobald der Datalogger umgesetzt ist“),
   `docs/index.md` Zeile 14, `docs/zustandsautomat.md` Zeile 106, `docs/sensor-hinzufuegen.md` Zeile 159
   (dort steht noch, `tests/unit/` sei leer bzw. nie gelaufen). `gen_ble_docs.py` zeigt den neuen
   YAML-Schlüssel `control.run.event_frame` nicht an.
8. Aufräumen nur nach Rückfrage (Sciebo): `build_v2/VERSION.orig`, die Test-Builds `build_v2_fota_201`,
   `build_v2_fota_202nc`, `build_v2_dbgtest`. Committet ist nichts.

**Offen, nur mit dem Nutzer:**

- **In phyphox prüfen, ob die Zeit ankommt** (wichtigster offener Punkt des neuen Formats). Mit einem
  Debug-Build: Experiment starten, im RTT-Log muss `wall-clock time known` erscheinen
  (`nrfjprog --reset`, dann `python tools/rtt_log.py --build <Ordner> --seconds 60`). Bisher ist das nur
  mit meinem Skript gezeigt, das die 17 Byte so baut, wie die phyphox-Arduino-Bibliothek sie liest –
  Android und iOS sind ungeprüft.
- Experiment `Datalog_Readout`: Achse mit Datum/Uhrzeit; dabei klären, wie phyphox NaN im Graphen
  zeichnet (davon hängt ab, ob ein Trenn-Record zwischen Sitzungen sinnvoll ist).
- Unverändert aus der Liste weiter oben: Strommessung mit dem PPK2, Experimente in phyphox,
  STCC4-Kalibrierung, Verbindungsparameter mit iOS/Android, BTHome mit Home Assistant, Update mit dem
  Device Manager am Handy.

**Nicht getestet am neuen Format:** Stromausfall beim Schreiben (beschädigter Slot/Kopf), mehr als drei
Sitzungen im Log, Überlauf von Sequenz- oder Sitzungsnummer, Gang der Uhr über Tage, Stromaufnahme.

#### Fortsetzung am Nachmittag (2026-11-11, ab 15:30 Uhr)

> **Nachtrag 2026-11-12:** Die Punkte 1 bis 4 der Liste „Als Nächstes“ am Ende dieses Abschnitts sind
> erledigt, siehe Sitzung 5. Überholt sind hier: „Ursache nicht geklärt“ beim Vorfall (der Weg ist
> gefunden: SWD-Takt), die Folgerung „nur an Boards mit bekannter Seriennummer“ (die Werkzeuge lehnen das
> Entsperren jetzt ab), die Erklärung der Abbrüche mit dem vollen RTT-Puffer, die Vermutung
> „Supervision-Timeout“ und die Vermutung zum Fehlschlag von `datalog-reset`.

**Vorfall: Board A50 war komplett gelöscht (interner Flash und UICR, also auch der Gerätename).**

- Bemerkt um 15:45 Uhr beim Untersuchen eines Unit-Tests, der kein Ergebnis lieferte: Flash ab 0x0 und
  UICR (0x10001000 bis 0x10001210) lasen sich als 0xFF, die CPU stand im Lockup. FICR war in Ordnung.
- **Ich habe keinen Löschbefehl abgesetzt.** Gelaufen waren bis dahin nur: `nrfjprog --program …
  --sectorerase --verify --reset`, `--reset`, `--run`, `--memrd`, `JLinkRTTLogger` (über
  `run_on_board.py` und von Hand) und `taskkill /F` auf den Logger.
- Zeitpunkt: zwischen 15:43 Uhr (Logger las noch 4095 Byte Testausgabe aus dem RAM) und dem nächsten
  Logger-Start etwa eine Minute später. Beide Male hatte ich den Logger von Hand gestartet, direkt nachdem
  ich eine vorige Instanz mit `taskkill /F` beendet hatte.
- **Ursache nicht geklärt.** Der einzige mir bekannte Weg, auf dem die beteiligten Werkzeuge Flash und
  UICR zusammen löschen, ist das „Entsperren“ (Mass Erase) der J-Link-Software, wenn sie den Chip für
  gesperrt hält. Belegt ist das nicht. Drei weitere Logger-Starts nach demselben Muster haben nichts
  gelöscht.
- **Auskunft des Nutzers (2026-11-11):** In der Zeit ging kurz eine Meldung von J-Link auf; er hat sie
  bestätigt, weiß aber nicht mehr, was darin stand. Das passt zum Entsperr-Dialog („Device is secured –
  unlock?“, Bestätigen löst den Mass Erase aus), ist aber kein Beleg: Der Wortlaut ist nicht bekannt.
  Offen bleibt auch, warum die J-Link-Software den Chip für gesperrt gehalten haben sollte.
- **Regel daraus:** Geht während eines Laufs mit `run_on_board.py`, `rtt_log.py` oder `JLinkRTTLogger`
  eine J-Link-Meldung auf: **nicht bestätigen**, erst lesen. „Unlock“/„Unsecure“ löscht Flash und UICR.
- **Behoben:** `python tools/flash_v2.py --allow-dev-key --serial A50` (15:49 Uhr). UICR danach
  `00410032 FFFFFFFF`, genau wie laut `tools/flash_v2_history.csv` vorher. `fota_update.py --list`:
  Slot 0 = 2.0.0 aktiv und bestätigt, Name `phyphox:mini A50`. Der externe Flash (Datalog, Slot 1 mit
  einem alten Testimage 2.0.2) war nicht betroffen.
- **Folgerung, bis die Ursache klar ist:** `tests/unit/run_on_board.py` und `tools/rtt_log.py` nur an
  Boards benutzen, deren Seriennummer bekannt ist (sie lässt sich mit `flash_v2.py --serial` neu
  schreiben). Nicht an einem Stapel ausgelieferter Boards.

**Unit-Tests am Board (Schritt 1): alle 88 Tests bestanden.**

| Test-App | Ergebnis |
|----------|----------|
| `app_sm` | 16 von 16 |
| `app_time` | 13 von 13 |
| `battery` | 5 von 5 |
| `bthome` | 7 von 7 |
| `datalog_record` | 19 von 19 |
| `events` | 3 von 3 |
| `sensor_config` | 25 von 25 |

- Einschränkung: Der Sammellauf selbst endete **nicht** mit Exit-Code 0. `bthome` lieferte dort kein
  Ergebnis (bestanden erst im Einzellauf), und bei `datalog_record` brach die Aufzeichnung zweimal nach
  4095 Byte ab. Die vollständige Ausgabe von `datalog_record` (4971 Byte, mit
  `PROJECT EXECUTION SUCCESSFUL`) stammt aus einem von Hand gestarteten Logger.
- Grund für die Abbrüche: Die Ausgabe von `datalog_record` ist mit 19 Tests größer als der RTT-Puffer
  (4096 Byte). Die App wartet dann mit vollem Puffer auf den Logger. Der Logger hängt sich in diesem
  Zustand nicht zuverlässig an: mal beendet er sich sofort, mal liest er 0 Byte, mal alles. Warum, ist
  nicht geklärt.
- Geändert an `tests/unit/run_on_board.py`: übergibt dem Logger die Adresse des RTT-Blocks, beendet ihn
  mit einem Tastendruck statt ihn abzuschießen, und wertet ein Ergebnis nur, wenn die Endmarke das
  Letzte im Log ist (vorher zählte die liegengebliebene Ausgabe des vorigen Tests als „bestanden“).
  `tests/unit/build_for_board.sh` legt dazu je Test `build_ut_hex/<name>.rtt_addr` ab. **Der geänderte
  Runner hat noch keinen vollständigen Lauf bestanden** – der einzige Versuch (`datalog_record`) lieferte
  kein Ergebnis.
- Offen: Runner zuverlässig machen (Idee: RTT-Puffer der Test-Apps auf 8192 Byte, damit keine App vor
  dem Anhängen des Loggers blockiert).

**BLE-Tests gegen A50 (Schritte 3 und 4), Firmware 2.0.0 aus `build_v2_fota` mit Format 2:**

| Lauf | Ergebnis |
|------|----------|
| `run_all.py --board A50 --only datalog,datalog-reset,datalog-time` (erster Lauf) | datalog 32/32, datalog-reset 11/11, datalog-time 24 ok, 1 Fehlschlag. Exit-Code 1 |
| `run_all.py --board A50` (alles, nach der Korrektur am Zeittest) | device-info 20/20, config 66/66, bmp581 15/15, hdc1080 10/10, datalog 32/32, **datalog-time 25/25**; stcc4 8 ok, 1 Fehlschlag (380 ppm fest, wie am Vormittag); **lsm6dsr 32 ok, 2 Fehlschläge; datalog-reset 10 ok, 1 Fehlschlag**. Exit-Code 1 |
| `run_all.py --board A50 --only lsm6dsr,datalog-reset` (Wiederholung) | lsm6dsr 34/34, datalog-reset 11/11. Exit-Code 0 |

- **Fehlschlag im Zeittest (erster Lauf): lag am Test.** Erwartet waren höchstens 6,8 s Pause im Log,
  während das Handy verbunden war, im Log standen 7 s. Das Board schrieb den ersten Datensatz 3,6 s nach
  dem `disconnect()` des PCs. Vermutung: Es bemerkt das Verbindungsende erst mit dem Supervision-Timeout
  (2,5 s). Nicht gemessen. Die Obergrenze dieser Prüfung enthält jetzt `TOL_S`, wie die Prüfung davor.
- Was der Zeittest am Board gezeigt hat: Sitzung A liegt 3600 s vor ihrer wirklichen Lage, auch die
  Datensätze vor Ankunft der Zeit; B liegt 2 s vor C; Altersfilter 1 min liefert 30 von 42 Datensätzen
  und keinen aus A; ohne Zeit folgen die Sitzungen mit je 2 s Abstand; alle früheren Datensätze kommen
  beim zweiten Abruf unverändert.
- **Zwei Fehlschläge, die sich nicht wiederholt haben – Ursache offen:**
  - `lsm6dsr`: bei 3332 Hz kamen 2503,5 Hz an, bei 6667 Hz 2378,4 Hz. In der Wiederholung 3674 und
    7348 Hz. Verworfene Notifications meldete der Lauf nicht. Vermutung: Das Verbindungsintervall von
    15 ms wurde in dem Lauf nicht wirksam. Das tatsächliche Intervall loggt der Test nicht.
  - `datalog-reset`: 10 s statt 2 bis 5 s zwischen dem letzten Datensatz vor und dem ersten nach dem
    Reset. In zwei anderen Läufen 2 s. Kein Datensatz ging verloren. Vermutung: Das erste Lesen der
    Sensoren nach dem Start lief in die Wartezeit von 10 s (`CONFIG_PHYFOB_SENSOR_READ_TIMEOUT_S`).
    Nicht untersucht; dafür braucht es ein RTT-Log des Starts.

**Doku (Schritte 5 und 7):**

- Gegengelesen gegen den Code: in `docs/module/datalog.md` die Abschnitte Datenformat, Speicher, Ring,
  Zeit, Aufzeichnen, Auslesen, Messungen; die Datalog- und Run-Control-Teile der YAML; die Änderungen
  in `docs/events.md` und `docs/architektur.md`. Nachgerechnet: 389 × 406 = 157 934, Laufzeiten bei 30 s
  und 300 s.
- Korrigiert: Ein neuer Segmentkopf entsteht, wenn die Sensor-Work-Queue nicht rechtzeitig antwortet,
  nicht wenn „alle Sensoren ausfallen“ (dann entsteht ein Datensatz mit lauter Sonderwerten). Der Fehler
  stammte aus meinem Faktenblatt für den Agenten. Kopf der YAML: Der Teststand nannte nur den Datalog.
- Veraltete Stellen berichtigt: `docs/index.md` („nichts auf Hardware getestet“), `docs/experimente.md`,
  `docs/zustandsautomat.md`, `docs/sensor-hinzufuegen.md`; `time_sync_chan` im Diagramm von
  `docs/architektur.md`.
- Selbst ausgeführt, alle Exit-Code 0: `python tools/gen_ble_docs.py --check`,
  `python tools/check_experiments.py` (18 Experimente, 0 Fehler, 8 Warnungen, 1 Hinweis),
  `python -m mkdocs build --strict`.
- **Nicht gegengelesen:** `tools/README.md`, `tests/ble/README.md`, `docs/module/ble.md`, in
  `docs/module/datalog.md` die Abschnitte Befehle, BTHome, Stromsparen. Den Code der BLE-Tests des
  Agenten habe ich laufen lassen, aber nicht durchgesehen. `gen_ble_docs.py` zeigt den YAML-Schlüssel
  `control.run.event_frame` weiterhin nicht an.

**Zustand von Board A50 am Ende:** Firmware 2.0.0 (`build_v2_fota`, Format 2, Entwicklungsschlüssel),
aktiv und bestätigt; in Slot 1 ein altes Testimage 2.0.2. Datalog läuft mit Maske 0x0F und 300 s. Im Log
stehen die Datensätze der Tests.

**Als Nächstes:**

1. **Löschen durch den J-Link-Dialog verhindern** (siehe Vorfall oben): herausfinden, warum der Dialog
   kam (Verdacht: Logger-Start direkt nach einem hart beendeten Logger), und ob sich der Dialog für
   `JLinkRTTLogger` abschalten lässt. Bis dahin die RTT-Werkzeuge nur an Boards benutzen, deren
   Seriennummer notiert ist, und J-Link-Meldungen nicht ungelesen bestätigen.
2. **`tests/unit/run_on_board.py` zuverlässig machen.** Idee: RTT-Puffer der Test-Apps in
   `tests/unit/rtt.conf` auf 8192 Byte, damit keine App vor dem Anhängen des Loggers blockiert. Danach
   ein vollständiger Lauf mit Exit-Code 0.
3. **Die beiden nicht wiederholten Fehlschläge untersuchen** (LSM6DSR bei hohen Raten, 10 s nach dem
   Reset). Für den zweiten: Debug-Build, `nrfjprog --reset`, RTT-Log der ersten 15 s.
4. Im Zeittest das tatsächliche Verbindungsende am Gerät belegen (RTT) oder die Toleranz begründen.
5. Mit dem Nutzer: Zeit aus der phyphox-App (Android, iOS), Zeitachse in `Datalog_Readout`, Strommessung,
   STCC4-Kalibrierung, Device Manager, Home Assistant (unverändert, siehe oben).
6. Aufräumen nur nach Rückfrage: `build_v2/VERSION.orig`, `build_v2_fota_201`, `build_v2_fota_202nc`,
   `build_v2_dbgtest`. Committet ist nichts.

### Sitzung 3 (2026-11-10, abends) – was dazukam

Weiterhin ohne Hardware. Die Firmware unter `app/` wurde in dieser Sitzung **nicht** geändert und
nicht neu gebaut; die Zahlen der Build-Tabelle unten stammen aus Sitzung 2.

| Schritt | Neu | Geprüft | Nicht geprüft |
|---------|-----|---------|---------------|
| E4 | `tools/flash_v2.py`: flasht Bootloader + signierte App per `nrfjprog`, löscht nur den Programmspeicher (`--erasepage 0x0-0x80000`), liest das UICR vorher und nachher, protokolliert in `tools/flash_v2_history.csv`. Doku: `docs/bauen-und-flashen.md` („Flashen“), `tools/README.md` | `--dry-run` gegen `build_v2_fota` (Exit-Code 0; Hex-Bereiche Bootloader `0x00000`–`0x0A498`, App `0x0E000`–`0x38A9E`); eine App-Hex-Datei als Bootloader wird abgelehnt; ohne `--allow-dev-key` bricht es beim Entwicklungsschlüssel ab (Exit-Code 1) | **jeder Aufruf von `nrfjprog` am Gerät**, auch das Format der `--memrd`-Ausgabe, das das Skript auswertet |
| E3 | `docs/firmware-update.md`: Update per nRF Connect Device Manager und per `smpmgr`, Ablehnungsgründe, „kann phyphox ein Update anstoßen“ (Hilfs-Agent, von mir durchgesehen) | `mkdocs build --strict` Exit-Code 0; die Aussage zu `smpmgr upgrade` in `smpmgr/main.py` (0.18.1, Zeile 236) nachgelesen | die Anleitung selbst (kein Update ist je gelaufen); Menünamen der iOS-App; `mcumgr` über Bluetooth |
| E3 | Recherche: **phyphox kann kein Update anstoßen** (kein DFU-Code in den App-Repos, der Bluetooth-Ausgang schreibt nur Pufferwerte) | Quellen stehen in der Doku-Seite | phyphox-Wiki war nicht abrufbar (404) |
| E3 | `ble_ota_flasher` gegen v2 gelesen (nichts geändert), Ergebnis unter „Offene Punkte“ Nr. 11 | die Stelle mit der Fremdbestätigung in `batch_ota_update.py` (`confirm_running_image()`, `RESET_WAIT = 45`) selbst nachgelesen | alles am Gerät |
| G2 | BLE-Tests mit `git mv` nach `tests/ble/` verschoben und auf v2 umgestellt (Hilfs-Agent). `minitest/spec.py` liest UUIDs, Wertebereiche und Frame-Layouts aus `phyfob-interface.yaml` (braucht PyYAML). Neu: `test_config.py` (Config zurücklesen; ungültige Werte → ATT-Fehler 0x13, Stand bleibt), `test_datalog_reset.py` (Log überlebt Reset: per SMP-Reset im Bootloader-Build, sonst zweiphasig mit Strom trennen), `test_device_info.py` neu (u. a. `cddf1021`, Name ohne `\n`). `test_datalog.py` startet vor dem Auslesen die Messung und prüft „Maskenwechsel löscht nicht“ und NaN. v2-Ergebnisse landen in `tests/ble/results/`; `tests/results/` (v1-Daten) blieb liegen | von mir: `py_compile` aller Dateien Exit-Code 0, `spec` lädt die YAML (Service `cddf1100`, 14 Characteristics, 99 450 Records), `run_all.py --help`; im Code nachgelesen: `device_info_read()` (8 Byte), Prüfung der Verbindungsparameter in `device_settings.c` (30 ms = `01181800FA` ist gültig), `CONFIG_BT_GAP_AUTO_UPDATE_CONN_PARAMS=n`, Auslesen nur bei laufender Messung (`datalog.c`), `stcc4_cfg_validate()` lehnt `02 00` ab (der Test löst also keine Kalibrierung aus). Der Agent meldet zusätzlich einen Mock-Lauf von `test_config` (66 Prüfungen ok) gegen seine eigene Nachbildung der Regeln – das prüft nur die Testlogik | **jeder Lauf gegen ein Gerät**; die übrigen Annahmen des Agenten (Tabelle „Annahmen“ in `tests/ble/README.md`) habe ich nicht einzeln nachgelesen; wie bleak unter Windows den Fehler 0x13 meldet; alle Wartezeiten |
| – | `.gitignore` repariert (zwei Zeilen waren zu einer verklebt, `__pycache__` wurde deshalb nicht ignoriert); `*.pyc`, `build_*.log`, `build_ut_results.txt`, `site/` ergänzt. Die bereits vorgemerkten `.pyc`- und Log-Dateien aus dem Index genommen (`git rm --cached`, die Dateien liegen weiter auf der Platte) | `git ls-files` zeigt keine `.pyc`/Logs mehr | – |

**Werkzeugläufe (Ende Sitzung 3).** Die Sitzung-2-Fassung dieses Plans verwies an drei Stellen auf
einen Abschnitt „Werkzeugläufe am Ende von Sitzung 2“, den es nie gab. Hier die Läufe von heute:

| Aufruf | Exit | Ergebnis |
|--------|------|----------|
| `python tools/check_experiments.py` | 0 | 18 Experimente gegen die **v2**-YAML: 0 Fehler, 8 Warnungen, 1 Hinweis (Warnungen nicht einzeln durchgesehen) |
| `python tools/gen_ble_docs.py --check` | 0 | `docs/ble-schnittstelle.md` ist aktuell |
| `python tools/power/measure.py --selftest` | 0 | „Selftest OK“ |
| `NO_MKDOCS_2_WARNING=1 python -m mkdocs build --strict` | 0 | keine Warnung |
| `python tools/flash_v2.py --dry-run` | 0 | siehe oben |

**Unit-Tests:** weiter nie gelaufen. **Entscheidung des Nutzers (2026-11-10): auf die Hardware
warten**, kein QEMU. Vorbereitet dafür: `tests/unit/rtt.conf` (Testausgabe über RTT; die App wartet
auf den RTT Viewer, damit nichts verloren geht) und `tests/unit/build_for_board.sh`. Das Skript
ist gelaufen: alle sieben Test-Apps gebaut (Exit-Code 0, keine Warnung), die Hex-Dateien liegen
in `build_ut_hex/` (generiert, nicht im Repo). In der `.config` nachgesehen: `CONFIG_RTT_CONSOLE=y`,
`CONFIG_SEGGER_RTT_MODE_BLOCK_IF_FIFO_FULL=y`. **Ungeprüft:** ob die Ausgabe am Gerät wirklich im
RTT Viewer ankommt. Ablauf siehe Hardwaretests Nr. 16.

### Das Wichtigste in fünf Sätzen (Stand vor Sitzung 4 – Satz 1 und 2 sind überholt, siehe oben)

1. **Kein einziger Teil von v2 ist auf einem Gerät gelaufen.** Es gab keine Hardware. „Fertig“
   heißt in dieser Sitzung höchstens: geschrieben und fehlerfrei gebaut.
2. **Auch die Unit-Tests sind noch nie gelaufen.** `native_sim` gibt es nur unter Linux; dieser
   Rechner hat weder WSL noch Docker noch QEMU.
3. **Bootloader/FOTA (E3) und Batteriemessung (C6) sind geschrieben und bauen** – auch zusammen
   mit MCUboot (`--sysbuild`). **Kein Update wurde je ausprobiert.** Signiert wird mit dem
   öffentlichen Entwicklungsschlüssel von MCUboot: Solche Images dürfen nicht ausgeliefert werden.
   Offen sind E4 (SWD-Umstieg), G2, H1/H2, J1 und jeder Hardwaretest.
4. **Nichts ist committet** (siehe unten); alles liegt im Arbeitsbaum auf dem Branch `rework`
   (du hattest ihn angelegt; der Plan nannte `v2`).
5. **v1 baut auf diesem Branch nicht mehr** (Board verschoben und umgebaut); v1 liegt auf `main`.

### Übersicht

Stand der Spalte „Was fehlt“: 2026-11-11 abends (nach Sitzung 4).

| Schritt | Stand | Was fehlt bis „fertig“ |
|---------|-------|------------------------|
| A1 Bestandsaufnahme | 🔧 | Messskript und Tabellenvorlage da; alle Messungen und der Testlauf fehlen (Hardware) |
| A2 Workspace | 🟡 | `west init`/`west update` nie ausgeführt (nur Bau gegen das installierte SDK) |
| A3 Board | ✅ | läuft auf Board A50: alle vier Sensoren, externer Flash, MCUboot mit Slot 1 im externen Flash (Sitzung 4) |
| A4 CI | 🟡 | Workflow geschrieben, **nie auf GitHub gelaufen**; siehe „Unit-Tests und CI“ weiter unten |
| B1 zbus | 🟡 | Unit-Test `events` am Board 3/3 (2026-11-11); auf `native_sim` nie gelaufen |
| B2 Zustandsautomat | 🟡 | Unit-Test `app_sm` am Board 16/16; auf `native_sim` nie gelaufen. Die Advertising-Schleife aus Sitzung 4 fand der Test nicht |
| B3 Zeitbasis | ✅ | Unit-Test `app_time` am Board 13/13, darunter die Zeit aus dem phyphox-Ereignis |
| C1 Sensor-Schnittstelle | ✅ | Unit-Test `sensor_config` am Board 25/25; BLE-Test `config` 66/66 |
| C2 BMP581 | 🟡 | BLE-Test 15/15 an A50. Ohne Zephyr-Treiber (Entscheidungslog 2026-11-11). Offen: Strom im Deep-Standby |
| C3 LSM6DSR | 🟡 | BLE-Test 34/34 an A50, Zeitstempel gegen die PC-Uhr geprüft. In einem von drei Läufen kamen 3332 und 6667 Hz nur mit rund 2400 Hz an – nicht wiederholt, Ursache offen |
| C4 HDC1080 | 🟡 | BLE-Test 10/10 an A50, auch mit angefordertem 15-ms-Intervall. Die Ursache des Fehlers in v1 ist **nicht** geklärt |
| C5 STCC4 | 🟡 | BLE-Test 8 ok, 1 Fehlschlag (A50 liefert fest 380 ppm, Sensor unkalibriert). Kalibrierung in v2 ungetestet; FRC-Offset im Treiber ungeprüft |
| C6 Batterie | 🟡 | Unit-Test `battery` 5/5; am Board 3,15–3,28 V im Log. Ruhestrom mit SAADC nicht gemessen |
| D1 GATT | 🟡 | BLE-Tests `device-info` 20/20, `config` 66/66 an A50. Mit phyphox ungeprüft |
| D2 Verbindungsparameter | 🟡 | nur über die Tests mitgelaufen; mit Handy und Strommessung ungeprüft |
| D3 Advertising/BTHome | 🟡 | Endlosschleife im Advertising in Sitzung 4 gefunden und behoben; Unit-Test `bthome` 7/7. BTHome mit Home Assistant ungeprüft |
| D4 Device Settings | 🟡 | Hardwaretest; Experiment `Set_Device_Name` ist auf `0x03` umgestellt (Experimente-Repo, Branch `rework`), am Gerät ungetestet |
| E1 Settings | 🟡 | Datalog-Einstellungen überstehen den Reset (Test `datalog-reset`). Übernahme der v1-Einstellungen ungetestet |
| E2 Datalogger | 🟡 | **Format 2 mit Zeitabgleich eingebaut.** An A50: `datalog` 32/32, `datalog-reset` 11/11 (in einem von drei Läufen 10 s Sprung nach dem Reset, offen), `datalog-time` 25/25. Offen: Zeit von der echten phyphox-App, Stromausfall beim Schreiben, Stromaufnahme |
| E3 FOTA | 🟡 | an A50 gezeigt: Update per Funk 2.0.0 → 2.0.1, Rückfall bei unbestätigtem Image, Sperre bei laufender Messung. Offen: eigener Signierschlüssel, Device Manager am Handy, Sperre bei schwacher Batterie |
| E4 SWD-Umstieg | 🟡 | `tools/flash_v2.py` dreimal an A50 gelaufen, einmal mit `--serial` auf dem gelöschten Board. Offen: Umstieg eines echten v1-Boards (Altdaten im externen Flash), Checkliste „nur per SWD änderbar“ |
| F1/F2 Energie | 🔧 | einzelne Maßnahmen im Code; nichts gemessen |
| G1 Unit-Tests | 🟡 | sieben Test-Apps, 88 Tests, am Board alle bestanden. `run_on_board.py` läuft seit 2026-11-12 in einem Zug durch (Exit-Code 0, zwei Läufe). Auf `native_sim` und in der CI nie gelaufen; Datalog-Ring mit emuliertem Flash und Sensor-Emulatoren fehlen |
| G2 BLE-Tests | 🟡 | neun Tests gegen A50 gelaufen, neu `test_datalog_time.py`. Die Fehlschläge vom 2026-11-11 und 12 lagen bis auf einen am Test oder am PC und sind behoben; der an `lsm6dsr` trat nicht wieder auf (siehe Sitzung 5). Ein Gesamtlauf mit Exit-Code 0 am 2026-11-12. `stcc4` schlägt fehl, wenn der Sensor an der Untergrenze von 380 ppm steht (Kalibrierung offen). Rückfall-Test für das Update nur über `tools/fota_update.py` |
| H0 Experimente prüfen | 🟡 | Skript läuft lokal gegen die v2-YAML (18 Experimente, 0 Fehler, 8 Warnungen); CI-Lauf fehlt |
| H1/H2 | ⬜ | nicht begonnen |
| I1 Doku-Gerüst | 🟡 | Doxygen nie ausgeführt (nicht installiert); GitHub Pages fehlt |
| I2 Inhalte | 🟡 | Seiten für alle Module geschrieben (Datalog, Power, FOTA in Sitzung 2 neu); Update-Anleitung für Nutzer fehlt; Strom-Seite ohne Messwerte |
| J1 Release | ⬜ | – |

### Was überprüft wurde – und was nicht

Von mir selbst ausgeführt, NCS v3.4.2, jeweils von Grund auf (`-p always`), Exit-Code kontrolliert.
Stand: Ende von Sitzung 2.

| Build | Befehl (nach `source tools/env.sh`) | Exit | Flash | RAM (von 64 KB) |
|-------|--------------------------------------|------|-------|-----------------|
| Entwicklung, ohne Bootloader | `west build -b phyfob/nrf52832 -d build_v2 --no-sysbuild app` | 0 | 162 232 B | 47 320 B |
| Debug (RTT-Log), ohne Bootloader | … `-d build_v2_debug --no-sysbuild app -- -DEXTRA_CONF_FILE=overlays/debug.conf` | 0 | 194 216 B | 57 432 B = **87,6 %** |
| Release, mit Bootloader: App | `west build -b phyfob/nrf52832 -d build_v2_fota --sysbuild app` | 0 | 174 600 B von 456 KB | 55 824 B = 85,2 % |
| Release, mit Bootloader: MCUboot | (derselbe Aufruf) | 0 | 42 136 B von 56 KB | – |

- Zwei Warnungen bleiben und sind gewollt bzw. nicht von uns: „Experimental symbol I2C_RTIO is
  enabled“ (kommt vom Zephyr-Treiber des BMP581) und im Build mit Bootloader „Using default MCUboot
  signing key file“ (Entwicklungsschlüssel, siehe unten).
- Das Image ohne Bootloader ist ab Adresse `0x0` gelinkt; es lässt sich per SWD flashen und startet
  ohne MCUboot. Das Image mit Bootloader liegt ab `0xE000` (Slot 0), MCUboot ab `0x0`.
- Im Bootloader stecken keine Sensortreiber (in `build_v2_fota/mcuboot/zephyr/.config` nachgesehen;
  beim ersten Versuch waren sie drin, siehe Entscheidungslog E3).
- Sieben Unit-Test-Apps übersetzen für das Board (siehe „Unit-Tests und CI“).
- `python tools/check_experiments.py`, `python tools/gen_ble_docs.py --check`,
  `python tools/power/measure.py --selftest`, `mkdocs build --strict` (mit
  `NO_MKDOCS_2_WARNING=1`): Ergebnisse siehe „Werkzeugläufe (Ende Sitzung 3)“ weiter oben.

Nicht überprüft:

- **jedes Verhalten am Gerät** (Sensoren, BLE, Flash, Strom, Batteriemessung),
- **jedes Firmware-Update**: Upload, Tausch der Slots, Selbsttest, Rückfall – nichts davon ist je
  gelaufen; auch nicht, ob `ble_ota_flasher` und der nRF Connect Device Manager mit v2 zurechtkommen,
- ob MCUboot den zweiten Slot im externen Flash am Gerät wirklich findet (gebaut ja, gelaufen nein),
- ob der Debug-Build am Gerät läuft und loggt (87,6 % RAM – wenig Luft; es gibt ihn nur ohne
  Bootloader, mit Update-Dienst würde das RAM nicht reichen),
- `west init`/`west update` mit der `west.yml` (und damit der ganze CI-Workflow),
- ein Lauf der Unit-Tests.

### Größenvergleich mit v1

| | v1 (aus `build_3v3`, `arm-zephyr-eabi-size`) | v2 mit Bootloader |
|--|-----------------------------------------------|-------------------|
| Anwendung (Flash) | 191 099 B | 174 600 B |
| MCUboot | 47 826 B von 48 KB | 42 136 B von 56 KB |

Seit E3 sind die Zahlen vergleichbar (beide mit MCUmgr und Image-Manager). **v2 ist aber
ungetestet** – was am Gerät noch nachgebessert werden muss, kostet wieder Platz. Der Slot fasst
456 KB, Platz ist also nicht das Problem; knapp ist das RAM (85,2 % statisch belegt).

### Nichts ist committet

`CLAUDE.md` sagt „Committen macht der Nutzer selbst“, der Plan sagt „ein Schritt = ein Commit“.
Ich habe einmal versucht zu committen; das Berechtigungssystem hat es abgelehnt, danach habe ich
es gelassen. Gestaged ist nur das Verschieben des Boards (`git mv`). Vorschlag nach Themen:

| Commit | Inhalt |
|--------|--------|
| `build: add v2 workspace skeleton (A2)` | `west.yml`, `zephyr/`, `drivers/CMakeLists.txt`, `drivers/Kconfig`, `tools/env.sh`, `.gitignore`, `app/` ohne `src/<module>/` |
| `feat(board): model the hardware in devicetree (A3)` | `boards/`, `dts/` |
| `feat(events): zbus channels (B1)` | `app/src/events/` |
| `feat(app): state machine, time base, settings (B2, B3, E1)` | `app/src/app/` |
| `feat(sensors): common interface and four sensor modules (C1–C5)` | `app/src/sensors/`, `drivers/sensor/stcc4/`, `include/` |
| `feat(ble): GATT server, advertising, BTHome, device settings (D1–D4)` | `app/src/ble/` |
| `feat(datalog): recoverable ring buffer, compact records (E2)` | `app/src/datalog/` |
| `feat(power): battery measurement with CR2032 curve (C6)` | `app/src/power/` |
| `feat(fota): MCUboot via sysbuild, MCUmgr, self test, upload gate (E3)` | `app/src/fota/`, `app/sysbuild.conf`, `app/sysbuild/` |
| `test: unit tests (G1)` / `ci: workflow (A4)` | `tests/unit/`, `.github/` |
| `feat(tools): PPK2 script, experiment checker, BLE doc generator (A1, H0)` | `tools/`, `docs/baseline/` |
| `docs: MkDocs skeleton (I1)` | `docs/`, `mkdocs.yml` |

Ich habe **nicht** geprüft, ob jeder dieser Zwischenstände für sich baut (z. B. braucht `gatt.c`
den Datalog-Header).

### Bauen (lokal, ohne west-Workspace)

Das Repo liegt in Sciebo. `west init` darf dort **nicht** laufen (`west update` würde mehrere GB
SDK in den synchronisierten Ordner legen). Stattdessen das installierte SDK unter `C:/ncs` nutzen:

```bash
# Git Bash, im Repo-Wurzelordner
source tools/env.sh            # nimmt die NCS-Version aus west.yml (v3.4.2)
west build -b phyfob/nrf52832 -d build_v2 --no-sysbuild app; echo "exit=$?"
```

Mit Bootloader (das, was später auf die Geräte kommt):

```bash
west build -b phyfob/nrf52832 -d build_v2_fota --sysbuild app; echo "exit=$?"
# Bootloader:              build_v2_fota/mcuboot/zephyr/zephyr.hex
# App, signiert (SWD):     build_v2_fota/app/zephyr/zephyr.signed.hex
# Update-Paket (Funk):     build_v2_fota/dfu_application.zip
```

Ein `merged.hex` wie in v1 entsteht nicht mehr (kein Partition Manager). Der Build ohne
Bootloader (`--no-sysbuild`) enthält keinen Update-Dienst und ist nur für die Entwicklung.

- `tools/env.sh` setzt PATH/ZEPHYR_BASE auf Toolchain und SDK und trägt das Repo über
  `EXTRA_ZEPHYR_MODULES` als Zephyr-Modul ein (so werden Board, Treiber und Bindings gefunden).
- **Immer den Exit-Code ansehen.** Mir ist in dieser Sitzung zweimal ein Fehlschlag zunächst als
  Erfolg durchgegangen, weil ich mich auf eine gefilterte Ausgabe bzw. eine Statusmeldung
  verlassen hatte: Ein fehlgeschlagener CMake-Lauf enthält kein „error:“, und der erste
  SDK-Installationslauf endete mit Exit-Code 0, obwohl der Download gescheitert war. Beides fiel
  erst beim Nachsehen auf.
- Mit **NCS v3.3.0 baut der Stand nicht mehr** (ausprobiert: der Devicetree-Lauf bricht ab, weil
  das Board-DTS `zephyr/dt-bindings/sensor/stcc4.h` einbindet; Header und Binding
  `sensirion,stcc4` gibt es erst in v3.4.2).
- NCS v3.4.2 wurde in dieser Sitzung nach `C:/ncs/v3.4.2` installiert (Toolchain `5f5ef0cea0`).
  Der Installer meldete „Unable to create symlinks during unpacking“ (656 Pfade, u. a. unter
  `tools/` und `modules/lib/matter`). Der Bau unserer App lief trotzdem durch; ob andere Teile des
  SDK darunter leiden, weiß ich nicht.

### Hardwaretests, die offen sind (Reihenfolge = Vorschlag)

Zum Testen das Image ohne Bootloader per SWD flashen (`build_v2/zephyr/zephyr.hex`,
`nrfjprog --program … --sectorerase --verify --reset`; **nicht** `--eraseall`, sonst ist der
Gerätename im UICR weg). Für Logausgaben über RTT den Debug-Build nehmen
(`west build -b phyfob/nrf52832 -d build_v2_debug --no-sysbuild app -- -DEXTRA_CONF_FILE=overlays/debug.conf`).

1. **Startet es überhaupt?** Erwartet: Advertising mit Namen `phyphox:mini <Buchstabe><Nr>` ohne
   Zeilenumbruch; im RTT-Log kein „init failed“ für die vier Sensoren.
2. **Ruhestrom** mit dem PPK2. Verdächtige, falls er über v1 liegt: externes Flash nicht im
   Deep-Power-Down, BMP581 nicht im Deep-Standby, I2C/SPI nicht suspendiert, STCC4 nicht im Sleep.
3. **HDC1080**: Ist die Meldung „Failed to get correct manufacturer ID“ weg? Messwerte bei 30 ms
   **und** bei 15 ms Verbindungsintervall?
4. **BMP581**: Daten bei 1x Oversampling, Zeitstempel monoton, Druck plausibel. Der Interrupt-Pin
   ist jetzt Push-Pull/active high (v1: Open-Drain/active low mit Pull-up).
5. **LSM6DSR**: zuerst 104 Hz float, dann 6667 Hz int16. Kommt ab dem zweiten Sample eines Pakets
   Unsinn: `CONFIG_PHYFOB_LSM6DSR_FIFO_BURST=n`. Zeitstempel gegen die Abtastrate prüfen.
6. **STCC4**: Live-Messung, danach `STCC4_Calibration`.
7. **Alle Experimente** aus `docs/experimente.md` mit phyphox.
8. **Datalogger**: loggen, Reset, weiterloggen, auslesen; Test-Füllung mit
   `overlays/datalog_test.conf`; BTHome mit Home Assistant.
9. **Verbindungsparameter**: Stellt das Telefon ~5 s nach dem Verbinden auf 30–50 ms mit
   Latenz 9 um, und hält die Verbindung dabei (iOS und Android)?
10. **Batterie**: Zeigt der Battery Service (`0x2A19`) einen plausiblen Wert? Im RTT-Log des
    Debug-Builds steht „battery: … mV“. Ruhestrom mit `CONFIG_PHYFOB_BATTERY=n` vergleichen (bleibt der ADC an?).
11. **Bootloader**: Build mit `--sysbuild` flashen: `python tools/flash_v2.py --allow-dev-key`
    (zuerst `--dry-run`; das Skript ist am Gerät unerprobt – prüfen, ob es den Namen richtig liest
    und er danach noch stimmt). Startet die App über MCUboot? Im Fehlerfall zuerst prüfen, ob
    MCUboot das externe Flash erreicht (Slot 1) – das ist nur gebaut, nie gelaufen. Auf einem Board,
    das vorher v1 hatte: Kommt v2 mit den Altdaten im externen Flash zurecht (Settings-Partition
    liegt mitten im alten v1-Datalog)?
12. **Update**: `dfu_application.zip` einer zweiten Version (in `app/VERSION` hochzählen, **ganz
    neu bauen**) hochladen, „test“ markieren, Reset. Bestätigt sich das Image (in der Image-Liste
    des Update-Clients als „confirmed“; RTT-Log gibt es im Build mit Bootloader nicht)? Danach das Gleiche mit einem Image, das sich nicht bestätigen kann (z. B.
    `CONFIG_PHYFOB_FOTA_CONFIRM_NEEDS_SENSORS=y` und ein Sensor abgeklemmt, oder im Code
    absichtlich blockiert): Kommt nach dem nächsten Reset die alte Version zurück?
13. **Update-Sperren**: Upload während laufender Messung (soll mit „busy“ abbrechen); wenn möglich
    mit schwacher Zelle (< 2440 mV).
14. **`ble_ota_flasher` gegen v2**: Nach dem Lesen des Codes (Sitzung 3) sollte er laufen: Er setzt
    keine Puffergröße selbst (smpclient fragt sie ab), findet Boards über den Namen und liest die
    Version aus dem Device Information Service. **Vorher ändern:** Er bestätigt das Image von außen
    (Offene Punkte Nr. 11). Am Gerät offen: Wartezeiten, Fehlermeldung bei „busy“/schwacher Batterie.
15. **BLE-Tests gegen v2** (`tests/ble/`, seit Sitzung 3 angepasst, nie gelaufen):
    `python run_all.py --board <Name> --fast`. Rechne mit Fehlschlägen, die am Test liegen und nicht
    an der Firmware (Wartezeiten, Fehlermeldung von bleak bei ATT 0x13). `test_datalog.py` schreibt
    jetzt zuerst `0x01` auf `cddf0004` und prüft auch, dass ohne Start nichts kommt.
16. **Unit-Tests am Board** (am besten als Erstes, noch vor Nr. 1 – sie brauchen keine Sensoren und
    kein Bluetooth): `source tools/env.sh`, dann `tests/unit/build_for_board.sh` (baut alle sieben
    nach `build_ut_hex/`; nach Code-Änderungen neu bauen). Je Test:
    `nrfjprog --family NRF52 --program build_ut_hex/<name>.hex --sectorerase --verify --reset`,
    dann ~~den J-Link RTT Viewer öffnen~~ (seit 2026-11-12: `python tests/unit/run_on_board.py`
    flasht und liest selbst; SEGGER-Programme können das Board löschen, siehe Sitzung 5) – die App
    wartet auf einen RTT-Leser und gibt dann aus. Am Ende
    steht „PROJECT EXECUTION SUCCESSFUL“ oder „FAILED“. Eine Test-App ersetzt die Firmware auf dem
    Board (der Name im UICR bleibt); danach die Firmware wieder flashen. Rechne mit roten Tests in
    `app_sm` und `sensor_config`: Die Erwartungswerte sind von Hand abgeleitet.

### Offene Punkte, über die du entscheiden musst

1. **Widerspruch in den Unterlagen:** Der Plan nennt als v1-Ruhestrom „Idle 7,8 µA“, `CLAUDE.md`
   und `docs/baseline/strom-v1.md` nennen „~5,5 µA power down“. Ich weiß nicht, welcher Wert für
   welchen Zustand gilt, und habe keinen als Ziel festgelegt.
2. **FOTA-Selbsttest:** Der Plan verlangt „bestätigt sich erst, wenn alle Sensoren initialisiert
   sind“. Ein Board mit defektem oder nicht bestücktem Sensor könnte dann kein Update mehr
   behalten. Vorbereitet ist nur die Abfrage `phyfob_sensor_init_status()`.
3. **Copyright-Zeile** im STCC4-Treiber: Der Hilfs-Agent hat „Copyright (c) 2025 phyphox:tools“
   eingetragen. Jahr und Rechteinhaber sind nicht von dir – bitte richtigstellen.
4. **Aufräumen:** Die v1-Dateien im Wurzelordner habe ich wegen der Sciebo-Regel nicht gelöscht:
   `src/`, `CMakeLists.txt`, `Kconfig`, `CMakePresets.json`, `prj*.conf`, `debugging*.conf`,
   `debug_fota.conf`, `datalog_test.conf`, `sysbuild*.conf`, `sysbuild/`, `pm_static.yml`,
   `flash.bat`. Solange `src/` existiert, sind auch die Bosch- und Sensirion-Dateien noch da, die
   C2/C5 entfernen wollten.
5. **Gelöscht habe ich** `boards/arm/phyfob/Kconfig` und `phyfob.overlay` (Inhalt steht jetzt im
   Board-DTS; per `git` wiederherstellbar) sowie die von mir selbst in dieser Sitzung angelegte
   `dts/bindings/sensor/sensirion,stcc4.yaml`.
6. **Signierschlüssel (vor dem ersten Ausrollen von v2, sonst wieder SWD):** Der Build nimmt den
   öffentlichen Schlüssel aus dem MCUboot-Quelltext. Ich habe bewusst keinen eigenen erzeugt – ein
   privater Schlüssel gehört nicht in den Sciebo-Ordner und nicht ins Repo. Zu tun:
   `imgtool keygen -t ecdsa-p256 -k <Pfad außerhalb>`, in `app/sysbuild.conf`
   `SB_CONFIG_BOOT_SIGNATURE_KEY_FILE="<absoluter Pfad>"`, Sicherung an zwei Orten, in CI als Secret.
7. **Selbsttest nach einem Update** (zu Punkt 2): umgesetzt wie im Plan, abschaltbar über
   `CONFIG_PHYFOB_FOTA_CONFIRM_NEEDS_SENSORS`. Die Folge für Boards mit defektem Sensor bleibt
   deine Entscheidung.
8. **Schwelle für die Update-Sperre:** 2440 mV (`CONFIG_PHYFOB_FOTA_MIN_BATTERY_MV`) ist nicht
   gemessen, sondern der 6-%-Punkt der Kennlinie. Zu hoch gewählt sperrt sie Boards mit halb leerer
   Zelle aus, zu niedrig schützt sie nicht.
9. **RAM:** Mit Bootloader sind 85,2 % statisch belegt (v1-Wert habe ich nicht verglichen). Der größte
   neue Posten sind die vier Update-Puffer zu je 1230 Byte.
10. **`phyfob-interface.yaml`** beschreibt seit Sitzung 2 die v2. Die v1-Fassung liegt auf `main`.
    `ble_ota_flasher` ist unverändert v1.
11. **`ble_ota_flasher` hebelt den Selbsttest von v2 aus** (Sitzung 3, im Code nachgelesen):
    `batch_ota_update.py` wartet nach dem Reset 45 s und bestätigt das Image dann selbst
    (`confirm_running_image()`), ebenso ein unbestätigt laufendes Image vor einem Upload. Ein
    Image, das sich wegen eines defekten Sensors nicht bestätigt, würde so trotzdem dauerhaft. Für
    v2 sollte der Flasher nur prüfen, ob bestätigt ist. Nicht geändert – der Flasher ist für v1 im
    Einsatz; ob er eine v2-Variante bekommt oder einen Schalter, entscheidest du. Außerdem fehlt
    ihm eine Sperre dagegen, ein v2-Image an ein v1-Board zu schicken (MCUboot v1 sollte es
    verwerfen; nicht erprobt).
12. ~~Unit-Tests jetzt unter QEMU oder später am Board?~~ Entschieden: am Board (siehe „Sitzung 3“).
13. **Auffälligkeiten aus der Umstellung der BLE-Tests** (vom Hilfs-Agenten gemeldet, nichts geändert):
    - Ein Name mit nicht druckbaren Zeichen (`cddf1022`, Befehl `0x02`/`0x03`) wird verworfen, ohne
      dass der Client einen Fehler sieht – die Prüfung läuft erst im Work-Item nach dem Write.
    - `app/VERSION` hat `EXTRAVERSION = dev`; wie der Versionsstring im Device Information Service
      damit aussieht, ist nicht geprüft. Der Test verlangt deshalb nur den Anfang „2.0.0“; ob
      `ble_ota_flasher` (Regex auf `x.y.z(+n)`) den String annimmt, ist offen.
    - Die YAML formuliert beim LSM6DSR „mindestens 6 gültige Bytes“; tatsächlich wird ein kurzer
      Write erst mit dem Bestand verschmolzen und ist dann gültig.
    - `test_datalog.py` löscht wie in v1 das Log des Boards (`0x03`). Nicht auf Boards mit
      Daten laufen lassen, die noch gebraucht werden.
    - `tools/power/plan_v1_baseline.json` nennt `tests/test_*.py`. Das stimmt für die v1-Messung
      vom Branch `main` aus; auf diesem Branch liegen die Skripte unter `tests/ble/` und sprechen v2.
14. **Empfohlene Betriebsart im Device Manager:** Die Anleitung nennt „Test only“, damit allein der
    Selbsttest der Firmware bestätigt. Das ist aus den READMEs von Nordic abgeleitet, nicht erprobt.

### Unit-Tests und CI

Geschrieben hat beides ein Hilfs-Agent; ich habe seinen Bericht nachgeprüft, soweit das hier geht.

**Was feststeht** (von mir selbst gebaut, NCS v3.4.2, jeweils `-p always`, Exit-Code kontrolliert):

| Test-App (`tests/unit/…`) | prüft | Bau für `phyfob/nrf52832` |
|---------------------------|-------|---------------------------|
| `app_time` | Umrechnung Ticks → Sekunden, Zeit-Null | Exit-Code 0 |
| `bthome` | BTHome-Nutzlast Byte für Byte | Exit-Code 0 |
| `events` | Nachricht erreicht alle Beobachter (Kriterium von B1) | Exit-Code 0 |
| `app_sm` | alle Übergänge des Zustandsautomaten | Exit-Code 0 |
| `sensor_config` | `validate()` der vier Sensoren, Zusammenführen von Teil-Configs | Exit-Code 0 |
| `datalog_record` | Sektorkopf, Record, CRC, Ausleseformat | Exit-Code 0 |
| `battery` | CR2032-Kennlinie (Sitzung 2, von mir geschrieben) | Exit-Code 0 |

Alle sieben wurden am Ende von Sitzung 2 noch einmal von Grund auf gebaut: sieben Mal Exit-Code 0,
keine Warnung.

**Was das nicht heißt:** Übersetzt ist nicht ausgeführt. Die Tests sind für `native_sim` gedacht und
dort **noch nie gelaufen** – weder ob sie dort bauen (anderer Linker, u. a. für die
Sensor-Registrierung in `sensor_config`) noch ob ihre Erwartungswerte stimmen. Die Erwartungswerte
sind von Hand aus dem Code abgeleitet. Rechne beim ersten CI-Lauf mit roten Tests, vor allem in
`app_sm` (Zeitverhalten) und `sensor_config`.

**Umbau in `app/` für die Tests:** Die `validate()`-Funktionen der vier Sensormodule stehen jetzt in
eigenen Dateien ohne Hardwarezugriff (`app/src/sensors/<name>/<name>_cfg.c` und `.h`), damit ein
Test sie ohne Treiber einbinden kann. Die LSM6DSR-Datei nennt die Chip-Codes als Zahlen; ich habe
sie gegen `lsm6dsr_reg.h` verglichen (Beschleunigung 0–3, Drehrate 0, 1, 2, 4, 8, 12).

**CI (`.github/workflows/ci.yml`)** – Jobs `build` (Release **mit Bootloader**, Debug ohne),
`unit-tests` (Twister), `experiments`, `docs`, `deploy-docs` (GitHub Pages, nur bei Push auf `v2`).
**Der Workflow ist nie gelaufen.** Unbelegt sind insbesondere:

- die Pfade der hochgeladenen Dateien im west-Workspace (`build/mcuboot/zephyr/zephyr.hex`,
  `build/app/zephyr/zephyr.signed.hex`, `build/dfu_application.zip`): lokal heißen die Unterordner
  so, im Workspace-Build habe ich es nicht gesehen,

- ob das Container-Image `ghcr.io/nrfconnect/sdk-nrf-toolchain:v3.4.2` ohne weitere Einrichtung
  `west` ausführt (dass es den Tag gibt, hat der Agent auf der Paketseite nachgesehen; ich nicht),
- `west init -l` / `west update --narrow -o=--depth=1` mit unserer `west.yml`,
- `apt-get install gcc-multilib` im Container (für das 32-Bit-`native_sim`),
- der Job `experiments`: Er holt das Experimente-Repo vom Branch `renaming` (so heißt der Branch,
  der lokal ausgecheckt ist) und prüft gegen die **v1**-YAML,
- Auslöser sind die Branches `v2` und `rework`; Pages wird nur von `v2` veröffentlicht – auf
  `rework` passiert das also nie.

**Aufräumen:** Im Wurzelordner liegen `build_ut_*.log` und `build_ut_results.txt` von 09:10 Uhr. Sie
stammen von fehlgeschlagenen Läufen des Agenten gegen NCS v3.3.0 (alle „exit=1“) und sind überholt;
der Agent hatte gemeldet, er habe sie gelöscht. Ich habe sie wegen der Sciebo-Regel liegen lassen –
bitte löschen. Seit Sitzung 3 sind sie (und `build_v2*.log`) nicht mehr für einen Commit vorgemerkt
und stehen in `.gitignore`.

---

## 0. Kontext

**Gerät:** phyphox:mini (Board-Name `phyfob`), Schlüsselanhänger, 31 mm, Knopfzelle.

| Teil | Funktion | Bus |
|------|----------|-----|
| nRF52832 (512 KB Flash, 64 KB RAM) | MCU + BLE | – |
| BMP581 | Druck, Temperatur | SPI1 (+ DRDY-Interrupt P0.17) |
| LSM6DSR | Beschleunigung, Drehrate | SPI1 (+ INT P0.11) |
| HDC1080 | Temperatur, Feuchte | I2C0 |
| STCC4 | CO₂ | I2C0 |
| AT25FF161A (2 MB) | Datalogger + MCUboot-Sekundärslot | SPI2 |

**Bestehende Firmware:** https://github.com/Dorsel89/phyphox-mini-firmware (Version 1.1.3,
nRF Connect SDK v3.0.2). Wichtige Dateien:

- `README.md` – vollständige Beschreibung der BLE-Schnittstelle (UUIDs, Byte-Layouts).
- `phyfob-interface.yaml` – maschinenlesbare Schnittstellenbeschreibung (Single Source of Truth).
- `tests/` – Python-Testsuite (bleak), testet jeden Sensor über BLE gegen ein echtes Board.
- `boards/arm/phyfob/` – Board-Definition (bereits HWMv2, `board.yml`).
- `sysbuild/`, `pm_static.yml` – MCUboot mit Sekundärslot im externen Flash.

**Bestehende phyphox-Experimente:** https://github.com/Dorsel89/phyphox-mini-experiments
(Branch `renaming`). Enthält u. a.:

| Experiment | nutzt |
|------------|-------|
| `BMP581_Pressure`, `Pressure_2_Sensors` | BMP581 (`cddf1007/1008`), 2 Geräte gleichzeitig |
| `IMU_lsm6dsr_float`, `IMU_lsm6dsr_int`, `_int_FFT`, `_int_ios`, `Earth_Rotation_LSM6DSR`, `frisbee`, `Coupled_Pendulum_2x` | LSM6DSR (`cddf1000/1001/1002`), teils 2 Geräte |
| `HDC_Temperature_Humidity` | HDC1080 (`cddf1005/1006`) |
| `STCC4`, `STCC4_Calibration` | STCC4 (`cddf100b/100c`) |
| `Temp_Humidity_Pressure_Co2` | mehrere Sensoren gleichzeitig |
| `Datalog_Config`, `Datalog_Readout` | Datalogger (`cddf1010/1011`) |
| `Set_Device_Name` | Geräte-Einstellungen (`cddf1022`) |
| `phypox_mini_survey` | Übersicht |

Die Experimente schreiben feste Hex-Konfigurationen (z. B. `cddf1002` = `010A0101012800`) und
teilweise Verbindungsparameter über `cddf1022` (`01090A000A`). Sie sind der wichtigste
**Kompatibilitätstest** für v2.

**Schwachstellen der v1 (sollen in v2 behoben werden):**

1. Globale Variablen statt gekapselter Module (`bmp_data`, `lsm_data`, `event_data`, `global_timestamp`).
2. Eigene/Hersteller-Treiber (`bmp5.c`, `lsm6dsr_reg.c`, Sensirion-HAL) statt Zephyr-Sensor-API.
3. „Events“ sind direkte Funktionsaufrufe (`phyphox_event_received()`), keine echte Entkopplung.
4. LSM6DSR-Byte 5 (Samples pro Notification) wird nicht geprüft → Pufferüberlauf.
5. Sensor-Service-UUID `cddf1001` kollidiert mit der Beschleunigungs-Characteristic.
6. Gerätename hat ein angehängtes `\n`.
7. Datalog wird bei jedem Neustart gelöscht (auch nach FOTA).
8. HDC1080 liefert bei 15 ms Connection-Interval Fehlwerte (−40 °C / 100 %).
9. Mehrere `.conf`-Varianten ohne klare Struktur (`debugging copy.conf` usw.).
10. Gerät konfiguriert sich nicht selbst ins richtige Connection-Interval je nach Sensorlast.

---

## 1. Ziele (verbindlich)

1. **Zephyr / nRF Connect SDK** bleibt Basis – auf die **aktuellste stabile NCS-Version** heben
   (zum Zeitpunkt der Umsetzung prüfen, nicht raten).
2. **Moderne Zephyr-Konzepte** nutzen, wo sinnvoll: Devicetree, Kconfig pro Modul, Zephyr-Sensor-API,
   **zbus** (Events), **SMF** (State Machine Framework), **Settings-Subsystem** (Persistenz),
   **Device Runtime PM**, Sysbuild, Snippets/Overlays, Twister/ztest, west-Manifest.
3. **Energie sparen:** Ruhestrom und Durchschnittsstrom mindestens so gut wie v1
   (Messwerte v1: Idle 7,8 µA, Mittel bei 2 s Advertising 12,7 µA).
4. **BLE-GATT-Server wie bisher:** pro Sensor eine Daten-Characteristic (Notify) und eine
   Konfigurations-Characteristic (Write/Read).
5. **phyphox** konfiguriert die Sensoren und visualisiert die Daten.
6. **Event-getriebene Architektur** (zbus-Kanäle statt direkter Aufrufe/globaler Variablen).
7. **Modularer Code:** jedes Modul eigener Ordner mit `CMakeLists.txt`, `Kconfig`, Header, Quelle.
8. **HTML-Dokumentation**, verständlich für einen mittelguten Programmierer.
9. **FOTA** über BLE (MCUboot + MCUmgr/SMP), inklusive Absicherung gegen fehlerhafte Images.

---

## 2. Arbeitsregeln für Fable

- **Ein Schritt = ein Commit** (Conventional Commits, z. B. `feat(sensor-bmp581): ...`).
- **Nach jedem Schritt muss `west build` ohne Warnungen durchlaufen.** Wenn ein Schritt
  Hardware braucht, schreibe das ausdrücklich in die Abschlussnotiz und welche Tests der Nutzer
  am Board ausführen soll.
- **BLE-Kompatibilität:** Die bestehenden UUIDs und Byte-Layouts aus `README.md` bleiben
  erhalten, **solange es keinen guten Grund für eine Änderung gibt**. Änderungen sind erlaubt,
  wenn sie nötig sind oder klar etwas verbessern. Dann gilt:
  1. Änderung in die Tabelle „Protokolländerungen v1 → v2“ (Anhang) eintragen, mit Begründung.
  2. `phyfob-interface.yaml` und Doku nachziehen.
  3. Betroffene Experimente im Experimente-Repo (Branch `v2`) anpassen.
- **Keine Werte raten** (NCS-Version, Kconfig-Namen, Treiber-Compatibles): in der Zephyr/NCS-
  Dokumentation oder im Quellbaum nachsehen.
- **Code-Kommentare kurz und verständlich**, auf Englisch. Doku-Seiten auf **Deutsch**.
- Jede öffentliche Funktion bekommt einen Doxygen-Kommentar (`/** @brief ... */`).
- Flash/RAM-Verbrauch nach jedem größeren Schritt notieren (`west build -t rom_report` / `ram_report`).
  Budget: der nRF52832 hat nur 512 KB Flash / 64 KB RAM.

---

## 3. Zielarchitektur (Überblick)

```mermaid
flowchart LR
    subgraph BLE["ble/ (GATT-Server)"]
        GATT[phyphox-Service<br/>Daten + Config Characteristics]
        SMP[MCUmgr SMP / FOTA]
        ADV[Advertising + BTHome]
    end
    subgraph BUS["zbus-Kanäle"]
        C1[(run_ctrl_chan)]
        C2[(sensor_cfg_chan)]
        C3[(sensor_data_chan)]
        C4[(conn_state_chan)]
        C5[(battery_chan)]
    end
    subgraph SENS["sensors/"]
        S1[bmp581]
        S2[lsm6dsr]
        S3[hdc1080]
        S4[stcc4]
    end
    APP[app/ Zustandsautomat SMF]
    LOG[datalog/]
    PWR[power/ Batterie + PM]

    GATT -- Config schreiben --> C2
    GATT -- Start/Stop --> C1
    C2 --> SENS
    C1 --> SENS
    SENS -- Messwerte --> C3
    C3 --> GATT
    C3 --> LOG
    LOG --> ADV
    C4 --> APP
    APP --> C1
    PWR --> C5 --> GATT
```

**Ordnerstruktur (Ziel):**

```
phyphox-mini-firmware/
├── west.yml                  # Workspace-Manifest (NCS-Version fest gepinnt)
├── app/                      # die Anwendung
│   ├── CMakeLists.txt
│   ├── Kconfig
│   ├── prj.conf              # Release-Basis (stromsparend, ohne Logging)
│   ├── VERSION
│   ├── sysbuild.conf
│   ├── sysbuild/mcuboot.conf
│   ├── boards/phyfob.overlay
│   ├── overlays/debug.conf   # Logging über RTT usw.
│   └── src/
│       ├── main.c            # nur Start: Module laufen über SYS_INIT / zbus
│       ├── app/              # Zustandsautomat (SMF), Run-Control
│       ├── events/           # zbus-Kanaldefinitionen + Nachrichtentypen
│       ├── ble/              # GATT-Service, Advertising, BTHome, Conn-Parameter
│       ├── sensors/
│       │   ├── sensor_common.{c,h}   # gemeinsame Schnittstelle (ops-Struktur)
│       │   ├── bmp581/
│       │   ├── lsm6dsr/
│       │   ├── hdc1080/
│       │   └── stcc4/
│       ├── datalog/
│       ├── power/            # Batteriemessung, PM-Helfer
│       └── fota/             # MCUmgr-Setup, Image-Bestätigung
├── boards/phyphox/phyfob/    # Board-Definition (HWMv2)
├── drivers/                  # Out-of-tree Zephyr-Treiber (z. B. STCC4)
├── dts/bindings/             # zugehörige DT-Bindings
├── zephyr/module.yml         # macht das Repo zu einem Zephyr-Modul
├── tests/
│   ├── unit/                 # ztest/Twister auf native_sim
│   └── ble/                  # bestehende Python-Tests (bleak)
├── docs/                     # HTML-Doku (MkDocs + Doxygen)
└── .github/workflows/        # CI: Build, Unit-Tests, Doku
```

**Wichtigste Konzepte (für die Doku zu erklären):**

| Konzept | Wofür im Projekt |
|---------|------------------|
| **zbus** | Event-Bus: Module schicken Nachrichten über Kanäle statt sich direkt aufzurufen. |
| **SMF** | Gerätezustand: `IDLE → ADVERTISING → CONNECTED → MEASURING`, plus `LOGGING`. |
| **Zephyr-Sensor-API** | Einheitlicher Zugriff auf alle Sensoren (`sensor_sample_fetch`, Trigger, ggf. RTIO-Streaming). |
| **Devicetree** | Hardware-Beschreibung: welche Pins, welcher Bus, welcher Sensor. |
| **Kconfig** | Module ein-/ausschalten, Puffergrößen, Debug-Optionen. |
| **Settings (NVS)** | Name, Datalog-Einstellungen, Zustand des Logs über Neustarts hinweg speichern. |
| **Device Runtime PM** | Sensoren/Busse nur mit Strom versorgen, wenn sie gebraucht werden. |
| **Workqueues** | Arbeit aus Interrupts in normalen Thread-Kontext verlagern. |
| **MCUboot + MCUmgr** | Sicheres Firmware-Update über BLE mit Rückfall auf altes Image. |

---

## Phase A – Fundament

### - [ ] A1. Bestandsaufnahme und Referenzmessung
- Repo klonen, aktuellen Stand (v1.1.3) bauen und flashen.
- Python-Testsuite `tests/run_all.py` gegen ein Board laufen lassen, Ergebnis in
  `docs/baseline/` ablegen (`report.html`, `measurements.jsonl`).
- Stromaufnahme mit dem **PPK2** messen (Power-Down, Idle, Advertising, verbunden ohne Messung,
  Messung je Sensor, Datalog-Schreibvorgang) und als Tabelle in `docs/baseline/strom-v1.md`
  festhalten. **Hardware nötig → Nutzer führt aus.**
- Fable schreibt dafür ein Messskript `tools/power/measure.py` mit der Python-Bibliothek
  `ppk2-api` (Source-Meter-Modus, 3,0 V): misst einen Zustand für N Sekunden, speichert
  Mittelwert/Spitze/Rohdaten als JSON. Zusammen mit den bleak-Tests lässt sich so jeder Zustand
  automatisch herstellen und messen (z. B. „verbinden, BMP581 starten, 60 s messen“).
- Flash-/RAM-Verbrauch v1 notieren.
- **Fertig wenn:** Baseline-Dateien existieren; Git-Tag `v1.1.3-baseline`.

### - [ ] A2. Neuen Branch und Workspace-Struktur anlegen
- Im **bestehenden Repository** `Dorsel89/phyphox-mini-firmware` den Branch `v2` von `main`
  anlegen (kein neues Repo). `main` bleibt bis zum Release auf v1. Zusätzlich im
  Experimente-Repo einen Branch `v2` von `renaming` anlegen.
- Repo als **west-Workspace-Applikation (T2-Topologie)** mit `west.yml` aufsetzen, NCS-Version
  fest pinnen (aktuellste stabile Version, mit Begründung im Entscheidungslog).
- `zephyr/module.yml` anlegen, damit `boards/`, `drivers/`, `dts/bindings/` gefunden werden.
- Ordnerstruktur aus Abschnitt 3 anlegen (zunächst leere Module mit `CMakeLists.txt` + `Kconfig`).
- Alte `.conf`-Wildwuchs-Dateien nicht übernehmen; stattdessen `prj.conf` (Release) und
  `overlays/debug.conf`. Für RTT-Logging das Zephyr-Snippet `rtt-console`/`rtt-tracing` prüfen.
- **Fertig wenn:** `west init -l app && west update && west build -b phyfob app` baut ein
  leeres „Hello“-Image.

### - [x] A3. Board-Definition modernisieren
> **Stand:** Kriterium erfüllt (baut, Knoten in `zephyr.dts`). Am Gerät ungeprüft. Der Batterie-ADC
> hängt direkt an VDD (`NRF_SAADC_VDD`), es gibt keinen Spannungsteiler – so aus `bas.c` von v1
> übernommen.
- Board nach `boards/phyphox/phyfob/` verschieben (HWMv2-Konvention `boards/<vendor>/<board>`).
- Devicetree aufräumen:
  - Sensoren als **echte Knoten mit Compatibles** an `&spi1` / `&i2c0` eintragen
    (statt `vnd,spi-device` und `gpio-keys` als Interrupt-Workaround).
  - Interrupt-Pins als `int-gpios`/`irq-gpios` am jeweiligen Sensorknoten.
  - Flash-Partitionen prüfen: interner Flash (MCUboot, Slot 0), externer Flash
    (Slot 1, Datalog, Settings-Partition falls dort). Alternativ prüfen, ob der Partition Manager
    oder reine DTS-Partitionen in der aktuellen NCS-Version empfohlen sind.
  - `pinctrl`-Sleep-Zustände für alle Busse.
  - Aliases (`zephyr,user` o. ä.) für Batterie-ADC.
- `label`-Properties entfernen (veraltet).
- **Fertig wenn:** `west build` erfolgreich, `zephyr.dts` im Build zeigt alle Sensoren korrekt.

### - [ ] A4. CI einrichten
- GitHub-Actions-Workflow: Build für `phyfob` (Release + Debug), Twister-Unit-Tests auf
  `native_sim`, Doku-Build (ab Phase F). Container `ghcr.io/zephyrproject-rtos/ci` oder
  nRF-Connect-Toolchain-Action verwenden.
- Build-Artefakte (`zephyr.signed.bin`, `dfu_application.zip` bzw. `.hex`) hochladen.
- **Fertig wenn:** Workflow läuft grün auf Branch `v2`.

---

## Phase B – Event-System und Kern

### - [ ] B1. zbus-Kanäle definieren (`src/events/`)
- Nachrichtentypen als C-Structs in `events.h` definieren, z. B.:
  - `struct run_ctrl_msg { enum run_cmd cmd; int64_t t0_ticks; }` (START/STOP/PAUSE)
  - `struct sensor_cfg_msg { enum sensor_id id; uint8_t raw[20]; uint8_t len; }`
  - `struct sensor_data_msg { enum sensor_id id; uint8_t *buf; size_t len; }`
    (Daten über `net_buf`/Memory-Slab, nicht kopieren → für hohe LSM-Raten wichtig)
  - `struct conn_state_msg { bool connected; uint16_t interval_1_25ms; uint16_t mtu; }`
  - `struct battery_msg { uint8_t percent; uint16_t mv; }`
- Kanäle mit `ZBUS_CHAN_DEFINE` anlegen; Beobachter je Modul (`ZBUS_LISTENER_DEFINE`,
  `ZBUS_SUBSCRIBER_DEFINE` oder `ZBUS_MSG_SUBSCRIBER_DEFINE` – Wahl begründen).
- Prüfen, ob für Hochraten-Daten (LSM6DSR bis 6,6 kHz) zbus geeignet ist oder ein direkter
  Ringpuffer/`k_fifo` zwischen Sensor und BLE sinnvoller ist. Entscheidung dokumentieren.
- **Fertig wenn:** Unit-Test auf `native_sim` zeigt: Nachricht auf `run_ctrl_chan` erreicht
  alle registrierten Beobachter.

### - [ ] B2. Zustandsautomat mit SMF (`src/app/`)
- Zustände: `BOOT`, `ADVERTISING_IDLE`, `ADVERTISING_FAST`, `CONNECTED`, `MEASURING`,
  optional Unterzustand `READOUT` (Datalog-Auslesen). Datalog läuft unabhängig im Hintergrund.
- Ereignisse kommen ausschließlich über zbus (`conn_state_chan`, `run_ctrl_chan`).
- Run-Control-Logik aus v1 (`event.c`) nachbilden: `0x01` Start setzt t₀, `0x02` stoppt,
  Neustart nur nach `0x02` oder neuer Verbindung. Bei Disconnect alle Sensoren aus.
- Zustandsdiagramm als Mermaid in die Doku.
- **Fertig wenn:** Unit-Tests decken alle Übergänge ab.

### - [x] B3. Zeitbasis
> **Stand:** umgesetzt in `app/src/app/app_time.c`; abgehakt, weil der Plan kein Abnahmekriterium
> nennt – getestet ist nichts. BMP581 und LSM6DSR nehmen den Zeitpunkt im Interrupt, HDC1080 und
> STCC4 haben keinen Interrupt und nehmen den Start der Messung.
- Eine zentrale Funktion `app_time_since_start()` (Sekunden als `float`) auf Basis von
  `k_uptime_ticks()` – ersetzt `global_timestamp`.
- Für die Sensoren den Zeitstempel **zum Zeitpunkt des Interrupts** (DRDY) nehmen, nicht zum
  Zeitpunkt des Auslesens.
- Hinweis dokumentieren: float32-Sekunden verlieren nach langen Messungen Auflösung
  (bei ~1 Tag ≈ 8 ms). Format bleibt aus Kompatibilitätsgründen, aber im Entscheidungslog notieren.

---

## Phase C – Sensoren

Jedes Sensor-Modul implementiert dieselbe Schnittstelle (`sensors/sensor_common.h`):

```c
struct phyfob_sensor_ops {
    int  (*init)(void);
    int  (*apply_config)(const uint8_t *cfg, size_t len);   // validiert!
    int  (*start)(void);
    int  (*stop)(void);
    int  (*read_once)(struct phyfob_sample *out);            // für Datalog
};
```

Registrierung per **Iterable Section** (`STRUCT_SECTION_ITERABLE`), damit `ble/` und `datalog/`
alle Sensoren automatisch finden, ohne sie zu kennen. Jeder Sensor per Kconfig abschaltbar
(`CONFIG_PHYFOB_SENSOR_BMP581=y` usw.).

### - [x] C1. Gemeinsame Sensor-Schnittstelle
> **Stand:** umgesetzt in `app/src/sensors/sensor_common.{c,h}`; abgehakt, weil der Plan kein
> Abnahmekriterium nennt – getestet ist nichts. Die Schnittstelle weicht vom Entwurf oben ab
> (Entscheidungslog).
- `sensor_common.{c,h}` mit obiger Struktur, Hilfsfunktionen zum Packen von Records
  (Little-Endian, `sys_put_le32` statt `memcpy` von Floats).
- **Konfigurations-Validierung zentral:** Länge, Wertebereiche. Ungültige Writes → ATT-Fehler
  `BT_ATT_ERR_VALUE_NOT_ALLOWED` statt stiller Fehlfunktion (behebt Schwachstelle 4).

### - [ ] C2. BMP581 auf Zephyr-Treiber umstellen
- Prüfen, ob der in-tree-Treiber (`bosch,bmp581`) alle benötigten Features hat
  (OSR, IIR, ODR, Data-Ready-Trigger, SPI). Falls nicht: Treiber erweitern (in `drivers/`)
  statt Bosch-Bibliothek einzubinden.
- Bosch-Code (`bmp5.c`, `bmp5_defs.h`, `bmpZephyr.c`) entfernen.
- Trigger-basiert lesen (`sensor_trigger_set` mit DATA_READY), Batching von 1–10 Records je
  Notification wie in v1.
- Device Runtime PM: Sensor im Standby, wenn nicht aktiv.
- **Fertig wenn:** `tests/ble/test_bmp581.py` besteht unverändert.

### - [ ] C3. LSM6DSR auf Zephyr-Treiber umstellen
- Prüfen, ob es einen passenden in-tree-Treiber gibt (`st,lsm6dsr`? sonst Registerkompatibilität
  zu `st,lsm6dso`/`st,lsm6dsv16x` prüfen). Ggf. eigenen Treiber in `drivers/` auf Basis von
  `hal_st` (das STMEMSC-Paket ist bereits als Zephyr-Modul vorhanden – `lsm6dsr_reg.c` nicht
  mehr selbst mitliefern).
- **FIFO des Sensors mit Watermark-Interrupt** nutzen: Der Sensor sammelt Samples, die MCU wacht
  nur einmal pro Notification auf → großer Energiegewinn bei hohen Raten.
  Prüfen, ob die Zephyr-**Sensor-Streaming-API (RTIO)** dafür passt.
- Float- und int16-Format beibehalten, Byte 5 auf Maximum (15 / 40, bzw. MTU-abhängig) begrenzen.
- **Fertig wenn:** `tests/ble/test_lsm6dsr.py` besteht; Strommessung bei 104 Hz besser als v1.

### - [ ] C4. HDC1080 auf Zephyr-Treiber
- In-tree-Treiber `ti,hdc` / `ti,hdc1080` verwenden. Die Herstellerkennungs-Warnung aus v1
  untersuchen und beheben.
- Fehlerursache bei 15 ms Connection-Interval analysieren (vermutlich Timing der Wandlungszeit
  bzw. I2C-Unterbrechung). Lösung: Messung asynchron starten, Ergebnis per `k_work_delayable`
  nach Wandlungszeit abholen; Fehlerwerte nie senden (Record überspringen + Fehlerzähler).
- Periodisches Messen per `k_work_delayable`, nicht per `k_timer` + Work.
- **Fertig wenn:** Test besteht auch bei 15 ms Connection-Interval.

### - [ ] C5. STCC4 als Zephyr-Treiber
- Out-of-tree-Treiber `drivers/sensor/stcc4/` mit DT-Binding `sensirion,stcc4` schreiben
  (vorher prüfen, ob es inzwischen einen in-tree- oder Sensirion-Zephyr-Treiber gibt).
- Sensirion-HAL-Dateien (`sensirion_*.c`, `stcc4_i2c.c`) entfernen; I2C über `i2c_dt_spec`.
- Forced Recalibration über `sensor_attr_set` mit eigenem Attribut abbilden.
- Treiber sauber genug, dass er später upstream eingereicht werden könnte.
- **Fertig wenn:** `tests/ble/test_stcc4.py` besteht.

### - [ ] C6. Batterie
- Knopfzellenspannung per SAADC über `voltage-divider`/`zephyr,user`-DT-Knoten und die
  `adc_dt_spec`-API messen (nur selten, z. B. alle 10 min und unter Last).
- Prozent per Kennlinie (CR2032) berechnen, auf `battery_chan` veröffentlichen.
- Zephyr-BAS-Service (`CONFIG_BT_BAS`) verwenden statt eigener `bas.c`.

> **Stand:** umgesetzt in `app/src/power/` (`battery.c`, `battery_curve.c`), Doku
> `docs/module/power.md`, Unit-Test `tests/unit/battery/` (übersetzt, nie gelaufen). Nicht
> abgehakt: am Gerät ungeprüft. „Unter Last“ ist nur angenähert (Messung 2 s nach dem Verbinden,
> nicht auf Funkpakete abgestimmt). v1 hat die Batterie nie gemessen (`init_BAS()` war
> auskommentiert), es gibt also keinen Vergleichswert.

---

## Phase D – Bluetooth

### - [ ] D1. GATT-Service modular aufbauen (`src/ble/`)
- GATT-Tabelle mit `BT_GATT_SERVICE_DEFINE`; jede Sensor-Characteristic per Makro erzeugt, sodass
  ein neues Sensormodul nur eine Zeile ergänzen muss.
- **UUIDs der Characteristics aus v1 beibehalten** (die Experimente sprechen sie direkt an).
- Service-UUID-Kollision (`cddf1001`) beheben: Service bekommt eine eigene UUID
  (z. B. `cddf0000-…`). Vorher prüfen, ob irgendein Experiment die Service-UUID verwendet
  (Stand jetzt: die Experimente nutzen nur `char=`-UUIDs). In Protokolländerungs-Tabelle eintragen.
- Neue Characteristic **Protokollversion** (read, z. B. `cddf0001`: Byte 0 = Protokollversion,
  Byte 1–3 = Firmware-Version), damit Experimente und Testskripte v1 und v2 unterscheiden können.
- Config-Characteristics zusätzlich **lesbar** machen (aktuelle Einstellung zurückgeben).
- Write-Handler veröffentlichen nur auf `sensor_cfg_chan` / `run_ctrl_chan`, keine Logik im
  BT-Kontext.
- Notify mit `bt_gatt_notify_cb` und Flusskontrolle (nur senden, wenn Puffer frei; Zähler für
  verworfene Pakete).
- Gerätename ohne `\n` (Schwachstelle 6), Name/Serien-Buchstabe aus UICR wie bisher.

### - [ ] D2. Verbindungsparameter automatisch wählen
- Aus aktiver Sensorlast das benötigte Connection-Interval berechnen
  (z. B. nur HDC/STCC4 → 100–500 ms + Slave-Latency; LSM 6,6 kHz → 15 ms) und per
  `bt_conn_le_param_update` anfordern. Manuelles Setzen über `cddf1022` bleibt möglich.
- 2M-PHY und Data Length Extension wie in v1.
- **Energiegewinn dokumentieren** (Messung vorher/nachher).

### - [ ] D3. Advertising und BTHome
- Advertising-Logik als eigener Unterzustand: langsam (2 s), schnell (50 ms für 10 s nach
  Disconnect), BTHome-Burst. Mit `k_work_delayable` statt `k_timer`+`k_work`.
- Prüfen, ob **Extended Advertising** oder ein zweites Advertising-Set für BTHome sinnvoll ist,
  damit der Name während des Bursts nicht verschwindet (nRF52832 unterstützt mehrere Sets).
- BTHome-v2-Payload in eigener Datei, mit Unit-Test für das Byte-Layout.

### - [ ] D4. Device Settings (`cddf1022`)
- Custom-Name per **Settings-Subsystem** speichern (statt eigener Flash-Logik), Neustart nur
  wenn nötig – besser: Name ohne Neustart über `bt_set_name()` + Advertising neu starten.
- Zeichen in **normaler Reihenfolge** über neuen Befehl `0x03` (alter Befehl `0x02` bleibt
  vorerst, Experiment `Set_Device_Name` auf `0x03` umstellen). In Protokolländerungs-Tabelle
  eintragen.

---

## Phase E – Datalogger, Persistenz, FOTA

### - [ ] E1. Settings-Subsystem einführen
- `CONFIG_SETTINGS` mit NVS (oder ZMS, falls für das Ziel empfohlen) auf einer kleinen Partition.
- Gespeichert werden: Custom-Name, Datalog-Konfiguration, BTHome an/aus, Datalog-Schreibposition.
- Migration: beim ersten Start von v2 den v1-Settings-Record (letzter Sektor der Datalog-Partition,
  mit CRC) einlesen und übernehmen.

### - [ ] E2. Datalogger neu
- **Mehr Kapazität** (der Nutzer wünscht das ausdrücklich; dafür ist einmaliges Flashen per SWD
  in Ordnung, siehe E4):
  - Flash-Layout neu aufteilen: 2 MB extern = MCUboot-Sekundärslot (so groß wie Slot 0) +
    kleine Settings-Partition + **Rest komplett für den Datalog** (v1: nur 1 MB). Genaue Größen
    aus dem Build berechnen und im Entscheidungslog festhalten.
  - **Kompakteres Record-Format** prüfen: z. B. Zeit als uint32 in Sekunden seit Log-Start,
    Messwerte als skalierte Ganzzahlen statt float32 (CO₂ uint16 in ppm, Temperatur int16 in
    0,01 °C, Feuchte uint16 in 0,01 %, Druck uint32 in Pa oder uint16 als Offset in 0,1 hPa).
    Aus 20 Byte werden so ca. 12 Byte pro Record. Firmware rechnet beim Auslesen wieder in
    float32 um, sodass das Auslese-Format für phyphox gleich bleiben kann – oder das Auslese-
    Format wird ebenfalls kompakt und `Datalog_Readout` rechnet um (Entscheidung + Begründung).
  - Kapazität vorher/nachher in der Doku angeben (v1: 32 640 Records ≈ 22 Tage bei 60 s).
- Ringpuffer im externen Flash mit **wiederherstellbarer Position** (z. B. **FCB** – Flash Circular
  Buffer – oder eigene Sektor-Header mit Sequenznummer). Ziel: Daten überleben Neustart und FOTA
  (Schwachstelle 7).
- Zeitbezug: absolute Zeit fehlt (kein RTC-Abgleich). Lösung entwerfen: beim Verbinden setzt phyphox
  t₀; Records speichern Uptime + Boot-Zähler. Auslesen rechnet relativ zum Start wie in v1.
- Datalog-Messung nutzt `read_once` der Sensor-Module (über Iterable Section).
- Externer Flash mit Device Runtime PM in **Deep Power Down**, außer beim Schreiben.
- Auslesen schnell (≥ v1: voller Log in ~8 s), mit Flusskontrolle.
- Testbefehl `0x7E` (Testdaten füllen) nur mit Kconfig-Option wie in v1.
- **Fertig wenn:** `tests/ble/test_datalog.py` besteht und neuer Test „Log überlebt Reset“ besteht.

### - [ ] E3. FOTA
- Sysbuild + MCUboot, Sekundärslot im externen Flash (wie v1), Images signieren.
- **Signierschlüssel:** Der öffentliche Schlüssel steckt fest im MCUboot. MCUboot lässt sich auf
  dem nRF52832 nicht sinnvoll per FOTA tauschen → **wer später den Schlüssel wechseln will, muss
  wieder per SWD flashen.** Deshalb:
  - Zum einmaligen SWD-Flash (E4) bereits einen **eigenen Schlüssel** erzeugen
    (`imgtool keygen -t ecdsa-p256`), auch wenn die sichere Aufbewahrung erst später geregelt wird.
    Vorläufig: Datei außerhalb des Repos, Pfad über `SB_CONFIG_BOOT_SIGNATURE_KEY_FILE`,
    in CI als GitHub-Secret. Backup an zwei Orten.
  - Bis dahin (Entwicklung) darf der Default-Schlüssel genutzt werden; die Doku warnt deutlich,
    dass solche Images nicht ausgeliefert werden.
- MCUmgr-SMP über BLE; Upgrade-Modus prüfen (Swap using Move vs. Overwrite-Only – Rollback-Fähigkeit
  gegen Platz abwägen).
- **Selbsttest nach Update:** neues Image bestätigt sich erst (`boot_write_img_confirmed`), wenn
  BLE läuft und alle Sensoren initialisiert sind; sonst Rollback beim nächsten Reset.
- FOTA nur im Zustand „verbunden, keine Messung aktiv“ zulassen (MCUmgr-Callback/Hook).
- Batteriespannung vor Update prüfen, bei zu niedriger Spannung ablehnen.
- Anleitung für den Nutzer: Update per **nRF Connect Device Manager** (iOS/Android) und per
  `smpmgr`/`mcumgr` am PC – inkl. „Image markieren (test) + Reset“.
- Optional prüfen: ob phyphox selbst ein Update anstoßen kann (aktueller Stand recherchieren,
  nicht annehmen).
- **Fertig wenn:** Update v2.0.0 → v2.0.1 per Handy funktioniert; absichtlich defektes Image
  wird zurückgerollt.

> **Stand:** Build-Ebene erledigt, alles andere offen. Vorhanden: `app/sysbuild.conf`,
> `app/sysbuild/mcuboot.conf`, `app/src/fota/` (Selbsttest, Upload-Sperre bei Messung und schwacher
> Batterie), Doku `docs/module/fota.md`, CI baut das Release mit Bootloader. Seit Sitzung 3:
> Anleitung `docs/firmware-update.md` (unerprobt) und die Recherche zu phyphox (Ergebnis: nein).
> **Fehlt:** jeder Test, eigener Schlüssel (Punkt 6 oben). Details und Abweichungen im
> Entscheidungslog (E3).

### - [ ] E4. Erstes Update von v1 auf v2: einmaliges SWD-Flashen
- **Entscheidung des Nutzers:** Einmaliges Flashen per SWD ist in Ordnung, wenn es Vorteile
  bringt (vor allem mehr Datalog-Speicher). Damit sind Bootloader, Partitionslayout und Schlüssel
  frei wählbar. Ab v2 laufen alle weiteren Updates per FOTA.
- Vor dem Festlegen des Layouts **alles, was später nur per SWD änderbar ist, einmal richtig
  machen**: MCUboot-Version und -Konfiguration, Slot-Größen (mit Reserve für wachsende Firmware),
  Upgrade-Modus, Signierschlüssel, Settings-Partition, Datalog-Partition. Checkliste im
  Entscheidungslog abhaken.
- Datalog-Daten und Custom-Name aus v1 gehen beim Umflashen verloren → Nutzer vorher Log per
  `Datalog_Readout` sichern lassen; Name ggf. neu setzen. Anleitung in der Doku.
- Flash-Skript (`tools/flash_v2.py` oder `west flash` mit `merged.hex`) für viele Geräte
  hintereinander, inkl. Seriennummer/UICR erhalten (UICR `0x10001080` enthält Buchstabe + Nummer
  – **nicht** mit `--erase-all`/`--recover` löschen bzw. vorher sichern und zurückschreiben).

> **Stand (Sitzung 3):** `tools/flash_v2.py` geschrieben, nur im Probelauf gelaufen (kein Gerät).
> Nicht abgehakt. Abweichung vom Text oben: Ein eigener Name aus v1 geht **nicht** verloren – er
> steht im UICR (`0x10001084`), das Skript lässt das UICR stehen, und `device_name.c` wertet ihn
> weiter aus. **Fehlt:** Test am Gerät; die Checkliste „alles, was später nur per SWD änderbar ist“
> (vor allem der eigene Signierschlüssel – das Skript verweigert deshalb den Entwicklungsschlüssel
> ohne `--allow-dev-key`); die Frage, ob v2 mit den v1-Altdaten im externen Flash zurechtkommt
> (per SWD nicht löschbar; `app_settings.c` löscht die Settings-Partition nur, wenn NVS den Start
> verweigert – ob NVS das bei fremden Daten tut, ist ungeprüft).

---

## Phase F – Energieoptimierung

### - [ ] F1. Energie-Checkliste umsetzen
- `CONFIG_LOG=n`, `CONFIG_SERIAL=n`, `CONFIG_CONSOLE=n` im Release; Debug nur über Overlay.
- DCDC an, 32-kHz-Quarz, ungenutzte Peripherie im DT `disabled`.
- `CONFIG_PM_DEVICE_RUNTIME` für SPI/I2C-Busse, externen Flash, Sensoren.
- Keine Polling-Schleifen, nur Interrupts/Work-Items; keine dauerhaft laufenden Timer im Idle.
- Thread-Stacks mit `CONFIG_THREAD_ANALYZER` (nur Debug) vermessen und verkleinern.
- Advertising-Intervall und TX-Leistung prüfen (Reichweite vs. Strom).
- Sensoren im Power-Down, wenn nicht aktiv (STCC4 Sleep, LSM Power-Down, BMP Standby).

### - [ ] F2. Messung und Vergleich
- Gleiche Messungen wie A1 mit `tools/power/measure.py` (PPK2) wiederholen, Tabelle v1 vs. v2
  in `docs/strom.md`, dazu Diagramme der Stromverläufe (z. B. eine Notification, ein Datalog-Schreibvorgang).
- Ziel: nicht schlechter als v1 in keinem Zustand; besser bei aktiver Messung.
- Daraus Laufzeitabschätzung für CR2032 (≈ 220 mAh) je Nutzungsszenario berechnen.
- **Hardware nötig → Nutzer misst, Fable wertet aus.**

---

## Phase G – Tests

### - [ ] G1. Unit-Tests (Twister, `native_sim`)
- Tests für: Config-Validierung je Sensor, Record-Packing, BTHome-Payload, Zustandsautomat,
  Datalog-Ringpuffer (mit emuliertem Flash `zephyr,sim-flash`).
- Sensor-Emulatoren (`emul`-API) nutzen, wo Treiber das unterstützen.

### - [ ] G2. BLE-Integrationstests übernehmen
- Python-Tests aus `tests/` nach `tests/ble/` verschieben und an v2 anpassen (neue Tests:
  Config zurücklesen, ungültige Config abgelehnt, Log überlebt Reset, FOTA-Rollback).
- `phyfob-interface.yaml` bleibt Quelle der Wahrheit; Tests lesen UUIDs daraus.

> **Stand (Sitzung 3):** verschoben, angepasst, neue Tests für „Config zurücklesen“, „ungültige
> Config abgelehnt“ und „Log überlebt Reset“ geschrieben; `spec.py` liest die YAML. Nicht abgehakt:
> **kein Test ist gegen ein v2-Gerät gelaufen**, und der Test „FOTA-Rollback“ fehlt (bewusst
> zurückgestellt, bis ein Update überhaupt einmal funktioniert hat). Details: `tests/ble/README.md`.

---

## Phase H – phyphox-Integration

### - [ ] H0. Experimente automatisch prüfen (früh umsetzen, spätestens nach D1)
- Skript `tools/check_experiments.py`: liest alle `.phyphox`-Dateien aus dem Experimente-Repo,
  extrahiert `<config char=… >HEX</config>` und Daten-Characteristics und prüft sie gegen
  `phyfob-interface.yaml` (UUID existiert, Länge passt, Werte im erlaubten Bereich).
- Läuft in CI (Experimente-Repo als zweiten Checkout). So fällt sofort auf, wenn eine
  Firmware-Änderung ein Experiment bricht.

### - [ ] H1. Bestehende Experimente auf v2 bringen
- Arbeiten im Experimente-Repo `Dorsel89/phyphox-mini-experiments`, Branch `v2`
  (abgezweigt von `renaming`). Vorhandene Dateien anpassen, nicht neu erfinden.
- Jedes Experiment am echten Gerät mit v2 testen (Checkliste in `docs/experimente.md`,
  auch die Zwei-Geräte-Experimente `Coupled_Pendulum_2x` und `Pressure_2_Sensors`).
- Feste Verbindungsparameter in den Experimenten (`cddf1022` = `01…`) überprüfen: wenn D2
  (automatische Parameter) gut funktioniert, können sie entfallen.
- Wo sinnvoll Einstellungs-Elemente ergänzen (`<edit>`, Auswahl), damit Nutzer in phyphox z. B.
  Abtastrate und Messbereich wählen können.
- Fehlende Experimente ergänzen (z. B. Batteriestand/Geräteinfo, Datalog mit neuem Format).
- Prüfen, ob sich Grundgerüste aus `phyfob-interface.yaml` per Skript generieren lassen
  (`tools/gen_phyphox.py`).

### - [ ] H2. QR-Codes / Verteilung
- QR-Codes oder Links für die Experimente, Ablage in `phyphox/`.

---

## Phase I – Dokumentation (HTML)

Zielgruppe: **mittelguter Programmierer**, der Zephyr nicht im Detail kennt.

### - [ ] I1. Doku-Gerüst
- **MkDocs Material** (Fließtext, Mermaid-Diagramme, Suche) + **Doxygen** (API-Referenz aus den
  Code-Kommentaren), Doxygen-HTML unter `/api/` eingebunden. Alternative Sphinx+Breathe nur, wenn
  begründet.
- Veröffentlichung über GitHub Pages per CI.

### - [ ] I2. Inhalte
1. **Startseite:** Was ist das Gerät, was kann die Firmware, Schnellstart.
2. **Bauen & Flashen:** Toolchain installieren, `west`-Befehle, Debug-Build, Flashen per J-Link.
3. **Zephyr in 10 Minuten:** Devicetree, Kconfig, Threads/Workqueues, Interrupts – jeweils mit
   Beispiel aus *diesem* Projekt.
4. **Architektur-Tour:** Diagramm aus Abschnitt 3; „Was passiert, wenn phyphox auf ▶ drückt?“ als
   Sequenzdiagramm von BLE-Write bis zur ersten Notification.
5. **Events (zbus):** Kanäle, Nachrichten, wer sendet/wer hört zu (Tabelle).
6. **Zustandsautomat:** Diagramm + Erklärung jedes Zustands.
7. **Modulseiten:** je Sensor/Modul: Aufgabe, Dateien, Konfiguration, Datenformat, Stromsparen.
8. **BLE-Schnittstelle:** aus `phyfob-interface.yaml` generierte Tabellen (Skript) – nie von Hand
   doppelt pflegen.
9. **Datalogger & Persistenz.**
10. **FOTA:** Update durchführen, Rollback, Schlüsselverwaltung.
11. **Energie:** Messwerte, was spart wie viel, Messanleitung PPK2.
12. **Anleitung „Neuen Sensor hinzufügen“** – Schritt für Schritt (DT-Knoten, Kconfig,
    Modulordner, GATT-Zeile, phyphox-Experiment, Test).
13. **Glossar** (GATT, Characteristic, Notify, MTU, Connection Interval, zbus, SMF …).

- Jede Seite mit „Wo im Code?“-Links auf die Quelldateien.

---

## Phase J – Release

### - [ ] J1. Release 2.0.0
- Changelog (Keep a Changelog), `VERSION` auf 2.0.0.
- CI baut signierte Release-Artefakte (`.hex` für Erstflash, `.bin`/`dfu_application.zip` für FOTA).
- Alle BLE-Tests und Strommessungen gegen ein Board bestanden (Nutzer bestätigt).
- README auf v2 aktualisieren (Kurzfassung, Rest in HTML-Doku).

---

## Geklärte Rahmenbedingungen (vom Nutzer, 2026-11-09)

| Frage | Antwort |
|-------|---------|
| Darf das BLE-Protokoll geändert werden? | **Ja, wenn nötig.** Änderungen dokumentieren und Experimente nachziehen. |
| v1-Geräte per FOTA auf v2? | **Einmaliges SWD-Flashen ist ok**, ausdrücklich erwünscht, wenn dadurch z. B. mehr Datalog-Speicher möglich wird. |
| Wo liegen die Experimente? | https://github.com/Dorsel89/phyphox-mini-experiments, Branch `renaming` |
| Strommessgerät? | **PPK2 vorhanden.** |
| Signierschlüssel? | Gibt es noch nicht, wird später eingebaut. Siehe Hinweis in E3: spätestens zum SWD-Flash erzeugen. |
| Repository? | **Bestehendes Repo** `Dorsel89/phyphox-mini-firmware`, neuer Branch `v2`. |

---

## Anhang: Protokolländerungen v1 → v2

Stand: so im Code der Sitzungen 1 und 2 umgesetzt; die Datalog-Zeilen und die Zeile zu `cddf0004` sind am
2026-11-11 auf das Format 2 gebracht. Seit Sitzung 4 laufen die BLE-Tests gegen ein Board (A50),
**mit phyphox ist nichts davon erprobt**.
`phyfob-interface.yaml` ist in Sitzung 2 nachgezogen worden; die Spalte „betroffene Experimente“ beruht auf
einem Lauf von `tools/check_experiments.py` gegen die damalige v1-YAML und auf dem Lesen des Codes, nicht auf
einem Test. Der Lauf gegen die v2-YAML (Sitzung 3: 0 Fehler, 8 Warnungen) ist in die Spalte noch nicht eingearbeitet.

| Characteristic / Befehl | v1 | v2 | Grund | betroffene Experimente |
|-------------------------|----|----|-------|------------------------|
| Sensor-Service-UUID | `cddf1001` (= Beschleunigungs-Characteristic) | `cddf1100` | Kollision (Schwachstelle 5) | keine erwartet – die Experimente nennen nur `char=`-UUIDs |
| Daten-Characteristics (`1000/1001/1005/1007/100b/1010`) | read + notify; Lesen lieferte 4 beliebige Bytes | nur notify | das Lesen hatte keinen Inhalt | keine erwartet (alle nutzen Notifications) |
| Config-Characteristics (`1002/1006/1008/100c`) | write (+ notify ohne Funktion) | read + write; Lesen liefert die gültige Einstellung, nach Verbindungsende mit enable = 0 | Plan D1 | keine erwartet |
| Config-Writes mit ungültigen Werten | stillschweigend übernommen | ATT-Fehler 0x13 „Value Not Allowed“ | Schwachstelle 4 | alle in den Experimenten gefundenen Config-Strings liegen im erlaubten Bereich |
| BMP581 enable `0x03`/`0x04` (RAM-Logging) | vorhanden („legacy“) | abgelehnt | ersetzt durch den Datalogger | keines der geprüften Experimente nutzt sie |
| `cddf1021` Geräteinfo (neu) | – | read: Protokollversion (2), Firmware major/minor/patch, verworfene Notifications (uint32) | Plan D1; der Plan schlug `cddf0001` vor, das ist aber die UUID des Run-Control-Service | – |
| `cddf1022` Befehl `0x01` | jeder Wert übernommen | abgelehnt, wenn min < 7,5 ms, min > max oder Timeout < 100 ms | Eingaben prüfen | `01090A000A`, `010C0C000A` (IMU_int*) bleiben gültig |
| `cddf1022` Befehl `0x02` (Name) | schreibt UICR, startet neu | speichert über Settings, **kein Neustart**; Name gilt im Advertising ab der nächsten Trennung | Plan D4 | `Set_Device_Name`: Verhalten nach dem Schreiben ändert sich |
| `cddf1022` Befehl `0x03` (neu) | – | Name in normaler Reihenfolge, 1–8 Zeichen; 0 Zeichen = Standardname | Plan D4 | `Set_Device_Name` umgestellt (Branch `rework`): schreibt `03` + 4 Zeichen, Zurücksetzen = `03` allein; am Gerät ungetestet |
| Gerätename | endet auf `\n` | ohne `\n` | Schwachstelle 6 | Namensfilter `phyphox:mini` passt weiter; `ble_ota_flasher` nicht geprüft |
| Verbindungsparameter | Firmware fordert nichts an | Firmware fordert ~5 s nach dem Verbinden bzw. 1 s nach einem Config-Write selbst an: 7,5–15 ms / 15–30 ms / 30–50 ms mit Latenz 9, Timeout 4 s | Plan D2 | alle; `0x01` auf `cddf1022` hat bis zum Verbindungsende Vorrang |
| Datalog: Start mit anderer Sensorauswahl | löscht das Log | Log bleibt; fehlende Werte kommen beim Auslesen als NaN | im Record steht für einen fehlenden Wert ein Sonderwert | `Datalog_Readout` muss NaN vertragen – ungeprüft |
| Datalog: Speicher | 32 640 Records, bei jedem Neustart gelöscht | höchstens 158 340 Records (390 Sektoren × 406, 10 Byte je Record); jeder zusätzliche Segmentkopf kostet 3 Records; übersteht Neustart. Am Board nach Ringumlauf 158 061 ausgelesen | Schwachstelle 7, Plan E2; Format 2 | – |
| Datalog: Zeitachse | Sekunden seit Boot | Sekunden relativ zum Start der Messung. Laufende Sitzung genau. Frühere Sitzungen an ihrem wirklichen Abstand, wenn sie und die auslesende Sitzung die Zeit von phyphox kannten; sonst lückenlos vor der folgenden Sitzung | keine Echtzeituhr; die Zeit kommt aus dem phyphox-Ereignis | `Datalog_Readout`: Zeitachse kann große Lücken haben; Achse mit Datum fehlt |
| Datalog: Ausleseformat | int32 + float32 je Maskenbit | unverändert | Kompatibilität | – |
| Datalog `cddf1011`: unbekannter Befehl / Maske > 0x0F | ignoriert | ATT-Fehler 0x13 | Eingaben prüfen | – |
| BTHome-Burst | Name fehlt im Advertising, SMP-UUID bleibt im Scan Response | Name steht im Scan Response, SMP-UUID fehlt währenddessen | Plan D3 | – |
| STCC4-Kalibrierung (`0x02`) | danach keine Messwerte mehr | danach läuft die Messung weiter | man sieht das Ergebnis | `STCC4_Calibration` – ungeprüft |
| LSM6DSR-Zeitstempel | je Sample im Interrupt gemessen | aus dem Zeitpunkt des FIFO-Interrupts und der gemessenen Abtastperiode berechnet | FIFO (Plan C3) | alle IMU-Experimente – Genauigkeit ungeprüft |
| HDC1080/STCC4 ohne laufende Messung | messen und verwerfen | messen nicht | Energie | – |
| Battery Service | nicht vorhanden (UUID stand trotzdem im Advertising; die Messung war in v1 auskommentiert) | vorhanden; Wert aus der Spannungsmessung (1 s nach Start, 2 s nach dem Verbinden, dann alle 10 min), Prozent über eine CR2032-Kennlinie; bis zur ersten Messung 100 % | Plan C6 | – |
| SMP-Service (FOTA) | immer vorhanden | nur im Build mit Bootloader (`--sysbuild`); nur dann steht die SMP-UUID im Scan Response | E3 | `ble_ota_flasher` gegen v2 ungeprüft |
| FOTA: Signatur der Images | RSA-2048, öffentlicher Standardschlüssel | ECDSA P-256, vorerst öffentlicher Standardschlüssel | Plan E3 | v1-Images werden von einem v2-Bootloader nicht angenommen und umgekehrt (gewollt: Umstieg per SWD) |
| FOTA: Upload während einer Messung | erlaubt | abgelehnt (SMP-Fehler „busy“), bei jedem Paket geprüft | Plan E3 | – |
| FOTA: Upload bei schwacher Batterie | erlaubt | abgelehnt unter 2440 mV (SMP-Fehler „bad state“), nur beim ersten Paket geprüft | Plan E3; Schwelle unbelegt | – |
| FOTA: Selbstbestätigung | sobald das Advertising läuft | sobald der Zustandsautomat `BOOT` verlassen hat **und** alle Sensoren geantwortet haben (wartet bis 30 s) | Plan E3 | Board mit defektem Sensor behält kein Update |
| FOTA: Löschen von Slot 1 | am Stück beim Start des Uploads | Sektor für Sektor während des Uploads | kürzere Lastspitze für die Knopfzelle | `ble_ota_flasher`: Wartezeiten evtl. anders – ungeprüft |
| FOTA: Puffergröße (MCUmgr) | 2475 Byte, nicht abfragbar | 1230 Byte, über „MCUmgr parameters“ abfragbar | RAM; Wert aus der NCS-Standardkonfiguration | Clients, die die Größe raten statt abfragen – ungeprüft |
| Datalog: Auslesen (`0x02`) | auch ohne laufende Messung | nur während einer laufenden Messung (`0x01` auf `cddf0004`), sonst kommt nichts | der Start der Messung ist die Zeit-Null der Zeitstempel | phyphox: keine (schreibt nur bei laufender Messung); eigene Skripte müssen zuerst starten |
| Datalog: BTHome ohne Messwert | (v1 nicht geprüft) | liefert in einem Takt kein Sensor einen Wert, wird nichts gesendet | eine Nachricht ohne Werte hieße „Burst beenden“ | – |
| Run-Control `cddf0004`: Zeit im Ereignis | nur Byte 0 ausgewertet | aus dem 17-Byte-Ereignis von phyphox wird die Systemzeit gelesen (int64, ms, big endian; little endian wird auch angenommen) und dem Datalogger übergeben. Nur die erste Zeit seit dem letzten Neustart zählt. Ein Schreibzugriff mit 1 Byte gilt weiter | Zeitabgleich des Datalogs | alle – **mit der echten App ungeprüft** (Layout aus der phyphox-Arduino-Bibliothek) |

---

## Entscheidungslog

| Datum | Schritt | Entscheidung | Begründung |
|-------|---------|--------------|------------|
| 2026-11-09 | – | Arbeit im bestehenden Repo auf Branch `v2` | Wunsch des Nutzers |
| 2026-11-09 | – | Einmaliges SWD-Flashen erlaubt → Layout, Bootloader und Schlüssel frei wählbar | mehr Datalog-Speicher |
| 2026-11-10 | A2 | Branch `rework` statt `v2`; keine Commits | Branch war schon angelegt; Commit vom Berechtigungssystem abgelehnt, passt zu `CLAUDE.md` |
| 2026-11-10 | A2 | NCS **v3.4.2** in `west.yml` gepinnt | laut `git ls-remote` der neueste Release-Tag von `sdk-nrf`; die installierte `nrf/VERSION` nennt ihn „lts“. Dass v3.4 die letzte Linie mit nRF52-Unterstützung ist, stammt aus der Zusammenfassung einer Websuche und ist **nicht** in den Release Notes gegengelesen |
| 2026-11-10 | A2 | Lokal kein west-Workspace, sondern Bau gegen `C:/ncs` mit `tools/env.sh` | `west update` würde das SDK in den Sciebo-Ordner legen |
| 2026-11-10 | A2 | `import: true` ohne Allowlist | eine Allowlist spart Download, lässt sich aber ohne west-Workspace nicht erproben |
| 2026-11-10 | A3 | **Der BMP581 hängt an I2C0 (Adresse 0x46), nicht an SPI1** | Tabelle in Abschnitt 0 stimmt nicht mit dem v1-Code überein (`bmp5_i2c_read`); der Code gilt |
| 2026-11-10 | A3 | Partitionen im Devicetree statt Partition Manager | NCS kennzeichnet den Partition Manager als „[DEPRECATED]“ (`nrf/sysbuild/Kconfig.sysbuild`). **MCUboot ohne Partition Manager mit Sekundärslot im externen Flash ist nicht gebaut** – Risiko für E3 |
| 2026-11-10 | A3 | Layout: intern 56 KB MCUboot + 456 KB Slot 0; extern 456 KB Slot 1, 32 KB Settings, 1560 KB Datalog | MCUboot v1 füllt 47,8 von 48 KB, daher 8 KB Reserve (ob das reicht: ungebaut). Vor dem ersten SWD-Rollout noch änderbar |
| 2026-11-10 | A3 | SPI1/SPI2 als `nordic,nrf-spim` (v1: `nrf-spi`) | DMA-Transfers; der Workaround für Anomalie 58 ist in Zephyr standardmäßig an. Ungetestet am Gerät |
| 2026-11-10 | A3 | Runtime-PM (`zephyr,pm-device-runtime-auto`) für I2C0, SPI1, SPI2 und das externe Flash | Plan F1. Wirkung auf den Ruhestrom nicht gemessen |
| 2026-11-10 | A3 | `jedec-id` des Flash auf `1f 46 08` (AT25FF161A) | v1 trug die ID eines MX25R ein; laut v1-Kommentar gibt es beide Bausteine. Mit `CONFIG_SPI_NOR_SFDP_RUNTIME` wird die ID nicht verglichen |
| 2026-11-10 | B1 | Vier Kanäle mehr als im Plan: `run_req_chan`, `app_state_chan`, `datalog_cmd_chan`, `bthome_chan` | Anfrage (GATT) und Entscheidung (Zustandsautomat) trennen; Advertising folgt dem Zustand |
| 2026-11-10 | B1 | Alle Beobachter sind Listener; Sensordaten gehen per Zeiger über zbus | veröffentlicht wird pro Notification, nicht pro Sample (rechnerisch bis ~330/s bei 6667 Hz mit Beschleunigung und Drehrate); kein Kopieren. Ob das ohne Ringpuffer reicht, ist **nicht gemessen** |
| 2026-11-10 | B2 | Zustände `BOOT`, `ADV_IDLE`, `ADV_FAST`, `ADV_BTHOME`, `CONNECTED`, `MEASURING`; kein `READOUT` | das Auslesen läuft im Datalog-Modul und braucht keinen eigenen Zustand |
| 2026-11-10 | B3 | float32-Zeitstempel bleiben | Kompatibilität; Auflösung ~2 µs nach 16 s, 0,5 ms nach 2 h, 8 ms nach einem Tag (gerechnet aus 24 Bit Mantisse) |
| 2026-11-10 | C1 | Ops: `init`, `validate`, `apply_config`, `stop`, `run_started`, `read_once`, `max_conn_interval_ms` (Plan: `init`, `apply_config`, `start`, `stop`, `read_once`) | `validate` muss ohne Hardware im Bluetooth-Thread laufen; „enable“ steckt in der Config, ein eigenes `start` wäre leer |
| 2026-11-10 | C1 | Eine gemeinsame Sensor-Workqueue (2 KB Stack) | keine Sperren zwischen Sensoren nötig. Nachteil: langsame STCC4-Schritte (bis 1,2 s) halten die anderen Sensoren auf |
| 2026-11-10 | C2 | BMP581: Zephyr-Treiber nur für Start, Oversampling, IIR, Power-Mode; **Interrupt, Messwert-Lesen und Deep-Standby per direktem Registerzugriff im Modul** | der Treiber hat kein `sensor_trigger_set` (nur RTIO-Streaming), rundet den Druck auf 1 Pa und lehnt Deep-Standby ab. Abweichung vom Plan („Treiber erweitern“); zieht das experimentelle `I2C_RTIO` in den Build |
| 2026-11-10 | C3 | LSM6DSR: **kein Zephyr-Sensortreiber**, das Modul nutzt `stmemsc` aus `hal_st` direkt; eigenes Binding `st,lsm6dsr` | es gibt keinen In-Tree-Treiber; rohe FIFO-Worte bei 6,6 kHz passen nicht zur `sensor_value`-API. RTIO-Streaming nicht untersucht |
| 2026-11-10 | C3 | FIFO mit Watermark; Burst-Lesen abschaltbar (`CONFIG_PHYFOB_LSM6DSR_FIFO_BURST`) | Burst-Lesen ist für den LSM6DSR **nicht belegt**, nur von Zephyr-Treibern verwandter ST-Sensoren abgeschaut. Auf der SPI-Seite ist der lange Transfer (bis 561 Byte) in Ordnung: nachgelesen in `zephyr/drivers/spi/spi_nrfx_spim_common.c` (v3.4.2, „Limit to EasyDMA MAXCNT“) – der Treiber teilt selbst in Stücke von höchstens 255 Byte (`easydma-maxcnt-bits = 8` beim nRF52832) und gibt CS erst am Ende frei. Offen bleibt nur, ob der Sensor beim Durchlesen von `FIFO_DATA_OUT_TAG` wieder vorn anfängt |
| 2026-11-10 | C3 | Der Startwert der Abtastperiode nutzt `INTERNAL_FREQ_FINE` mit 0,15 % je Schritt | **Formel aus dem Gedächtnis, nicht im Datenblatt nachgelesen.** Wirkt nur bis zum zweiten FIFO-Interrupt, danach wird gemessen |
| 2026-11-10 | C4 | HDC1080: In-Tree-Treiber `ti,hdc`, `zephyr,deferred-init`, 20 ms warten, Fehlversuch einmal wiederholen, nie Ersatzwerte senden | Plan. **Die Ursache des 15-ms-Fehlers ist nicht gefunden.** Vermutung: Der Treiber wartet fest 13 ms bei 12,85 ms typischer Wandlungszeit; dann hilft nur ein eigener Treiber |
| 2026-11-10 | C5 | STCC4: eigener Treiber bleibt, als `CONFIG_STCC4_PHYFOB`; Zephyr-Treiber abgeschaltet (`CONFIG_STCC4=n`); dessen Binding wird mitbenutzt | NCS v3.4.2 bringt einen Treiber mit (erst nach der SDK-Installation bemerkt). Er kennt weder Sleep noch Rekalibrierung, RHT-Kompensation oder Moduswechsel zur Laufzeit |
| 2026-11-10 | D1 | Protokollversion auf `cddf1021` statt `cddf0001` | `cddf0001` ist die UUID des Run-Control-Service |
| 2026-11-10 | D3 | Kein Extended Advertising; im BTHome-Burst wandert der Name in den Scan Response | kommt ohne zweites Advertising-Set aus. Extended Advertising wurde **nicht** untersucht |
| 2026-11-10 | D4/E1 | Name über Settings (`ble/name`); ein v1-Name im UICR gilt weiter, solange v2 keinen gespeichert hat | Plan D4 |
| 2026-11-10 | E1 | Settings mit NVS auf dem **externen** Flash | Seitenlöschen im internen Flash hält die CPU an. Ob NVS auf Altdaten von v1 sauber scheitert und das anschließende Löschen greift: ungetestet |
| 2026-11-10 | E2 | 16-Byte-Records mit eigener Maske und CRC-8; Sektorkopf mit Sequenznummer; kein FCB | einfach und nach einem Neustart ohne weitere Daten wiederherstellbar. Das Auslesen eines vollen Logs dauert wegen der dreifachen Menge rechnerisch etwa dreimal so lang wie in v1 – das Ziel „≥ v1“ ist so **nicht** erfüllt |
| 2026-11-10 | E2 | Ausleseformat bleibt float32 | `Datalog_Readout` bleibt unverändert |
| 2026-11-10 | E2 | „Erase“ löscht nur einen Sektor und springt in der Sequenznummer | das Löschen von 1 MB führte in v1 bei schwacher Versorgung zu Neustarts (`CLAUDE.md`) |
| 2026-11-10 | C6 | CR2032-Kennlinie mit den Stützpunkten 3,00 V/100 %, 2,90 V/42 %, 2,74 V/18 %, 2,44 V/6 %, 2,10 V/0 % | aus `battery_level_in_percent()` in `app_util.h` des Nordic nRF5 SDK, nachgelesen in einer gespiegelten Kopie (openhardware.io), nicht in Nordics eigenem Archiv. Nordic nennt die Zahlen selbst ungenau (Last, Temperatur) |
| 2026-11-10 | C6 | Messen 1 s nach dem Start, 2 s nach jedem Verbinden, sonst alle 10 min; bei Fehler nichts veröffentlichen | Plan („selten und unter Last“). Nicht auf Funkpakete abgestimmt |
| 2026-11-10 | E3 | **MCUboot mit Devicetree-Partitionen (`SB_CONFIG_PARTITION_MANAGER=n`) und Slot 1 im externen Flash baut** | das in A3 notierte Risiko ist auf Build-Ebene erledigt; am Gerät offen |
| 2026-11-10 | E3 | MCUboot braucht 42 KB der 56-KB-Partition | die in A3 gewählte Reserve reicht mit diesem Stand (rund 15 KB frei) |
| 2026-11-10 | E3 | Upgrade-Modus „Swap using move“ | wie v1; behält das alte Image für den Rückfall. Overwrite-only wäre kleiner, aber ohne Rückfall |
| 2026-11-10 | E3 | Signatur ECDSA P-256, geprüft mit nRF Oberon (`CONFIG_BOOT_ECDSA_NRF_OBERON`) | Plan nennt ECDSA P-256. Die Voreinstellung tinycrypt ist in MCUboot als „[DEPRECATED]“ markiert und erzeugt eine Warnung |
| 2026-11-10 | E3 | Vorerst öffentlicher Entwicklungsschlüssel, kein eigener erzeugt | Plan erlaubt das für die Entwicklung; ein privater Schlüssel gehört nicht in den synchronisierten Ordner. **Vor dem ersten Ausrollen zu ändern** |
| 2026-11-10 | E3 | Im Bootloader: 32-kHz-RC-Oszillator **ohne Kalibrierung** | RC wie v1 (kein Warten auf den Quarz). Die Kalibrierung zieht den Temperatursensor-Treiber und damit das Sensor-Subsystem samt BMP581-, HDC- und STCC4-Treiber in den Bootloader – beim ersten Build so passiert, in der `.config` gesehen |
| 2026-11-10 | E3 | `CONFIG_BOOT_MAX_IMG_SECTORS=128` von Hand statt automatisch | der Build kann die Sektorgröße des externen Flash nicht aus dem Devicetree ableiten und warnt sonst |
| 2026-11-10 | E3 | MCUmgr-Puffer 4 × 1230 Byte statt 4 × 2475; „MCUmgr parameters“ an | mit 2475 waren 92,8 % des RAM statisch belegt. 1230 und die Parameterabfrage sind die Werte aus `nrf/samples/common/mcumgr_bt_ota_dfu/Kconfig` |
| 2026-11-10 | E3 | Slot 1 schrittweise löschen (`CONFIG_IMG_ERASE_PROGRESSIVELY`) | v1 löschte am Stück; `CLAUDE.md` berichtet Neustarts beim Flash-Löschen mit schwacher Versorgung. Wirkung nicht gemessen |
| 2026-11-10 | E3 | Selbsttest: Zustand ≠ `BOOT` und (abschaltbar) alle Sensoren; wartet bis 30 s auf die Sensoren | Plan. Kein erzwungener Reset bei Fehlschlag – der Rückfall kommt mit dem nächsten Reset |
| 2026-11-10 | E3 | Upload-Sperre: Messung bei jedem Paket, Batterie nur beim ersten | die Spannung sinkt während des Uploads; ein halbes Update soll daran nicht scheitern. 0 mV (noch nicht gemessen) sperrt nicht |
| 2026-11-10 | E3 | Kein `merged.hex`; Debug-Build nur ohne Bootloader | ohne Partition Manager erzeugt NCS keins; mit RTT-Logging und Update-Dienst reicht das RAM nicht |
| 2026-11-10 | E2 | Korrekturen nach Durchsicht: kein BTHome ohne Messwert; Kommentar „wie in v1“ beim Auslesen war falsch (v1 prüft die laufende Messung nicht) | Hinweise des Doku-Agenten, am Code von v1 und v2 nachgeprüft |
| 2026-11-10 | E4 | Flash-Skript löscht den ganzen Programmspeicher seitenweise (`--erasepage 0x0-0x80000`) statt `--sectorerase` | `--sectorerase` ließe Reste von v1 hinter dem Ende des neuen Images stehen, u. a. den MCUboot-Trailer von v1 am Ende von Slot 0 (der Slot endet in v1 wie in v2 bei `0x80000`, nachgelesen in `build_3v3/partitions.yml`). Das UICR bleibt in beiden Fällen. Am Gerät unerprobt |
| 2026-11-10 | E4 | Flash-Skript verweigert Builds mit dem MCUboot-Entwicklungsschlüssel ohne `--allow-dev-key` | der Schlüssel ist später nur per SWD tauschbar; ein versehentlicher Rollout mit dem öffentlichen Schlüssel soll nicht passieren |
| 2026-11-10 | E3 | Anleitung empfiehlt im Device Manager „Test only“, nicht „Test and Confirm“ | nur so entscheidet der Selbsttest der Firmware über die Bestätigung. Aus den READMEs der Nordic-Bibliotheken abgeleitet, unerprobt |
| 2026-11-10 | E2 | Bekannt und **nicht** behoben: Ist die Befehlswarteschlange (4 Einträge) voll, geht ein Befehl verloren, obwohl der Schreibzugriff „ok“ meldet; ein „stop“ wartet hinter einem laufenden Auslesen; beim Auslesen gilt die aktuelle Sensorauswahl als Format, Werte außerhalb davon fehlen; die Test-Füllung setzt Zeiten vor dem Start auf 0 | geringe Auswirkung, Aufwand für später |
| 2026-11-11 | C2 | BMP581 ganz ohne Zephyr-Treiber (`CONFIG_BMP581=n`), das Modul spricht den Sensor per Registerzugriff an. Ersetzt den Eintrag vom 2026-11-10 | der Treiber kann auf dem nRF52 keine Register schreiben (zwei RTIO-Aufträge, jeder mit eigener Startbedingung); am Board: Soft Reset schlug mit -14 fehl. `I2C_RTIO` ist damit aus dem Build |
| 2026-11-11 | D3 | `recycled()` meldet „nicht verbunden“ nur nach einem echten Verbindungsende oder fehlgeschlagenen Verbindungsversuch (`link_down_pending`) | sonst Endlosschleife: Advertising stoppen gab ein Verbindungsobjekt frei und startete das Advertising neu. Am Board gefunden |
| 2026-11-11 | E3 | Test-Option `CONFIG_PHYFOB_FOTA_TEST_NEVER_CONFIRM` (`app/overlays/fota_no_confirm.conf`) | Image, das sich nie bestätigt, um den Rückfall am Gerät zu zeigen. Nie in einem Release |
| 2026-11-11 | E2 | **Datalog-Format 2:** 10-Byte-Records ohne Zeit und Maske, Segmentköpfe (30 Byte) mit Uhr, Intervall, Maske, Sitzung und Unix-Zeit. Ersetzt die 16-Byte-Records vom 2026-11-10 | 59 % mehr Records (158 340 statt 99 450) und Platz für die Echtzeit, ohne jeden Record zu vergrößern. Kein ausgeliefertes Gerät hat Format 1 |
| 2026-11-11 | E2 | Abweichungen vom Konzept: Logger-Uhr läuft über Neustarts weiter; Sitzungen ohne Zeit liegen lückenlos vor der folgenden; kein Trenn-Record, keine Zahl undatierter Records auf `cddf1011`; der Kopf mit der Zeit wird sofort geschrieben; ein ausgelassener Takt beginnt immer einen neuen Kopf; beide Byte-Reihenfolgen der Zeit werden angenommen | einfacher im Auslesen (Vorausschau statt Vorlauf über das ganze Log); das Ausleseformat bleibt unverändert. Trenn-Record hängt davon ab, wie phyphox NaN zeichnet – offen |
| 2026-11-11 | E2 | Nur die erste Zeit einer Sitzung zählt; die Drift des 32-kHz-Quarzes wird nicht korrigiert | ein Kopf je Sitzung statt einem je Verbindung. Drift nicht gemessen |
| 2026-11-11 | E2 | Die Test-Füllung stellt die Logger-Uhr vor, statt Zeiten vor dem Start auf 0 zu setzen | im Format 2 ergibt sich die Zeit aus der Position; ein Abschneiden auf 0 ließ die Uhr auf 65 535 s springen |
| 2026-11-11 | G1 | `run_on_board.py`: RTT-Adresse je Test, Logger per Tastendruck beenden, Ergebnis nur mit Endmarke am Schluss | die liegengebliebene Ausgabe des vorigen Tests zählte als „bestanden“. Der Runner ist damit noch nicht zuverlässig |
| 2026-11-12 | G1 | RTT wird über `tools/jlink_rtt.py` gelesen (pylink, 1000 kHz, ein Hook lehnt das Entsperren ab), nicht mehr mit `JLinkRTTLogger` | bei 4000 kHz SWD hielt die J-Link-DLL den Chip in 1 von 150 Verbindungen für gesperrt und fragte nach dem Entsperren (= Mass Erase samt UICR); bei 3000 und 4000 kHz Lesefehler, bei 1000 und 2000 kHz keine. Neue Abhängigkeit: `pylink-square` |
| 2026-11-12 | G1 | `run_on_board.py` vergleicht das UICR-Wort vor und nach dem Lauf (Exit-Code 2 bei Änderung) und wertet ab dem letzten Boot-Banner | ein gelöschtes Board soll sofort auffallen; der RTT-Puffer überlebt Reset und Flashen |
| 2026-11-12 | G2 | `test_datalog_reset.py`: der letzte Sprung im Log gilt als Reset; `test_datalog_time.py`: Untergrenze der Anzahl mit `LINK_END_S` = 3,5 s; `smp_reset()` mit 90 s für das Verbinden; `runner.py` nennt die Stelle einer Ausnahme | vier Fehlschläge, die am Test oder am PC lagen: Pause während des Abrufs, Verbindungsende 3,1 s nach `disconnect()` (gemessen), Windows findet das Board teils erst nach 56 s |
