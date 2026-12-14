# phyphox:mini – Firmware-Update per Smartphone

*English summary: update the phyphox:mini over Bluetooth with the app
nRF Connect for Mobile: connect, tap DFU, pick the firmware ZIP, choose
**Test and Confirm**, wait, check the firmware revision.*

Neue Firmware kabellos über Bluetooth aufspielen, mit der App **nRF Connect**.
Dauer: etwa 2 Minuten. Gerätename und gespeicherte Messdaten bleiben erhalten.

## Das wird gebraucht

- Smartphone (Android oder iOS) mit der kostenlosen App **nRF Connect for Mobile**
  von Nordic Semiconductor (Google Play / App Store)
- die Firmware-Datei als **ZIP** (z. B. `1_2_0.zip`), auf dem Smartphone gespeichert,
  z. B. im Ordner „Downloads“
- den phyphox:mini mit eingelegter Knopfzelle. Die phyphox-App vorher schließen bzw. das
  Experiment beenden, damit der Sensor nicht verbunden ist.

Orange markiert: hier tippen bzw. hier ablesen. Die Screenshots zeigen nRF Connect unter
Android; unter iOS sieht die App etwas anders aus, die Schritte sind gleich.

## 1. Gerät suchen und verbinden

<img src="img/update_1.jpg" width="220" align="right" alt="Scanner mit Filter phyphox:mini">

- nRF Connect öffnen, im Reiter **SCANNER** auf **SCAN** tippen.
- Im Filterfeld **phyphox:mini** eingeben, damit nur die Sensoren erscheinen.
- Beim eigenen Gerät (Name steht auf dem Gehäuse, z. B. *phyphox:mini A19*) auf
  **CONNECT** tippen. Liegen mehrere Geräte herum: Das mit dem stärksten Signal
  (dBm-Wert nahe 0) ist meist das nächste.

<br clear="right">

## 2. Version prüfen, DFU starten

<img src="img/update_2.jpg" width="220" align="right" alt="Verbunden, Firmware Revision 1.1.3, DFU-Symbol">

- Unter **Device Information** bei **Firmware Revision String** auf den Pfeil tippen:
  Die aktuelle Version erscheint (hier 1.1.3).
- Oben auf das runde **DFU**-Symbol tippen und die Firmware-Datei (ZIP, z. B. `1_2_0.zip`)
  auswählen. Die ZIP-Datei **nicht** entpacken.

<br clear="right">

## 3. Modus wählen

<img src="img/update_3.jpg" width="220" align="right" alt="Modus Test and Confirm">

- **Test and Confirm** auswählen (ist meist schon voreingestellt) und mit **OK** bestätigen.
- Nur in diesem Modus wird die neue Firmware nach dem Neustart dauerhaft übernommen.
  Die anderen Modi bitte nicht verwenden.

<br clear="right">

## 4. Übertragung abwarten

<img src="img/update_4.jpg" width="220" align="right" alt="Übertragung, Validating">

- Die Firmware wird übertragen (ca. 12 kB/s, insgesamt unter einer Minute). Danach erscheint
  **Validating…**, der Sensor startet neu und die Verbindung wird kurz getrennt
  (**DISCONNECTED**). Das ist normal.
- Währenddessen die App geöffnet lassen und das Smartphone nah am Sensor halten.

<br clear="right">

## 5. Ergebnis kontrollieren

<img src="img/update_5.jpg" width="220" align="right" alt="Firmware Revision 1.2.0">

- Wenn nRF Connect den Abschluss meldet, erneut mit dem Gerät verbinden und den
  **Firmware Revision String** lesen.
- Steht dort die neue Version (hier **1.2.0**), ist das Update fertig. Anschließend trennen
  (**DISCONNECT**). Der Sensor ist sofort in phyphox nutzbar.

<br clear="right">

## Wenn etwas schiefgeht

- **Abbruch während der Übertragung:** kein Problem, die alte Firmware bleibt erhalten.
  Einfach erneut verbinden und bei Schritt 2 neu beginnen.
- **Gerät taucht nicht auf:** Der Sensor ist evtl. noch mit phyphox oder einem anderen
  Smartphone verbunden, dort trennen. Knopfzelle prüfen.
- **Nach dem Update noch die alte Version:** Update mit Modus **Test and Confirm** wiederholen.
- **Schwache Batterie:** Vor dem Update eine frische Knopfzelle einlegen.

Fragen: tools@phyphox.org
