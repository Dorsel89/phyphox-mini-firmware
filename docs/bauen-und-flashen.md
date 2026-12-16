# Bauen und Flashen

!!! note "Stand: NCS v3.4.2"
    `west.yml` pinnt NCS v3.4.2, und die Firmware baut damit, auch mit Bootloader. Mit v3.3.0 baut der Quellbaum
    nicht mehr. Ohne Angabe eines Schlüssels signiert der Build mit dem öffentlichen MCUboot-Entwicklungsschlüssel;
    solche Images dürfen nicht ausgeliefert werden. Für ein Release den eigenen Schlüssel angeben, siehe
    [Signierschlüssel](module/fota.md#signierschlussel).

## Voraussetzungen

- **nRF Connect SDK v3.4.2** (die Version steht in [west.yml](../west.yml)). Installation über
  nrfutil (`nrfutil sdk-manager install v3.4.2`) oder den Toolchain Manager von Nordic.
  Das Skript `tools/env.sh` erwartet das SDK unter `C:/ncs/<Version>` und die Toolchain unter
  `C:/ncs/toolchains` (anderer Ort: Umgebungsvariable `NCS_ROOT`).
- **Git Bash** (das Skript ist ein Bash-Skript) und Python.
- Zum Flashen und für RTT-Logs ein J-Link-Adapter.

## Lokal bauen (ohne west-Workspace)

Das Repository liegt in einem Cloud-Ordner (Sciebo). Deshalb wird das SDK **nicht** neben dem
Repository ausgecheckt, sondern das bereits installierte SDK benutzt.

```bash
# Git Bash, im Wurzelordner des Repositories
source tools/env.sh            # nimmt die NCS-Version aus west.yml (v3.4.2)
source tools/env.sh v3.4.2     # oder eine installierte Version ausdrücklich nennen

west build -b phyfob/nrf52832 -d build_v2 --no-sysbuild app
```

Das ist der Entwicklungs-Build ohne Bootloader. Den Build mit Bootloader beschreibt der nächste Abschnitt.

`tools/env.sh` setzt `PATH`, `ZEPHYR_BASE` und die Toolchain-Variablen. Außerdem trägt es das
Repository über `EXTRA_ZEPHYR_MODULES` als Zephyr-Modul ein. Dadurch findet Zephyr das Board,
die eigenen Treiber und die Devicetree-Bindings (siehe [zephyr/module.yml](../zephyr/module.yml)).

`-b phyfob/nrf52832` bedeutet: Board `phyfob`, SoC `nrf52832`. Das Board liegt in
[boards/phyphox/phyfob/](../boards/phyphox/phyfob/).

### Debug-Build (Logs über RTT)

```bash
west build -b phyfob/nrf52832 -d build_v2 --no-sysbuild app -- -DEXTRA_CONF_FILE=overlays/debug.conf
```

[app/overlays/debug.conf](../app/overlays/debug.conf) schaltet Logging über SEGGER RTT ein
und den Thread Analyzer, der die Stackgrößen misst.
Das kostet Strom und Flash. Ein solcher Build wird nie ausgeliefert.

Das Log liest `python tools/rtt_log.py` (siehe [tools/README.md](../tools/README.md)).

!!! danger "SEGGER-Programme können das Board löschen"
    J-Link RTT Viewer, `JLinkRTTLogger`, J-Link Commander und Ozone fragen „Do you want to unsecure
    the device?“, wenn sie den Chip für lesegeschützt halten. **Ja löscht den ganzen Chip**, auch den
    Gerätenamen im UICR. Wer in dem Fenster einmal „Do not show this message again“ angekreuzt hat,
    wird nicht mehr gefragt: Die Antwort von damals wird ohne Rückfrage wiederholt.

    Am Board A50 hielt die J-Link-Software den Chip bei 4000 kHz SWD-Takt in 1 von 150 Verbindungen
    fälschlich für gesperrt (gemessen am 12. November 2026, J-Link EDU Mini), und Speicherzugriffe
    lieferten bei 3000 und 4000 kHz Fehler und gekippte Bits. Bei 1000 und 2000 kHz gab es keinen Fehler.
    Am Tag davor wurde dasselbe Board so gelöscht.

    Deshalb: `tools/rtt_log.py` statt der SEGGER-Programme benutzen (es lehnt die Frage ab und arbeitet
    mit 1000 kHz). Wer doch ein SEGGER-Programm nimmt, stellt höchstens 1000 kHz ein und beantwortet
    die Frage mit Nein. `nrfjprog` stellt die Frage nicht.

Die Release-Konfiguration [app/prj.conf](../app/prj.conf) hat Logging, Konsole und UART aus.
Den Debug-Build gibt es nur ohne Bootloader.

### Build mit Bootloader (Sysbuild)

Sysbuild baut MCUboot und die Anwendung zusammen. Das ist die Variante mit Update per Funk
([FOTA](module/fota.md)):

```bash
source tools/env.sh
west build -b phyfob/nrf52832 -d build_v2_fota --sysbuild app
```

Der Build läuft mit NCS v3.4.2 durch. Ergebnis:

- `build_v2_fota/mcuboot/zephyr/zephyr.hex` ist der Bootloader.
- `build_v2_fota/app/zephyr/zephyr.signed.hex` ist die signierte Anwendung.
- `build_v2_fota/dfu_application.zip` ist das Update-Paket für den Upload per Bluetooth.

Eine einzelne `merged.hex` wie in v1 entsteht nicht mehr. Die Konfiguration steht in
[app/sysbuild.conf](../app/sysbuild.conf) und [app/sysbuild/mcuboot.conf](../app/sysbuild/mcuboot.conf).

## Mit west-Workspace (CI, frische Klone außerhalb von Sciebo)

Diese Variante steht als Kommentar in [west.yml](../west.yml):

```bash
mkdir phyphox-mini-ws && cd phyphox-mini-ws
git clone https://github.com/Dorsel89/phyphox-mini-firmware
west init -l phyphox-mini-firmware
west update
west build -b phyfob/nrf52832 --sysbuild phyphox-mini-firmware/app
```

!!! warning "Nie `west init` in einem Cloud-Ordner"
    `west update` lädt mehrere GB SDK-Quellen neben das Repository. In einem synchronisierten
    Ordner (Sciebo, OneDrive, Dropbox) wird das alles hochgeladen und blockiert die Synchronisation.
    Dafür gibt es `tools/env.sh`.

!!! note "Noch offen"
    Der Workspace-Aufruf mit `--sysbuild` wurde nicht ausprobiert. Gebaut wurde die Sysbuild-Variante
    bisher nur über `tools/env.sh` (siehe oben).

## Flashen

!!! note "Erprobt"
    Mit dem Skript unten wurden im November 2026 56 Boards auf 2.0.0 geflasht, die meisten davon neu
    (mit `--serial`). Protokoll: [tools/flash_v2_history.csv](../tools/flash_v2_history.csv).

Das Flash-Layout von v2 unterscheidet sich von v1 (Kommentar in
[phyfob.dts](../boards/phyphox/phyfob/phyfob.dts)), ebenso Bootloader und Signatur. Ein Gerät mit v1
muss deshalb **einmal per Kabel (SWD, J-Link)** geflasht werden. Danach laufen Updates per Bluetooth,
siehe [Firmware-Update](firmware-update.md).

### Mit Bootloader: `tools/flash_v2.py`

Voraussetzung: ein Build mit Bootloader in `build_v2_fota` (siehe oben), `nrfjprog` im Pfad, J-Link
angeschlossen, Board mit Strom versorgt.

```bash
python tools/flash_v2.py --dry-run          # nur Hex-Dateien prüfen und Befehle anzeigen
python tools/flash_v2.py --allow-dev-key    # ein Board flashen, der Name bleibt
python tools/flash_v2.py --serial A19       # neues Board: zusätzlich die Seriennummer schreiben
python tools/flash_v2.py --serial AB19      #   … auch mit zwei Buchstaben
python tools/flash_v2.py --loop             # viele Boards nacheinander, jedes behält seinen Namen
python tools/flash_v2.py --loop --serial W01   # viele neue Boards: W01, W02, W03, …
```

Das Skript arbeitet je Board diese Schritte ab und bricht beim ersten Fehler ab:

1. Es liest die beiden UICR-Register mit dem Namen (`0x10001080` Seriennummer, `0x10001084` eigener
   Name aus v1).
2. Es löscht den Programmspeicher seitenweise (`0x00000`–`0x80000`). Das UICR bleibt dabei erhalten.
   `--eraseall`, `--recover` und `--chiperase` benutzt es nie, denn sie löschen den Namen.
3. Es schreibt den Bootloader und die signierte Anwendung und vergleicht beide mit dem Flash-Inhalt.
4. Mit `--serial` schreibt es die Seriennummer, wenn das Board noch keine hat. Eine vorhandene
   Seriennummer ändert es nicht. Die Seriennummer besteht aus ein oder zwei Buchstaben und einer
   zweistelligen Nummer (`A19` → `0x00410013`, `AB19` → `0x41420013`). Zwei Buchstaben zeigt erst die
   Firmware v2 an; v1 (und ihr `flash.bat`) kennt nur einen Buchstaben und ließe den ersten weg.
5. Es liest das UICR noch einmal und vergleicht es mit Schritt 1.
6. Es löst einen Reset aus. Ohne ihn bliebe das Board stehen, weil `nrfjprog` die CPU für
   Speicherzugriffe anhält.

Vor dem ersten Schritt prüft das Skript, dass die Hex-Dateien nur in ihre Partition schreiben, und
zeigt Version und Signierschlüssel an. Ist der Build mit dem öffentlichen Schlüssel von MCUboot
signiert, flasht es nur mit `--allow-dev-key`. Jeder Lauf wird in `tools/flash_v2_history.csv`
protokolliert.

Was beim Umstieg von v1 verloren geht oder liegen bleibt:

- Das **Datalog** von v1 ist danach nicht mehr auslesbar. Vorher mit `Datalog_Readout` sichern.
- Ein **eigener Name** aus v1 steht im UICR und gilt in v2 weiter, bis in v2 ein neuer gesetzt wird.
- Das **externe Flash** ist per Kabel nicht erreichbar. Die alten Daten von v1 liegen beim ersten
  Start von v2 noch dort. Board W04 lief vorher mit 1.1.3 und hat nach dem Umstieg den Hardware-Check
  mit v2 bestanden (ohne Flash-Test). Gezielt geprüft, wie v2 mit den Altdaten umgeht (Settings,
  Datalog, Update-Slot), ist nicht.

### Ohne Bootloader (Entwicklung)

```bash
nrfjprog --family NRF52 --program build_v2/zephyr/zephyr.hex --sectorerase --verify --reset
```

Dieses Image liegt ab Adresse `0x0` und startet ohne MCUboot. `--sectorerase` löscht nur die Seiten,
die das Image belegt; das UICR bleibt. Nie `--eraseall` verwenden.

## Wo im Code?

- [tools/env.sh](../tools/env.sh) – Umgebung für Git Bash
- [tools/flash_v2.py](../tools/flash_v2.py) – Flashen per Kabel mit Bootloader
- [west.yml](../west.yml) – Manifest, pinnt die NCS-Version
- [zephyr/module.yml](../zephyr/module.yml) – macht das Repository zu einem Zephyr-Modul
- [app/CMakeLists.txt](../app/CMakeLists.txt), [app/prj.conf](../app/prj.conf) – Build der Anwendung
- [app/overlays/debug.conf](../app/overlays/debug.conf) – Debug-Zusatz
- [boards/phyphox/phyfob/](../boards/phyphox/phyfob/) – Board
