# Glossar

Begriffe in alphabetischer Reihenfolge.

**BTHome**
: Offenes Format, um Sensorwerte im Bluetooth-Advertising zu senden. Empfänger wie Home Assistant lesen die Werte, ohne sich zu
  verbinden. Das Gerät nutzt BTHome v2 für Datalogger-Werte ([Bluetooth](module/ble.md)).

**Characteristic**
: Ein Datenpunkt im GATT-Server, mit UUID und Eigenschaften wie Lesen, Schreiben und Notify. Beim phyphox:mini hat jeder Sensor eine
  Daten- und eine Config-Characteristic. Siehe [BLE-Schnittstelle](ble-schnittstelle.md).

**Connection Interval**
: Der Abstand zwischen zwei Verbindungsereignissen, in denen Handy und Gerät Daten tauschen (7,5 ms bis 4 s, in Schritten von 1,25 ms).
  Ein kurzes Intervall erlaubt hohe Datenraten, ein langes spart Strom.

**DPD (Deep Power Down)**
: Ein Schlafzustand des externen SPI-Flash mit sehr geringem Strombedarf. Das Aufwachen dauert länger (im Devicetree `t-exit-dpd`).
  Der Datalogger soll den Flash außer beim Schreiben in diesen Zustand legen.

**Devicetree**
: Textbeschreibung der Hardware (Bus, Adresse, Pins, Speicher), die beim Bauen in den Code eingeht. Das Board steht in
  [phyfob.dts](../boards/phyphox/phyfob/phyfob.dts). Siehe [Zephyr in 10 Minuten](zephyr-in-10-minuten.md).

**FOTA**
: Firmware Over The Air, also ein Firmware-Update per Funk. Beim phyphox:mini läuft es über Bluetooth mit MCUboot und MCUmgr/SMP
  ([FOTA](module/fota.md)).

**GATT**
: Generic Attribute Profile, das Schema, nach dem ein Bluetooth-LE-Gerät seine Daten anbietet: Services enthalten Characteristics.
  Das Handy liest, schreibt oder abonniert sie.

**Kconfig**
: Das Konfigurationssystem von Zephyr: Schalter und Werte, die beim Bauen festgelegt werden (`CONFIG_...`). Jedes Modul hat seine eigene
  `Kconfig`-Datei. Siehe [Zephyr in 10 Minuten](zephyr-in-10-minuten.md).

**MCUboot**
: Der Bootloader. Er prüft beim Start, ob ein neues Image bereitliegt, und startet die Anwendung. Er kann auf das alte Image zurückfallen,
  wenn sich ein neues nicht bestätigt.

**MCUmgr/SMP**
: Zephyrs Verwaltungsprotokoll (SMP, Simple Management Protocol), mit dem Werkzeuge ein Image hochladen und Geräte neu starten.
  Das Gerät bietet es über Bluetooth an.

**MTU**
: Maximum Transmission Unit, hier die größte ATT-Paketgröße. Eine Notification trägt MTU minus 3 Byte. Das Gerät fordert 247 Byte an,
  das sind 244 Byte Nutzlast.

**Notify**
: Eigenschaft einer Characteristic: Das Gerät schickt neue Werte von sich aus, sobald das Handy sie abonniert hat. So kommen die
  Messwerte zu phyphox.

**Peripheral Latency**
: Anzahl der Verbindungsereignisse, die das Gerät auslassen darf, wenn es nichts zu senden hat. Spart Strom, ohne dass Daten länger warten
  als bis zum nächsten Ereignis.

**SMF**
: State Machine Framework, Zephyrs Bibliothek für Zustandsautomaten, auch hierarchisch. Die Firmware nutzt es für den Gerätezustand
  ([Zustandsautomat](zustandsautomat.md)).

**Work Queue**
: Ein Thread, der eingereihte Arbeitspakete nacheinander abarbeitet. Wer ein Paket einreiht, wartet nicht. Die Sensoren haben eine eigene
  Work Queue ([Zephyr in 10 Minuten](zephyr-in-10-minuten.md)).

**zbus**
: Der Nachrichtenbus von Zephyr. Module senden Nachrichten auf Kanäle und hören auf Kanälen mit, ohne sich zu kennen
  ([Events](events.md)).
