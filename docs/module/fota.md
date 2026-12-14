# FOTA (Firmware-Update per Funk)

!!! warning "Nicht auf Hardware getestet"
    Diese Seite beschreibt den Code. Die Firmware v2 ist auf keinem Gerät gelaufen, und **kein einziges Update
    wurde ausprobiert**. Gesichert ist nur: Bootloader und Anwendung lassen sich zusammen bauen.

!!! danger "Entwicklungsschlüssel"
    Der Build signiert die Images mit dem Schlüssel, der MCUboot beiliegt. Dieser Schlüssel ist öffentlich: Jeder kann
    damit ein Image signieren, das das Gerät annimmt. **Solche Images dürfen nicht ausgeliefert werden.** Der Schlüssel
    steckt im Bootloader und lässt sich später nur per Kabel (SWD) tauschen. Vor dem ersten Ausrollen von v2 braucht es
    deshalb einen eigenen Schlüssel, siehe [Signierschlüssel](#signierschlussel).

## Aufgabe

FOTA (Firmware Over The Air) lädt eine neue Firmware per Bluetooth auf das Gerät. Drei Bausteine arbeiten zusammen:

- **MCUboot** ist der Bootloader: ein kleines Programm, das nach jedem Reset zuerst läuft, die Signatur der Firmware
  prüft und sie dann startet.
- **MCUmgr** mit dem Protokoll **SMP** ist der Teil von Zephyr, der die neue Firmware per Bluetooth entgegennimmt und
  in den zweiten Speicherplatz (Slot 1, im externen Flash) schreibt.
- Das Modul [fota.c](../../app/src/fota/fota.c) trifft die beiden Entscheidungen, die es nur beim phyphox:mini gibt:
  wann ein Upload erlaubt ist und wann sich eine neue Firmware als funktionierend bestätigt.

## Ablauf eines Updates

1. Der Client (Handy oder PC) lädt das neue Image hoch. Es landet in Slot 1.
2. Der Client markiert das Image „zum Test“ und löst einen Reset aus.
3. MCUboot prüft die Signatur, tauscht den Inhalt von Slot 0 und Slot 1 und startet das neue Image auf Probe.
4. Das neue Image macht seinen Selbsttest und **bestätigt sich**.
5. Bestätigt es sich nicht, tauscht MCUboot beim nächsten Reset zurück. Das alte Image läuft wieder.

Der Tausch-Modus heißt „Swap using move“ (`SB_CONFIG_MCUBOOT_MODE_SWAP_USING_MOVE` in
[sysbuild.conf](../../app/sysbuild.conf)), wie in Firmware v1.

!!! warning "Nie nur hochladen und neu starten"
    Ohne Schritt 2 („zum Test markieren“) bleibt das Gerät auf der alten Firmware. Genau das macht `smpmgr upgrade`
    mit Standardwerten. Für v1 gibt es dafür die Skripte im Ordner `ble_ota_flasher/`. Ob sie mit v2 unverändert
    funktionieren, ist nicht ausprobiert.

## Selbsttest

`app_state_cb()` wartet, bis der Zustandsautomat den Zustand `BOOT` verlässt. Das heißt: Bluetooth läuft, das Gerät
ist für ein weiteres Update erreichbar. Danach prüft `confirm_work_handler()`:

- Ist das laufende Image schon bestätigt, passiert nichts.
- Mit `CONFIG_PHYFOB_FOTA_CONFIRM_NEEDS_SENSORS` (Standard: an) müssen außerdem alle vier Sensoren beim Start
  geantwortet haben (`phyfob_sensor_init_status()`). Das Modul wartet darauf höchstens 30 Sekunden.
- Sind die Bedingungen erfüllt, ruft es `boot_write_img_confirmed()` auf.

!!! note "Noch offen: Was tun bei defektem Sensor?"
    Mit der Sensor-Bedingung kann ein Gerät, dem ein Sensor fehlt oder dessen Sensor defekt ist, **kein Update mehr
    behalten**: Jede neue Firmware wird beim nächsten Reset wieder ersetzt. Das Gerät bleibt benutzbar, aber auf dem
    alten Stand. Ob das gewollt ist, ist eine offene Entscheidung (siehe Arbeitsplan). Abschalten:
    `CONFIG_PHYFOB_FOTA_CONFIRM_NEEDS_SENSORS=n`.

## Wann ein Upload abgelehnt wird

`upload_cb()` wird von MCUmgr für jedes ankommende Stück des Images gefragt.

| Bedingung | geprüft | Antwort an den Client |
|-----------|---------|-----------------------|
| Eine Messung läuft (Zustand `MEASURING`) | bei jedem Stück | SMP-Fehler `MGMT_ERR_EBUSY` |
| Batterie unter `CONFIG_PHYFOB_FOTA_MIN_BATTERY_MV` | nur beim ersten Stück | SMP-Fehler `MGMT_ERR_EBADSTATE` |

Startet während eines Uploads eine Messung, bricht der Upload ab. Die Batterie wird nur am Anfang geprüft, weil die
Spannung während des Uploads selbst absinkt und ein halbes Update nicht daran scheitern soll. Solange noch keine
Batteriemessung vorliegt (in der ersten Sekunde nach dem Start), wird nicht abgelehnt.

!!! note "Noch offen"
    Die Schwelle von 2440 mV ist ein erster Ansatz: Dort erreicht die Kennlinie des [Power-Moduls](power.md) 6 %.
    Sie ist nicht durch Messungen belegt. Bekannt ist aus v1 nur, dass Geräte mit schwacher Versorgung beim Löschen
    von Flash neu starten.

## Dateien

| Datei | Inhalt |
|-------|--------|
| [app/src/fota/fota.c](../../app/src/fota/fota.c) | Selbsttest und Upload-Sperre |
| [app/src/fota/Kconfig](../../app/src/fota/Kconfig) | schaltet MCUmgr ein, Einstellungen des Moduls |
| [app/sysbuild.conf](../../app/sysbuild.conf) | Bootloader an, Tausch-Modus, Signaturart |
| [app/sysbuild/mcuboot.conf](../../app/sysbuild/mcuboot.conf) | Ergänzungen zur Konfiguration von MCUboot (externer Flash) |
| [boards/phyphox/phyfob/phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) | Flash-Layout mit den Slots |
| [app/src/ble/adv.c](../../app/src/ble/adv.c) | SMP-Service-UUID in der Scan Response |

## Bauen

Das Modul gibt es nur in einem Build **mit** Bootloader (Sysbuild baut Bootloader und Anwendung zusammen):

```bash
source tools/env.sh
west build -b phyfob/nrf52832 -d build_v2_fota --sysbuild app; echo "exit=$?"
```

| Ergebnis | Datei |
|----------|-------|
| Bootloader | `build_v2_fota/mcuboot/zephyr/zephyr.hex` |
| Anwendung, signiert, zum Flashen per Kabel | `build_v2_fota/app/zephyr/zephyr.signed.hex` |
| Update-Paket für den Upload per Bluetooth | `build_v2_fota/dfu_application.zip` |

Eine einzelne `merged.hex` wie in v1 entsteht nicht mehr; per Kabel sind beide Hex-Dateien zu flashen. Das
übernimmt `tools/flash_v2.py`, siehe [Flashen](../bauen-und-flashen.md#flashen).

Größen des Standes vom 2026-11-10 (NCS v3.4.2): MCUboot 42 136 Byte von 56 KB, Anwendung 174 600 Byte von 456 KB
(RAM 55 824 Byte von 64 KB).

Ein Build mit `--no-sysbuild` enthält weder Bootloader noch Update-Dienst. Er ist für die Entwicklung gedacht
(zum Beispiel der Debug-Build mit RTT-Ausgabe) und wirbt dann auch nicht mit der SMP-UUID.

## Konfiguration

Das Flash-Layout steht im Devicetree, nicht mehr im Partition Manager des nRF Connect SDK (der dort als veraltet
markiert ist). Es gilt für alle späteren Updates per Funk und darf nicht mehr geändert werden, sobald Geräte mit v2
im Einsatz sind:

| Flash | Offset | Größe | Inhalt |
|-------|--------|-------|--------|
| intern (512 KB) | `0x00000` | 56 KB | MCUboot |
| intern | `0x0E000` | 456 KB | Anwendung (Slot 0) |
| extern (2 MB) | `0x000000` | 456 KB | Update-Slot (Slot 1, so groß wie Slot 0) |
| extern | `0x072000` | 32 KB | Settings (NVS) |
| extern | `0x07A000` | 1560 KB | Datalog |

Das Layout unterscheidet sich von v1. Deshalb muss ein Gerät mit v1 **einmal per SWD** geflasht werden.

| Kconfig | Standard | Bedeutung |
|---------|----------|-----------|
| `CONFIG_PHYFOB_FOTA` | an, wenn mit Bootloader gebaut | Modul und MCUmgr einbauen |
| `CONFIG_PHYFOB_FOTA_CONFIRM_NEEDS_SENSORS` | an | Selbsttest verlangt alle Sensoren |
| `CONFIG_PHYFOB_FOTA_MIN_BATTERY_MV` | 2440 | Upload-Sperre bei schwacher Batterie, 0 schaltet sie ab |
| `CONFIG_IMG_ERASE_PROGRESSIVELY` | an | Slot 1 wird während des Uploads Sektor für Sektor gelöscht, nicht 456 KB auf einmal (v1: auf einmal) |
| `CONFIG_MCUMGR_TRANSPORT_NETBUF_SIZE` | 1230 | Puffer für Update-Pakete (v1: 2475). Der Client fragt die Größe ab. |

Das Gerät wirbt in der Scan Response mit der UUID des SMP-Service `8d53dc1d-1db7-4cd3-868b-8a527460aa84`.
Das nutzen Update-Werkzeuge, um das Gerät zu finden. Während eines BTHome-Bursts fehlt die UUID.
Der Zugriff braucht keine Kopplung (Pairing), wie in v1.

## Signierschlüssel

MCUboot startet nur Images, deren Signatur zu dem öffentlichen Schlüssel passt, der in MCUboot selbst eingebaut ist.
Signaturart ist ECDSA P-256 (v1: RSA-2048 mit dem ebenfalls öffentlichen Standardschlüssel). Solange in
[sysbuild.conf](../../app/sysbuild.conf) keine Schlüsseldatei steht, nimmt der Build die Datei `root-ec-p256.pem`
aus dem MCUboot-Quelltext und warnt beim Bauen („Using default MCUboot signing key file“).

Seit dem 13. November 2026 gibt es einen eigenen Schlüssel (ECDSA P-256, erzeugt mit `imgtool keygen -t ecdsa-p256`).
Die Datei liegt **außerhalb des Repos** und wird nie eingecheckt. Der Pfad steht deshalb nicht in `sysbuild.conf`,
sondern wird beim Bauen übergeben:

```bash
rm -rf build_v2_fota
west build -b phyfob/nrf52832 -d build_v2_fota --sysbuild app --   -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"<absoluter Pfad>/phyphox-mini-signing.pem\"
```

Prüfen:

- Die Warnung „Using default MCUboot signing key file“ erscheint beim Bauen nicht.
- `python tools/flash_v2.py --dry-run` meldet „Schlüssel: eigener Schlüssel“.
- `imgtool.py verify -k <Schlüsseldatei> build_v2_fota/app/zephyr/zephyr.signed.bin` meldet „Image was correctly validated“.

!!! danger "Schlüssel sichern"
    Der öffentliche Teil steckt fest im Bootloader jedes so geflashten Boards. **Jedes spätere Update** muss mit
    derselben Datei signiert werden. Geht sie verloren, lassen sich die Boards nur noch per Kabel aktualisieren.
    Wird sie öffentlich, kann jeder in Bluetooth-Reichweite eigene Firmware aufspielen (SMP verlangt keine
    Anmeldung). Deshalb zwei Sicherungen an getrennten Orten, nicht in einem geteilten oder öffentlichen Ordner.

Boards, die mit dem Entwicklungsschlüssel geflasht wurden, nehmen Images mit dem eigenen Schlüssel nicht an und
müssen einmal per Kabel neu geflasht werden.

## Stromsparen

!!! note "Noch offen"
    Nichts gemessen. Der Update-Slot im externen Flash wird nur während eines Updates beschrieben. Während eines
    Uploads fordert MCUmgr ein kurzes Verbindungsintervall an (`CONFIG_MCUMGR_TRANSPORT_BT_CONN_PARAM_CONTROL`);
    wie sich das mit der automatischen Wahl der Verbindungsparameter im [Bluetooth-Modul](ble.md) verträgt,
    ist nicht ausprobiert.

## Was noch fehlt

- jeder Test am Gerät: Upload, Tausch, Selbsttest, Rückfall bei einem absichtlich defekten Image,
- Test der [Update-Anleitung](../firmware-update.md) (Handy und PC); sie ist geschrieben, aber nicht ausprobiert,
- Test des Flash-Skripts für den einmaligen Umstieg von v1 per Kabel
  ([Flashen](../bauen-und-flashen.md#flashen)); es ist geschrieben, aber nur im Probelauf gelaufen,
- ein Update per Funk mit dem eigenen Schlüssel (bisher nur mit dem Entwicklungsschlüssel ausprobiert).

## Wo im Code?

- [app/src/fota/fota.c](../../app/src/fota/fota.c) – `app_state_cb()`, `confirm_work_handler()`, `upload_cb()`
- [app/sysbuild.conf](../../app/sysbuild.conf), [app/sysbuild/mcuboot.conf](../../app/sysbuild/mcuboot.conf) – Bootloader
- [boards/phyphox/phyfob/phyfob.dts](../../boards/phyphox/phyfob/phyfob.dts) – Partitionen
- [app/src/ble/adv.c](../../app/src/ble/adv.c) – SMP-UUID im Advertising
