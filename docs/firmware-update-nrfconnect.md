# phyphox:mini – Firmware-Update per Smartphone

*English summary: update the phyphox:mini over Bluetooth with the app
nRF Connect for Mobile: connect, tap DFU, pick the firmware ZIP, choose
**Test and Confirm**, wait, check the firmware revision. A board with
firmware 1.x cannot be updated to 2.x this way; it needs one wired flash.*

Neue Firmware kabellos über Bluetooth aufspielen, mit der App **nRF Connect**.
Dauer: etwa 2 Minuten. Gerätename und gespeicherte Messdaten bleiben erhalten.

!!! warning "Firmware 1.x und 2.x"
    Ein Board mit Firmware **1.x** lässt sich so **nicht** auf **2.x** bringen. Dafür braucht es einmal ein Update per
    Kabel, siehe [Flashen](bauen-und-flashen.md#flashen). Innerhalb einer Reihe geht es per Smartphone:

    - Board mit **2.x**: die ZIP-Datei des neuesten Releases, z. B. `phyphox-mini-v2.1.0-dfu.zip`
    - Board mit **1.x**: die ZIP-Datei aus dem Release **v1.2.0**

    Welche Firmware ein Board hat, zeigt Schritt 2.

## Das wird gebraucht

- Smartphone (Android oder iOS) mit der kostenlosen App **nRF Connect for Mobile**
  von Nordic Semiconductor (Google Play / App Store)
- die Firmware-Datei als **ZIP** (siehe oben, aus den Releases auf GitHub), auf dem Smartphone
  gespeichert, z. B. im Ordner „Downloads“
- den phyphox:mini mit eingelegter Knopfzelle. Die phyphox-App vorher schließen bzw. das
  Experiment beenden, damit der Sensor nicht verbunden ist.

Orange markiert: hier tippen bzw. hier ablesen. Die Screenshots zeigen nRF Connect unter
Android beim Update eines Boards von 1.1.3 auf 1.2.0; unter iOS sieht die App etwas anders aus,
die Schritte sind gleich. Mit Firmware 2.x ist der Ablauf derselbe, mit dieser App aber noch nicht
ausprobiert.

## 1. Gerät suchen und verbinden

![Scanner mit Filter phyphox:mini](img/update_1.jpg){ width="220" align=right }

- nRF Connect öffnen, im Reiter **SCANNER** auf **SCAN** tippen.
- Im Filterfeld **phyphox:mini** eingeben, damit nur die Sensoren erscheinen.
- Beim eigenen Gerät (Name steht auf dem Gehäuse, z. B. *phyphox:mini A19*) auf
  **CONNECT** tippen. Liegen mehrere Geräte herum: Das mit dem stärksten Signal
  (dBm-Wert nahe 0) ist meist das nächste.

<br clear="right">

## 2. Version prüfen, DFU starten

![Verbunden, Firmware Revision 1.1.3, DFU-Symbol](img/update_2.jpg){ width="220" align=right }

- Unter **Device Information** bei **Firmware Revision String** auf den Pfeil tippen:
  Die aktuelle Version erscheint (im Bild 1.1.3).
- Beginnt sie mit **1.** und die Datei ist eine 2.x-Firmware: hier aufhören, das geht nur per Kabel
  (siehe oben).
- Oben auf das runde **DFU**-Symbol tippen und die Firmware-Datei (ZIP) auswählen.
  Die ZIP-Datei **nicht** entpacken.

<br clear="right">

## 3. Modus wählen

![Modus Test and Confirm](img/update_3.jpg){ width="220" align=right }

- **Test and Confirm** auswählen (ist meist schon voreingestellt) und mit **OK** bestätigen.
- **Confirm only** und **No revert** bitte nicht verwenden.
- Bei Firmware 2.x geht auch **Test only**: Dann behält der Sensor die neue Firmware erst, wenn er
  sich nach dem Neustart selbst geprüft hat (Hintergrund: [Firmware-Update](firmware-update.md#welche-betriebsart)).

<br clear="right">

## 4. Übertragung abwarten

![Übertragung, Validating](img/update_4.jpg){ width="220" align=right }

- Die Firmware wird übertragen (ca. 12 kB/s, insgesamt unter einer Minute). Danach erscheint
  **Validating…**, der Sensor startet neu und die Verbindung wird kurz getrennt
  (**DISCONNECTED**). Das ist normal.
- Währenddessen die App geöffnet lassen und das Smartphone nah am Sensor halten.

<br clear="right">

## 5. Ergebnis kontrollieren

![Firmware Revision 1.2.0](img/update_5.jpg){ width="220" align=right }

- Wenn nRF Connect den Abschluss meldet, erneut mit dem Gerät verbinden und den
  **Firmware Revision String** lesen.
- Steht dort die neue Version (im Bild **1.2.0**), ist das Update fertig. Anschließend trennen
  (**DISCONNECT**). Der Sensor ist sofort in phyphox nutzbar.

<br clear="right">

## Wenn etwas schiefgeht

- **Abbruch während der Übertragung:** kein Problem, die alte Firmware bleibt erhalten.
  Einfach erneut verbinden und bei Schritt 2 neu beginnen.
- **Gerät taucht nicht auf:** Der Sensor ist evtl. noch mit phyphox oder einem anderen
  Smartphone verbunden, dort trennen. Knopfzelle prüfen.
- **Übertragung startet nicht oder bricht sofort ab (Firmware 2.x):** Der Sensor lehnt ein Update ab,
  solange eine Messung läuft oder die Batterie zu schwach ist. Messung in phyphox beenden, frische
  Knopfzelle einlegen.
- **Nach dem Update noch die alte Version:** Update mit Modus **Test and Confirm** wiederholen.
  Bleibt es bei der alten Version, passt die Datei womöglich nicht zum Board (1.x und 2.x, siehe oben).
- **Schwache Batterie:** Vor dem Update eine frische Knopfzelle einlegen.

Fragen: tools@phyphox.org
