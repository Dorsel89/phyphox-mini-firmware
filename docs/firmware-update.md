# Firmware-Update (Anleitung)

!!! warning "Teilweise erprobt"
    Das Update per Funk lief an Board A50 vom PC aus (`tools/fota_update.py`, 2.0.0 → 2.0.1, auch der Rückfall
    bei unbestätigtem Image). Die Wege mit dem Handy und mit `smpmgr` sind aus der Dokumentation der Werkzeuge
    abgeleitet und nicht ausprobiert: Menünamen, Wartezeiten und Meldungen können anders aussehen. Wer einen
    dieser Wege zum ersten Mal geht, sollte ein Board nehmen, das er notfalls per Kabel neu flashen kann.

Diese Seite zeigt, wie man ein phyphox:mini, auf dem schon die Firmware v2 läuft, per Bluetooth aktualisiert.
Eine bebilderte Kurzanleitung für Lehrkräfte (App nRF Connect for Mobile) steht unter
[Firmware-Update per Smartphone](firmware-update-nrfconnect.md).
Wie der Mechanismus dahinter funktioniert (MCUboot, Tausch der Slots, Selbsttest), steht in
[FOTA](module/fota.md).

## Was man braucht

- die Datei `dfu_application.zip` aus dem Build (`build_v2_fota/dfu_application.zip`, siehe
  [Bauen](module/fota.md#bauen)); darin liegen `app.signed.bin` und `manifest.json`,
- ein Board mit Firmware v2 und genug Batterie,
- ein Handy mit der App **nRF Connect Device Manager** oder einen PC mit Bluetooth und `smpmgr`.

!!! danger "Signierschlüssel"
    Das Image muss mit demselben Schlüssel signiert sein wie der Bootloader auf dem Board, sonst lehnt das Board es
    ab. Ausgelieferte Images sind mit dem eigenen Schlüssel signiert; ein Build ohne Schlüsselangabe nimmt den
    öffentlichen Entwicklungsschlüssel und darf nicht verteilt werden, siehe
    [Signierschlüssel](module/fota.md#signierschlussel).

!!! warning "Boards mit Firmware v1"
    Ein Board, auf dem noch v1 läuft, lässt sich **nicht** per Bluetooth auf v2 bringen: Flash-Layout und Signatur
    sind anders. Es braucht einmal ein Update per Kabel, siehe [Flashen](bauen-und-flashen.md#flashen).

## Wann das Board einen Upload ablehnt

Das Board nimmt ein neues Image nur an, wenn:

| Bedingung | Was passiert | Was man tut |
|-----------|--------------|-------------|
| Keine Messung läuft | Sonst antwortet das Board mit dem SMP-Fehler `MGMT_ERR_EBUSY`, der Upload bricht ab. | Messung in phyphox beenden, Verbindung von phyphox trennen, neu starten. |
| Die Batterie ist nicht zu schwach (unter 2440 mV wird abgelehnt) | Antwort `MGMT_ERR_EBADSTATE`. Geprüft wird nur am Anfang des Uploads. | Frische Batterie einsetzen. |

Die Apps und Programme zeigen diese Fehler je nach Version unterschiedlich an, oft nur als „Error“ oder
„Operation not permitted“. Welche Meldung genau erscheint, ist nicht ausprobiert.
Mehr dazu steht unter [Wann ein Upload abgelehnt wird](module/fota.md#wann-ein-upload-abgelehnt-wird).

## Update mit dem Handy (nRF Connect Device Manager)

Die App gibt es für Android und iOS (Name: **nRF Connect Device Manager**, Hersteller Nordic Semiconductor).

1. Die Datei `dfu_application.zip` auf das Handy kopieren (zum Beispiel per Cloud-Ordner oder E-Mail).
2. Messung in phyphox beenden und phyphox verlassen, damit es keine Verbindung zum Board hält.
3. In nRF Connect Device Manager das Board suchen (Name `phyphox:mini <Buchstabe(n)><Nr.>`) und verbinden.
4. Im Bereich für das Image-Update (Firmware Upgrade) die Datei `dfu_application.zip` auswählen.
5. Die Betriebsart wählen (siehe unten): **„Test only“**.
6. Bei „Estimated swap time“ einen großen Wert eintragen (Vorschlag: 60 Sekunden). Die App wartet nach dem Reset so
   lange, bevor sie sich wieder verbindet. Der Standard ist 10 Sekunden (Quelle: Text in der App, siehe unten).
   Wie lange das Board in v2 für den Tausch braucht, ist nicht gemessen; in v1 dauerten Tausch und Neustart
   40 bis 75 Sekunden.
7. **Start** drücken. Das Board nicht bewegen und nicht ausschalten, bis die App fertig meldet.
8. Nach dem Neustart in der App (Bereich Images, „Read“) prüfen, dass die neue Version läuft und das Image als
   bestätigt („confirmed“) gilt.

### Welche Betriebsart?

Die App kennt vier Betriebsarten. Die Namen stehen im Quelltext der App
([strings_image_upgrade.xml](https://github.com/NordicSemiconductor/Android-nRF-Connect-Device-Manager/blob/main/sample/src/main/res/values/strings_image_upgrade.xml));
der Ablauf jeder Betriebsart ist in der
[README der iOS-Bibliothek](https://github.com/NordicSemiconductor/IOS-nRF-Connect-Device-Manager) und der
[README der Android-Bibliothek](https://github.com/NordicSemiconductor/Android-nRF-Connect-Device-Manager)
beschrieben. In der iOS-App heißen sie im Code `testAndConfirm`, `testOnly`, `confirmOnly`, `uploadOnly`; wie
die iOS-App sie beschriftet, ist nicht geprüft.

| Name in der Android-App | Ablauf | Für das phyphox:mini |
|-------------------------|--------|----------------------|
| **Test only** | hochladen, „zum Test“ markieren, Reset | **empfohlen** |
| Test and Confirm | hochladen, markieren, Reset, **die App bestätigt** | geht, aber schwächer, s. u. |
| Confirm only | hochladen, **sofort dauerhaft** markieren, Reset | nicht benutzen: kein Rückfall |
| No Revert | hochladen, Reset, ohne Markierung | nicht benutzen: das Board bleibt auf der alten Firmware |

**Warum „Test only“?** In [fota.c](../app/src/fota/fota.c) bestätigt sich das neue Image selbst
(`boot_write_img_confirmed()`), erst wenn der Zustandsautomat `BOOT` verlassen hat und alle vier Sensoren
geantwortet haben (bis 30 Sekunden Wartezeit). Mit „Test only“ entscheidet allein dieser Selbsttest. Bei „Test and
Confirm“ würde die App das Image bestätigen, sobald sie sich wieder verbunden hat. Das kann passieren, bevor der
Selbsttest fertig ist. Dann wäre der Selbsttest wirkungslos. (Dass die App sich so verhält, folgt aus der Beschreibung
„Upload, test, reset, confirm“ in der README; am Gerät ist das nicht geprüft.)

**Was, wenn das Image sich nicht bestätigt?** Dann steht es nach dem Neustart als „Test“ im Slot 0 und der alte
Stand liegt in Slot 1. Beim **nächsten Reset** (auch Batterie raus und wieder rein) tauscht MCUboot zurück, und die
alte Firmware läuft wieder. Typische Gründe: ein Sensor antwortet nicht, oder Bluetooth kommt nicht hoch. Ein Gerät mit
defektem Sensor kann deshalb gar kein Update behalten (offene Entscheidung, siehe
[FOTA](module/fota.md#selbsttest)).

!!! note "Nicht herausgefunden"
    Ob die App nach „Test only“ auf das Ende des Selbsttests wartet oder sofort „fertig“ meldet, ist nicht belegt.
    Deshalb Schritt 8: immer selbst nachsehen, ob das Image bestätigt ist.

## Update am PC mit smpmgr

`smpmgr` ist ein Python-Programm (`pip install smpmgr`). Die Befehle unten sind gegen `smpmgr --help` der Version
0.18.1 geprüft, **nicht** am Board.

Das Zip muss zuerst entpackt werden. Die Datei darin heißt `app.signed.bin`. Das Board wird mit `--ble` angegeben,
entweder mit der Bluetooth-Adresse oder mit dem Namen (`"phyphox:mini A19"`). Die Option `--ble` steht **vor** dem
Befehl.

```bash
# 1. Zustand lesen (welches Image läuft, ist es bestätigt?)
smpmgr --ble "phyphox:mini A19" --timeout 30 image state-read

# 2. hochladen (landet in Slot 1, dauert einige Minuten)
smpmgr --ble "phyphox:mini A19" --timeout 30 image upload app.signed.bin

# 3. Zustand lesen: jetzt erscheint das neue Image mit seinem SHA-256-Hash
smpmgr --ble "phyphox:mini A19" --timeout 30 image state-read

# 4. den Hash des neuen Images „zum Test“ markieren
smpmgr --ble "phyphox:mini A19" --timeout 30 image state-write <hash aus Schritt 3>

# 5. Reset: MCUboot tauscht und startet das neue Image auf Probe
smpmgr --ble "phyphox:mini A19" os reset

# 6. nach 1 bis 2 Minuten: Zustand lesen, das neue Image muss aktiv und bestätigt sein
smpmgr --ble "phyphox:mini A19" --timeout 30 image state-read
```

`--timeout 30` ist eine Vorsichtsmaßnahme (Standard: 2 Sekunden), kein geprüfter Wert. Wie lange der Upload dauert, ist
für v2 nicht gemessen.

Schritt 6 zeigt, ob der Selbsttest bestanden ist: Erst wenn dort `confirmed` steht, ist das Update dauerhaft. Steht das
neue Image noch „active“ ohne „confirmed“, vielleicht eine halbe Minute warten und noch einmal lesen (Sensoren-Wartezeit
bis 30 Sekunden). Bleibt es dabei, tauscht das Board beim nächsten Reset zurück.

!!! warning "Nicht `smpmgr upgrade` mit Standardwerten"
    In v1 hat `smpmgr upgrade` das Image hochgeladen und das Board neu gestartet, **ohne** das Image zu markieren. Das
    Board blieb auf der alten Firmware. Das ist auch in der Version 0.18.1 so: Die Hilfe von `upgrade` behauptet
    zwar, ohne `--confirm` werde „zum Test“ markiert, im Quelltext (`smpmgr/main.py`) wird das Image aber nur bei
    `--slot` ungleich 0 oder mit `--confirm` markiert. `--confirm` ist keine Lösung: Es markiert das Image sofort als
    dauerhaft und schaltet den Rückfall ab. Deshalb die Einzelschritte oben benutzen.

### Alternative: mcumgr

Das Go-Programm `mcumgr` hat die Befehle `image list`, `image upload <Datei>`, `image test <hash>`, `image confirm`
und `reset` (aus `mcumgr image --help` und `mcumgr reset --help` der lokal installierten Version). Der Ablauf ist derselbe
wie oben: hochladen, mit `image test` markieren, `reset`, mit `image list` prüfen. Die Verbindungsangaben für
Bluetooth (`--conntype ble`, Gerätename mit `--name`) und ob das auf Windows überhaupt geht, sind nicht geprüft.
Nach Hinweisen in der Zephyr-/Nordic-Dokumentation unterstützt `mcumgr` über Bluetooth nur Linux und macOS (nicht
nachgeprüft). `smpmgr` ist deshalb der bessere Weg.

### Viele Boards: `ble_ota_flasher`

Für viele Boards hintereinander gibt es die Skripte in `ble_ota_flasher/`. Sie sind für v1 geschrieben und mit v2
nicht ausprobiert. Beim Lesen des Codes fiel ein Punkt auf, der vor dem Einsatz mit v2 zu ändern ist:

!!! warning "Der Flasher bestätigt das Image selbst"
    `batch_ota_update.py` wartet nach dem Reset 45 Sekunden und bestätigt das neue Image dann von außen, wenn es
    noch nicht bestätigt ist. Damit hebelt es den Selbsttest von v2 aus: Ein Image, das sich wegen eines Fehlers
    nicht selbst bestätigt, würde trotzdem dauerhaft. Für v2 soll der Flasher nur prüfen, **ob** das Image
    bestätigt ist, und sonst einen Fehler melden.

Die übrigen Unterschiede (Gerätename ohne Zeilenumbruch, kleinerer Puffer, schrittweises Löschen, Versionsangabe)
sollten nach dem Code keine Änderung brauchen.

## Kann phyphox selbst ein Update anstoßen?

**Nein, nach allem, was dokumentiert und im Quelltext zu sehen ist.** Stand der Recherche: 2026-11-10.

- Die phyphox-Apps haben keinen Update-Mechanismus für Bluetooth-Geräte. Im Quelltext der
  [Android-App](https://github.com/phyphox/phyphox-android) und der [iOS-App](https://github.com/phyphox/phyphox-ios)
  gibt es keine Datei und keine Abhängigkeit mit `DFU`, `mcumgr`, `firmware` oder `nordic` im Namen
  (Dateilisten per GitHub-API durchsucht, am 2026-11-10).
- Der Bluetooth-Ausgang eines Experiments schreibt nur Werte aus Datenpuffern in eine Characteristic, einmal je
  Auswertungsdurchlauf oder auf Knopfdruck
  ([BluetoothOutput.kt](https://github.com/phyphox/phyphox-android/blob/master/app/src/main/java/de/rwth_aachen/phyphox/Bluetooth/BluetoothOutput.kt)).
  Ein Update bräuchte darüber hinaus: eine Datei als Datenquelle, das SMP-Rahmenformat mit den Antworten des Boards
  (Notifications) und eine Steuerung des Ablaufs nach diesen Antworten. Das bietet das Experimentformat nicht.
  Das ist eine Einschätzung aus dem Code, **nicht ausprobiert**.
- Die Wiki-Seite zur Bluetooth-Einbindung (`phyphox.org/wiki`) ließ sich nicht abrufen (Fehler 404); dort ist also
  nichts geprüft.

Praktisch heißt das: Updates laufen über nRF Connect Device Manager oder `smpmgr`, nicht über phyphox.

## Wo im Code?

- [app/src/fota/fota.c](../app/src/fota/fota.c) – Selbsttest (`confirm_work_handler()`, `app_state_cb()`) und
  Upload-Sperre (`upload_cb()`)
- [app/src/fota/Kconfig](../app/src/fota/Kconfig) – Batterieschwelle, Sensor-Bedingung, Puffergröße
- [app/sysbuild.conf](../app/sysbuild.conf) – Tausch-Modus „Swap using move“
- [app/src/ble/adv.c](../app/src/ble/adv.c) – SMP-UUID in der Scan Response (fehlt während eines BTHome-Bursts)
