<!-- Diese Seite wird aus phyfob-interface.yaml erzeugt - nicht von Hand bearbeiten. -->
<!-- Erzeugt von tools/gen_ble_docs.py -->

# BLE-Schnittstelle

!!! warning "Diese Seite wird aus phyfob-interface.yaml erzeugt - nicht von Hand bearbeiten"
    Änderungen gehören in `phyfob-interface.yaml`. Danach `python tools/gen_ble_docs.py` ausführen. Die Beschreibungstexte (Hinweise, Beschreibungen) stehen im Original (englisch).

|  |  |
|---|---|
| Spezifikation (`spec_version`) | 1 |
| Firmware-Stand der Beschreibung (`firmware_version`) | 2.1.0 |

## Gerät und Konventionen {#allgemein}

| Eigenschaft | Wert |
|---|---|
| Produktname | phyphox:mini |
| Projektname | `phyfob` |
| SoC | nRF52832 |

### Gerätename {#allgemein-name}

| Fall | Muster |
|---|---|
| Präfix | `phyphox:mini ` |
| Standard | `phyphox:mini <1-2 letters><2-digit serial>` |
| Eigener Name | `phyphox:mini <1 to 8 ASCII chars>` |

### Advertising {#allgemein-advertising}

| Eigenschaft | Wert |
|---|---|
| Service-UUIDs (16 Bit) im Advertising | `0x180F` |
| Service-UUID (128 Bit) in der Scan Response | `8d53dc1d-1db7-4cd3-868b-8a527460aa84` |
| Intervall idle [ms] | 2000 bis 2100 |
| Intervall fast [ms] | 50 bis 62.5 |
| Intervall bthome [ms] | 500 bis 550 |

### Verbindung {#allgemein-verbindung}

| Eigenschaft | Wert |
|---|---|
| Bevorzugte PHY | 2M |
| ATT-MTU | 247 |
| Maximale Notification-Nutzlast [Byte] | 244 |

### Konventionen {#allgemein-konventionen}

Byte-Reihenfolge: little.

| Typ | Größe [Byte] |
|---|---|
| `uint8` | 1 |
| `uint16le` | 2 |
| `int16le` | 2 |
| `uint32le` | 4 |
| `int32le` | 4 |
| `float32le` | 4 |

Zeitstempel: Bezug `control.run = start (0x01)`, Einheit `s`.

Framing-Regel: `frame_count = notification_length / frame.size_bytes`

**Hinweis:** Sensor configuration characteristics can be read back (they return the configuration in effect), but the packing of a notification is not part of it for every sensor. Deriving the frame count from the notification length is therefore the only generally correct approach, and every stream in this spec supports it.

## GATT-Services {#gatt-services}

| Id | UUID | Beschreibung |
|---|---|---|
| `sensor_data` | `cddf1100-30f7-4671-8b43-5e40ba53514a` | Primary service carrying all sensor data and per-sensor configuration, the datalog characteristics, the device info (cddf1021) and the device settings (cddf1022). |
| `run_control` | `cddf0001-30f7-4671-8b43-5e40ba53514a` | Experiment start/stop control. |
| `battery` | `0000180f-0000-1000-8000-00805f9b34fb` | Standard Battery Service, measured coin cell level in percent. |
| `device_information` | `0000180a-0000-1000-8000-00805f9b34fb` | Standard Device Information Service. Firmware Revision String (0x2A26) carries the app version from the VERSION file, e.g. "2.1.0+0". Manufacturer Name String (0x2A29) is "phyphox:tools", Model Number String (0x2A24) is "mini". |

## Sensoren {#sensoren}

### BMP581 (pressure, temperature) {#sensor-bmp581}

| Eigenschaft | Wert |
|---|---|
| Bauteil | BMP581 |
| Datenblatt | <https://www.bosch-sensortec.com/media/boschsensortec/downloads/datasheets/bst-bmp581-ds004.pdf> |

#### Daten-Characteristic {#sensor-bmp581-data}

| Daten | Wert |
|---|---|
| UUID | `cddf1007-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | notify |

**Frame**

Größe: 12 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `pressure` | 0 | `float32le` | hPa | 4 | quantity: pressure |
| `temperature` | 4 | `float32le` | degC | 4 | quantity: temperature |
| `t` | 8 | `float32le` | s | 4 | quantity: time; role: timestamp |

Wiederholung: Regel: `frame_count = notification_length / 12`, maximal 10 Frames je Notification.

**Hinweis:** Informational only, not needed to decode a packet: the firmware packs more samples per notification at low oversampling so that slow rates still feel live - 1x: 10 frames, 2x: 6, 4x: 4, 8x: 3, 16x: 2, 32x and above: 1. Useful for estimating the notification rate.

#### Config-Characteristic {#sensor-bmp581-config}

| Config | Wert |
|---|---|
| UUID | `cddf1008-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | read, write |

| Offset | Feld | Typ | Standard | Erlaubte Werte |
|---|---|---|---|---|
| 0 | `enable` | `uint8` | `0x00` | `0x00` = off<br>`0x01` = on |
| 1 | `oversampling_p` | `uint8` | `0x00` | `0x00` = 1x (factor: 1)<br>`0x01` = 2x (factor: 2)<br>`0x02` = 4x (factor: 4)<br>`0x03` = 8x (factor: 8)<br>`0x04` = 16x (factor: 16)<br>`0x05` = 32x (factor: 32)<br>`0x06` = 64x (factor: 64)<br>`0x07` = 128x (factor: 128) |
| 2 | `iir` | `uint8` | `0x01` | `0x00` = bypass (coefficient: 0)<br>`0x01` = coefficient 1 (coefficient: 1)<br>`0x02` = coefficient 3 (coefficient: 3)<br>`0x03` = coefficient 7 (coefficient: 7)<br>`0x04` = coefficient 15 (coefficient: 15)<br>`0x05` = coefficient 31 (coefficient: 31)<br>`0x06` = coefficient 63 (coefficient: 63)<br>`0x07` = coefficient 127 (coefficient: 127) |

**Feld `oversampling_p`**

- Bedeutung: pressure oversampling

**Feld `iir`**

- Bedeutung: IIR filter

**Hinweis:** A write is merged with the configuration in effect (bytes not written keep their value); enable above 1, oversampling above 7 or IIR above 7 are rejected with ATT error 0x13 (Value Not Allowed) and nothing changes. A read returns the configuration in effect (enable is 0 after the connection ended). Defaults are what a read returns before the first write.

### LSM6DSR accelerometer {#sensor-lsm6dsr_accelerometer}

| Eigenschaft | Wert |
|---|---|
| Bauteil | LSM6DSR |
| Datenblatt | <https://www.st.com/resource/en/datasheet/lsm6dsr.pdf> |
| Konfiguration | siehe [lsm6dsr_shared_config](#sensor-lsm6dsr_shared_config-config) |

#### Daten-Characteristic {#sensor-lsm6dsr_accelerometer-data}

| Daten | Wert |
|---|---|
| UUID | `cddf1001-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | notify |

##### Format float {#sensor-lsm6dsr_accelerometer-data-float}

Gilt, wenn Config-Feld `format` den Wert `0x00` hat.

**Frame**

Größe: 16 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `t` | 0 | `float32le` | s | 4 | quantity: time; role: timestamp |
| `x` | 4 | `float32le` | m/s^2 | 4 | quantity: acceleration |
| `y` | 8 | `float32le` | m/s^2 | 4 | quantity: acceleration |
| `z` | 12 | `float32le` | m/s^2 | 4 | quantity: acceleration |

Länge einer Notification: `16 * event_size` Byte.

**Hinweis:** Follows conventions.framing. event_size must not exceed 15 in this format - see the constraint on the config field.

##### Format int16 {#sensor-lsm6dsr_accelerometer-data-int16}

Gilt, wenn Config-Feld `format` den Wert `0x01` hat.

**Header**

Größe: 4 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `t0` | 0 | `float32le` | s | 4 | role: timestamp; timestamp of the first sample in this packet |

**Frame**

Größe: 6 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `x` | 0 | `int16le` | LSB | 2 | quantity: acceleration |
| `y` | 2 | `int16le` | LSB | 2 | quantity: acceleration |
| `z` | 4 | `int16le` | LSB | 2 | quantity: acceleration |

Länge einer Notification: `4 + 6 * event_size` Byte.

**Hinweis:** Raw sensor LSBs; the client must apply the scale factor for the configured range. Only the first sample carries a timestamp; the remaining samples are spaced by 1/rate.

**Skalierungsfaktoren** (`scale_factors_m_per_s2_per_lsb`)

| Wert im Config-Feld | Faktor |
|---|---|
| `0x00` | 0.000598 |
| `0x02` | 0.001197 |
| `0x03` | 0.002394 |
| `0x01` | 0.004788 |

**Hinweis:** Time stamps are derived from the time of the FIFO interrupt and the sample period measured during the run.

### LSM6DSR gyroscope {#sensor-lsm6dsr_gyroscope}

| Eigenschaft | Wert |
|---|---|
| Bauteil | LSM6DSR |
| Konfiguration | siehe [lsm6dsr_shared_config](#sensor-lsm6dsr_shared_config-config) |

#### Daten-Characteristic {#sensor-lsm6dsr_gyroscope-data}

| Daten | Wert |
|---|---|
| UUID | `cddf1000-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | notify |

##### Format float {#sensor-lsm6dsr_gyroscope-data-float}

Gilt, wenn Config-Feld `format` den Wert `0x00` hat.

**Frame**

Größe: 16 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `t` | 0 | `float32le` | s | 4 | quantity: time; role: timestamp |
| `x` | 4 | `float32le` | deg/s | 4 | quantity: angular_velocity |
| `y` | 8 | `float32le` | deg/s | 4 | quantity: angular_velocity |
| `z` | 12 | `float32le` | deg/s | 4 | quantity: angular_velocity |

Länge einer Notification: `16 * event_size` Byte.

**Hinweis:** Follows conventions.framing. event_size must not exceed 15 in this format - see the constraint on the config field.

##### Format int16 {#sensor-lsm6dsr_gyroscope-data-int16}

Gilt, wenn Config-Feld `format` den Wert `0x01` hat.

**Header**

Größe: 4 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `t0` | 0 | `float32le` | s | 4 | role: timestamp |

**Frame**

Größe: 6 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `x` | 0 | `int16le` | LSB | 2 | quantity: angular_velocity |
| `y` | 2 | `int16le` | LSB | 2 | quantity: angular_velocity |
| `z` | 4 | `int16le` | LSB | 2 | quantity: angular_velocity |

Länge einer Notification: `4 + 6 * event_size` Byte.

**Skalierungsfaktoren** (`scale_factors_deg_per_s_per_lsb`)

| Wert im Config-Feld | Faktor |
|---|---|
| `0x02` | 0.004375 |
| `0x00` | 0.00875 |
| `0x04` | 0.0175 |
| `0x08` | 0.035 |
| `0x0C` | 0.07 |
| `0x01` | 0.14 |

**Hinweis:** Time stamps are derived from the time of the FIFO interrupt and the sample period measured during the run.

### LSM6DSR configuration (accelerometer + gyroscope) {#sensor-lsm6dsr_shared_config}

| Eigenschaft | Wert |
|---|---|
| Gilt für | `lsm6dsr_accelerometer`, `lsm6dsr_gyroscope` |

#### Config-Characteristic {#sensor-lsm6dsr_shared_config-config}

| Config | Wert |
|---|---|
| UUID | `cddf1002-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | read, write |

| Offset | Feld | Typ | Standard | Erlaubte Werte |
|---|---|---|---|---|
| 0 | `enable` | `uint8` | `0x00` | Bit 0 (`0x01`) = accelerometer<br>Bit 1 (`0x02`) = gyroscope |
| 1 | `rate` | `uint8` | `0x04` | `0x01` = 12.5 Hz (hz: 12.5)<br>`0x02` = 26 Hz (hz: 26)<br>`0x03` = 52 Hz (hz: 52)<br>`0x04` = 104 Hz (hz: 104)<br>`0x05` = 208 Hz (hz: 208)<br>`0x06` = 416 Hz (hz: 416)<br>`0x07` = 833 Hz (hz: 833)<br>`0x08` = 1666 Hz (hz: 1666)<br>`0x09` = 3332 Hz (hz: 3332)<br>`0x0A` = 6667 Hz (hz: 6667) |
| 2 | `range_acc` | `uint8` | `0x01` | `0x00` = 2 g (g: 2)<br>`0x02` = 4 g (g: 4)<br>`0x03` = 8 g (g: 8)<br>`0x01` = 16 g (g: 16) |
| 3 | `range_gyr` | `uint8` | `0x0C` | `0x02` = 125 dps (dps: 125)<br>`0x00` = 250 dps (dps: 250)<br>`0x04` = 500 dps (dps: 500)<br>`0x08` = 1000 dps (dps: 1000)<br>`0x0C` = 2000 dps (dps: 2000)<br>`0x01` = 4000 dps (dps: 4000) |
| 4 | `format` | `uint8` | `0x00` | `0x00` = float32 (SI units, timestamp per sample)<br>`0x01` = int16 (raw LSB, one timestamp per packet) |
| 5 | `event_size` | `uint8` | `0x0F` | siehe unten |

**Feld `enable`**

- Art: bitmask
- Hinweis: 0x03 enables both. 0x00 powers the sensor down.

**Feld `rate`**

- Bedeutung: output data rate
- Einheit: Hz
- Hinweis: Applies to accelerometer and gyroscope alike.

**Feld `range_acc`**

- Bedeutung: accelerometer full scale

**Feld `range_gyr`**

- Bedeutung: gyroscope full scale

**Feld `format`**

- Bedeutung: data format

**Feld `event_size`**

- Bedeutung: samples per BLE packet
- Minimum: 1
- Maximum je Format: format 0: 15, format 1: 40
- Hinweis: A latency/throughput knob only: larger packets mean fewer BLE events but coarser time granularity. Decoding never depends on it - in both formats the frame count follows from the notification length (conventions.framing). A value outside the range above is rejected with ATT error 0x13.

**Hinweis:** A write is merged with the configuration in effect (bytes not written keep their value) and has to give at least 6 valid bytes; a value outside the ranges below is rejected with ATT error 0x13 (Value Not Allowed) and nothing changes. Byte 6, if written, is accepted and ignored. A read returns the configuration in effect (enable is 0 after the connection ended). Defaults are what a read returns before the first write.

### HDC1080 (temperature, humidity) {#sensor-hdc1080}

| Eigenschaft | Wert |
|---|---|
| Bauteil | HDC1080 |
| Datenblatt | <https://www.ti.com/lit/gpn/hdc1080> |

#### Daten-Characteristic {#sensor-hdc1080-data}

| Daten | Wert |
|---|---|
| UUID | `cddf1005-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | notify |

**Frame**

Größe: 12 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `temperature` | 0 | `float32le` | degC | 4 | quantity: temperature |
| `humidity` | 4 | `float32le` | %RH | 4 | quantity: relative_humidity |
| `t` | 8 | `float32le` | s | 4 | quantity: time; role: timestamp |

Wiederholung: Regel: `single_frame`.

**Hinweis:** A failed measurement is repeated once; if it fails again no notification is sent for that interval.

#### Config-Characteristic {#sensor-hdc1080-config}

| Config | Wert |
|---|---|
| UUID | `cddf1006-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | read, write |

| Offset | Feld | Typ | Standard | Erlaubte Werte |
|---|---|---|---|---|
| 0 | `enable` | `uint8` | `0x00` | `0x00` = off<br>`0x01` = on |
| 1 | `interval` | `uint8` | `0x0A` | siehe unten |

**Feld `interval`**

- Bedeutung: measurement interval
- Minimum [ms]: 300
- Maximum [ms]: 25500
- Kodierung: multiply_by = 100, unit = ms
- Hinweis: interval_ms = value * 100, clamped to a minimum of 300 ms. Example: 0x0A = 1000 ms.

**Hinweis:** A write is merged with the configuration in effect (bytes not written keep their value); enable above 1 is rejected with ATT error 0x13 (Value Not Allowed). A read returns the configuration in effect (enable is 0 after the connection ended). Defaults are what a read returns before the first write.

### STCC4 (CO2) {#sensor-stcc4}

| Eigenschaft | Wert |
|---|---|
| Bauteil | STCC4 |
| Datenblatt | <https://sensirion.com/resource/datasheet/STCC4> |

#### Daten-Characteristic {#sensor-stcc4-data}

| Daten | Wert |
|---|---|
| UUID | `cddf100b-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | notify |

**Frame**

Größe: 8 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `co2` | 0 | `float32le` | ppm | 4 | quantity: co2_concentration |
| `t` | 4 | `float32le` | s | 4 | quantity: time; role: timestamp |

Wiederholung: Regel: `single_frame`.

#### Config-Characteristic {#sensor-stcc4-config}

| Config | Wert |
|---|---|
| UUID | `cddf100c-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | read, write |

| Offset | Feld | Typ | Standard | Erlaubte Werte |
|---|---|---|---|---|
| 0 | `enable` | `uint8` | `0x00` | `0x00` = off<br>`0x01` = on<br>`0x02` = forced recalibration |
| 1 | `interval` | `uint8` | `0x0A` | siehe unten |

**Feld `enable`**

- Hinweis: 0x02 starts a forced recalibration: the sensor measures for 30 s at a 1 s interval, then applies the reference value from byte 1. Notifications continue during and after the recalibration.

**Feld `interval`**

- Bedeutung: measurement interval
- Minimum [ms]: 1000
- Maximum [ms]: 25500
- Kodierung: multiply_by = 100, unit = ms
- Hinweis: interval_ms = value * 100, clamped to a minimum of 1000 ms. The sensor produces one result per second in continuous mode. If a read yields no result, no notification is sent.
- Andere Bedeutung, wenn enable = 0x02: reference CO2 concentration (multiply_by = 10, unit = ppm). e.g. 42 = 420 ppm ambient

**Hinweis:** A write is merged with the configuration in effect (bytes not written keep their value); enable above 2, or enable 2 with a reference value of 0 in byte 1, is rejected with ATT error 0x13 (Value Not Allowed). A read returns the configuration in effect (enable is 0 after the connection ended). Defaults are what a read returns before the first write.

### Coin cell level {#sensor-battery}

#### Daten-Characteristic {#sensor-battery-data}

| Daten | Wert |
|---|---|
| UUID | `00002a19-0000-1000-8000-00805f9b34fb` |
| Eigenschaften | read, notify |

**Frame**

Größe: 1 Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `level` | 0 | `uint8` | % | 1 | quantity: battery_level |

**Hinweis:** Measured with the SAADC: 1 s after start, 2 s after a new connection and every 10 minutes (CONFIG_PHYFOB_BATTERY_INTERVAL_MINUTES). The percentage comes from a CR2032 voltage curve (3.00 V = 100 %, 2.90 V = 42 %, 2.74 V = 18 %, 2.44 V = 6 %, 2.10 V = 0 %) and is a rough estimate. Until the first measurement the value is 100. A failed measurement leaves the last value in place.

## Steuerung {#steuerung}

### Experiment run control {#control-run}

| Run-Control | Wert |
|---|---|
| UUID | `cddf0004-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | write, notify |
| Service | `run_control` |

Gates every sensor notification. While no start command has been sent the firmware drops all notifications, so a client that only enables CCCDs and writes sensor configs will receive nothing. Write 0x01 last, after all sensor configuration. The phyphox app writes a 17 byte frame (see event_frame), a script may write the first byte alone. From the long frame the firmware takes the wall-clock time (system time) and hands it to the datalogger before the command is carried out; see control.datalog.storage. A 1 byte write works as before and carries no time. Layout of the 17 byte frame, all multi-byte values big endian: byte 0 event type (as the command below), bytes 1 to 8 experiment time (int64, ms; ignored by the firmware), bytes 9 to 16 system time (int64, ms since 1970-01-01 UTC). NOT YET VERIFIED with the phyphox app. The firmware accepts the system time only between 2020-01-01 and 2100-01-01 (little endian is accepted too) and uses only the first time of a session, a session being the time since the last reset. A write shorter than 17 bytes carries no time.

!!! danger "Kritisch"
    Ohne Startbefehl sendet die Firmware keine Sensordaten.

| Offset | Feld | Typ | Standard | Erlaubte Werte |
|---|---|---|---|---|
| 0 | `command` | `uint8` | – | `0x00` = pause (implemented: False)<br>`0x01` = start (implemented: True)<br>`0x02` = clear (implemented: True)<br>`0xFF` = sync (implemented: False) |

**Feld `command`**

- Wert 0x01: Resets the time reference and enables notifications. Only takes effect if the device is in the reset state (fresh connection, or after a clear); a second start during a measurement is ignored.
- Wert 0x02: Stops notifications and arms the next start. Only acts during a measurement.
- Hinweis: Byte 0 of the event frame. A write of this byte alone is valid.

### Standalone data logging (device not connected) {#control-datalog}

Logs into a ring buffer (390 sectors of 4 KB) in external flash while no phone is connected. Two modes, only one at a time; switching erases the log: environment - every interval one reading of CO2 / temperature / humidity / pressure, optionally broadcast as BTHome v2 advertisements; motion - acceleration and/or angular rate of the LSM6DSR at 12.5-208 Hz. A motion recording is armed by command 0x05 over a connection, begins when the phone disconnects (after an optional start delay) and ends when a phone connects again, after 30 minutes (auto-stop) or with a reset. Settings and the log survive a battery change. The stored data carries no time per value; headers in the flash say when the values behind them were taken (see storage).

#### Daten (Auslesen) {#control-datalog-data}

| Datalog-Daten | Wert |
|---|---|
| UUID | `cddf1010-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | notify |

Dump output, oldest record first. Records are packed back to back and split across notifications of at most 244 bytes; a record is never split across two notifications. Environment dump (command 0x02): the record below. Motion dump (command 0x06): motion_record. Environment record size depends on the sensor mask currently set (read it from datalog.config), not on the mask a record was logged with. This layout is the one sent to the client; it is not the layout in the flash (see storage).

**Datensatz**

Größe: 4 + 4 * popcount(mask) Byte.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `t` | 0 | `int32le` | s | 4 | role: timestamp; Seconds relative to the experiment start (time of the run control start command); negative for records logged before it. The firmware puts the times together at readout from the segment headers; how sessions that lie before the running one are placed is described in storage.notes (Readout). |
| `co2` | – | `float32le` | ppm | 4 | nur wenn Maskenbit 0x01 gesetzt; Reihenfolge 1 |
| `temperature` | – | `float32le` | degC | 4 | nur wenn Maskenbit 0x02 gesetzt; Reihenfolge 2 |
| `humidity` | – | `float32le` | %RH | 4 | nur wenn Maskenbit 0x04 gesetzt; Reihenfolge 3 |
| `pressure` | – | `float32le` | hPa | 4 | nur wenn Maskenbit 0x08 gesetzt; Reihenfolge 4 |

**Hinweis:** Present fields follow the mask bit order above, immediately after the timestamp. Absent sensors occupy no bytes. A value that a stored record does not contain (it was logged with another mask, or the sensor failed) is sent as NaN.

#### Befehle (Config) {#control-datalog-config}

| Datalog-Config | Wert |
|---|---|
| UUID | `cddf1011-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | read, write |

**Schreiben**

A command frame, written as a single write of 4 bytes, 7 for 0x05 (this is what phyphox does). The firmware acts on a write that starts at offset 0; bytes that are not part of the write keep the value of the previous write, so a client that writes the bytes separately must write byte 0 last. A write that reaches beyond byte 6 is rejected with ATT error 0x0D; an unknown command, a start with a mask above 0x0F or a 0x05 with invalid values with ATT error 0x13 (firmware 1.2.0 ignored an invalid 0x05 silently). Commands are executed in the background in the order they arrive.

| Offset | Feld | Typ | Werte |
|---|---|---|---|
| 0 | `command` | `uint8` | `0x00` = stop (notes: stops environment logging, or disarms / ends a motion recording)<br>`0x01` = start environment logging (notes: switches to environment mode; coming from motion mode erases the log)<br>`0x02` = dump environment log<br>`0x03` = erase<br>`0x04` = BTHome advertising<br>`0x05` = arm motion recording (notes: 7 bytes, see motion_start; switches to motion mode)<br>`0x06` = dump motion recording |
| 1 | `mask` | `uint8` | Bit 0 (`0x01`) = CO2 [Sensor: stcc4]<br>Bit 1 (`0x02`) = temperature [Sensor: hdc1080]<br>Bit 2 (`0x04`) = humidity [Sensor: hdc1080]<br>Bit 3 (`0x08`) = pressure [Sensor: bmp581] |
| 2 | `param` | `uint16le` | Befehl `0x00`: unused<br>Befehl `0x01`: logging interval [s], Standard bei 0: 30<br>Befehl `0x02`: maximum record age to send [min] (0 = send the whole log)<br>Befehl `0x03`: unused<br>Befehl `0x04`: BTHome enable (0 = off, anything else = on)<br>Befehl `0x05`: start delay [s] (see motion_start)<br>Befehl `0x06`: recording (0 = newest, 1 = the one before, ...) |

**Feld `command`**

- Wert 0x02: Only in environment mode. Only answered while a measurement is running (control.run = start) and datalog.data is subscribed; otherwise nothing is sent. A second dump request (0x02 or 0x06) while one is queued or running is ignored.
- Wert 0x06: Only in motion mode; param = recording, 0 = newest. Same conditions as 0x02.

**Feld `mask`**

- Bedeutung: sensors to log
- Verwendet von Befehl: `0x01`
- Hinweis: Changing the mask does not erase the log; every stored record says which values it holds.

**Feld `param`**

- Bedeutung: command parameter

**Lesen**

The configuration actually in effect, including settings restored from flash after a battery change, and the state of the motion logger. A device that was never configured logs all sensors every 300 s. 37 bytes: bytes 0-4 as in firmware 1.1.x, 5-32 as in 1.2.0, 33-36 new in 2.1.0. A client that reads fewer bytes (ATT MTU 23 without a long read) gets the first 22.

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `running` | 0 | `uint8` | – | 1 | 1 = environment logging, 0 = stopped (matches the start/stop command value) |
| `mask` | 1 | `uint8` | – | 1 | – |
| `interval` | 2 | `uint16le` | s | 2 | – |
| `bthome` | 4 | `uint8` | – | 1 | 1 = BTHome advertising enabled |
| `mode` | 5 | `uint8` | – | 1 | – |
| `motion_state` | 6 | `uint8` | – | 1 | – |
| `end_reason` | 7 | `uint8` | – | 1 | how the last recording ended (since the last boot; after a reset only 3 is known) |
| `sensors` | 8 | `uint8` | – | 1 | motion settings, as written with 0x05 |
| `rate` | 9 | `uint8` | – | 1 | – |
| `range_acc` | 10 | `uint8` | – | 1 | – |
| `range_gyr` | 11 | `uint8` | – | 1 | – |
| `start_delay` | 12 | `uint16le` | s | 2 | – |
| `samples` | 14 | `uint32le` | – | 4 | newest recording: samples stored (what dump 0x06 sends) |
| `recordings` | 18 | `uint16le` | – | 2 | recordings in the log |
| `utc_start` | 20 | `uint32le` | s (Unix time) | 4 | newest recording: wall-clock time of t = 0; 0 = unknown (no phone sent the time in the power cycle of the recording) |
| `duration` | 24 | `uint32le` | ms | 4 | newest recording |
| `flags` | 28 | `uint8` | – | 1 | – |
| `period` | 29 | `uint32le` | ns | 4 | measured sample period of the newest recording |
| `capacity` | 33 | `uint32le` | – | 4 | motion samples the whole ring holds with the sensors set (131430 with both, 262860 with one; 0 with none) |

#### Speicher {#control-datalog-storage}

| Eigenschaft | Wert |
|---|---|
| backend | external SPI NOR flash |
| partition | datalog |
| size_bytes | 1597440 |
| format | 2 |
| slot_size_bytes | 10 |
| slots_per_sector | 409 |
| segment_header_slots | 3 |
| capacity_records | 158340 |
| motion_samples_per_sector | {'both_sensors': 337, 'one_sensor': 674} |
| capacity_motion_samples | {'both_sensors': 131430, 'one_sensor': 262860} |

**Hinweis:** Format 2 (app/src/datalog/datalog_record.h). The partition is a ring of 390 sectors of 4 KB, each divided into 409 slots of 10 bytes. A slot holds one record or a third of a segment header. A record has no time and no mask - pressure (uint24, 0.1 Pa), CO2 (uint16, ppm), temperature (int16, 0.01 degC), humidity (uint16, 0.01 %RH), crc8; a value that is not available is stored as 0xFFFFFF (pressure), 0xFFFF (CO2, humidity) or 0x8000 (temperature). A segment header (3 slots) starts with the marker 0xFFFFFE in the pressure bytes and holds the version (2), the sequence number of the sector, the session number, the interval, the sensor mask, flags (bit 0: UTC valid), the logger clock of the next record, the Unix time for that clock and a crc32. The record at position n behind a header was taken at clock + n * interval. Sectors of the earlier format are not recognised, so the log is empty at the first start of this firmware. Capacity: a sector with one header holds 406 records, a full ring at most 390 * 406 = 158340. Every further segment header costs 3 records. A new header is written for the first record after a reset (new session); when the interval or the sensor selection changes or logging is started again; when a record is not exactly one interval after the one before (logging paused while a phone was connected, the sensor work queue did not answer in time, the datalog work queue was late by a whole interval); when the first wall-clock time of a session arrives; when a sector is full; and after erase. Records are taken on a fixed raster (start + n * interval), not one interval after the last one was written. The log survives a reset. When the ring is full, the oldest sector is erased and overwritten without a warning, so 389 sectors remain: at least 157934 records with one header per sector (derived from the code). Time: the device has no real-time clock. The logger clock in the headers runs with the uptime and, after a reset, continues one interval after the last stored record (plus the uptime until the first record), so a pause without power leaves no gap on the logger clock. Every reset starts a new session. The first wall-clock time a session receives (control.run, event_frame) is stored in a header - written at once, even if no record follows - and dates all records of that session, also those taken before the time arrived. Later times in the same session are ignored. Readout: datalog.data still sends int32 seconds relative to the experiment start plus one float32 per mask bit; missing values are NaN. Records of the running session are placed by the uptime and are exact. Records of an earlier session that knew the wall-clock time are placed at their real distance if the session that reads them out knows the time as well; a pause without power is then visible as a gap. Records of an earlier session that never got a time are placed directly before the session that follows them (no gap, the real pause is unknown). The same holds for all sessions if the reading client sends no time (1 byte event): they follow each other without gaps. The maximum age of the dump command refers to these times. There is no separator record between sessions, and the number of records without a date cannot be read out. A dump only runs while control.run is started and datalog.data is subscribed; otherwise it is aborted silently. Logging pauses while a phone is connected. Status: tested on one board with a debug build and the test fill command (2026-11-11), numbers in docs/module/datalog.md. Not tested: the time sent by the real phyphox app, power loss while writing, more than three sessions, overflow of sequence or session number. Motion sectors (app/src/datalog/motionlog_record.h, the same format as firmware 1.2.0): a 48-byte header (marker "PIMU", version 1, sensors, rate, ranges, sequence number, session, recording number, logger clock of the first sample with 1/65536 s, flags FIRST / GAP, trim value of the chip, measured period in ns, crc32), then raw int16 samples (acceleration x, y, z before angular rate x, y, z), 337 per sector with both sensors, 674 with one. Two fields of the header are programmed later into erased bytes, each with a crc8: the number of samples, when the sector is closed, and the Unix time of the first sample, as soon as a phone has sent the time. The header itself is written only once the sample period has been measured; the samples go in before it. A sector whose count is missing (reset during a recording) is counted up to its first erased sample at start-up. The ring may hold motion sectors only or environment sectors only: a mode switch erases it. Motion status: built, not yet tested on a board.

### Connection parameters and device name {#control-device_settings}

| Geräteeinstellungen | Wert |
|---|---|
| UUID | `cddf1022-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | write |

Without a manual request the firmware chooses the connection parameters itself: it asks for new ones about 5 s after a connection and about 1 s after a sensor configuration write, 7.5 to 15 ms, 15 to 30 ms or 30 to 50 ms (the last with latency 9), supervision timeout 4 s, depending on what the enabled sensors need. A write is rejected with ATT error 0x13 if the command is unknown or its values are not accepted.

**Befehl `connection_parameters`** (Byte 0 = `0x01`)

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `interval_min` | 1 | `uint8` | 1.25 ms | 1 | – |
| `interval_max` | 2 | `uint8` | 1.25 ms | 1 | – |
| `latency` | 3 | `uint8` | – | 1 | – |
| `timeout` | 4 | `uint8` | 10 ms | 1 | – |

**Hinweis:** Each parameter is a single byte, so the usable interval range is limited to 0..255 units. Applied about 200 ms after the write and kept until the connection ends (it replaces the automatic choice). Rejected if interval_min is below 6 (7.5 ms), above interval_max, or if timeout is below 10 (100 ms).

**Befehl `custom_name`** (Byte 0 = `0x02`)

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `name` | 1 | `uint32le` | – | 4 | 4 ASCII characters, least significant byte shown last |

**Hinweis:** Needs at least 5 bytes. Stores the name with the settings (no reboot, the connection stays). The name is used in the GAP device name at once and in the advertising data from the next time advertising starts (after the disconnect). Characters that are not printable ASCII make the firmware ignore the write without an error.

**Befehl `custom_name_text`** (Byte 0 = `0x03`)

| Feld | Offset | Typ | Einheit | Bytes | Bedeutung |
|---|---|---|---|---|---|
| `name` | 1 | `uint8` | – | 0–8 | 1 to 8 printable ASCII characters in normal order, starting at offset 1; no character restores the default name |

**Hinweis:** Stores the name with the settings (no reboot, the connection stays); timing as for command 0x02. More than 8 characters are rejected. Characters that are not printable ASCII make the firmware ignore the write without an error. Without a name of its own the fob uses a name stored by firmware v1 (UICR), if there is one, else the one or two letters and the number of its serial.

### BTHome v2 advertising {#control-bthome}

Enabled through datalog command 0x04. After each datalog sample the fob switches its advertising payload to a BTHome v2 packet for 10 s so that receivers which never connect (e.g. Home Assistant) pick up the values. No packet is sent for a sample in which no sensor delivered a value, and none while a phone is connected or in the fast advertising window after a disconnect.

| Eigenschaft | Wert |
|---|---|
| Format | <https://bthome.io/format/> |
| Service-Data-UUID (16 Bit) | `0xFCD2` |
| Device-Info-Byte | `0x40` |

| Objekt-Id | Name | Typ | Faktor | Einheit |
|---|---|---|---|---|
| `0x00` | `packet_id` | `uint8` | – | – |
| `0x02` | `temperature` | `int16le` | 0.01 | degC |
| `0x03` | `humidity` | `uint16le` | 0.01 | %RH |
| `0x04` | `pressure` | `uint24le` | 0.01 | hPa |
| `0x12` | `co2` | `uint16le` | 1 | ppm |

**Hinweis:** Only the sensors that delivered a value in that sample are included, in ascending object id order. During a burst the device name is in the scan response instead of the advertising payload, and the SMP service UUID is missing from it. The packet id counts up with every new sample.

### Firmware update (FOTA) {#control-firmware_update}

| Eigenschaft | Wert |
|---|---|
| Transport | MCUmgr SMP over BLE |
| Service-UUID | `8d53dc1d-1db7-4cd3-868b-8a527460aa84` |

**Hinweis:** Standard mcumgr image upload. The image must be marked for test or confirmed before it is applied (plain "smpmgr upgrade" does neither). Only available in a build with bootloader; without it there is no SMP service and its UUID is not advertised. An upload is refused with SMP error busy while a measurement runs (checked for every chunk) and, checked on the first chunk only, when the battery is below CONFIG_PHYFOB_FOTA_MIN_BATTERY_MV (default 2440 mV; error bad state; not checked as long as no battery value was measured). A new image confirms itself once the state machine has left BOOT (Bluetooth runs) and, with CONFIG_PHYFOB_FOTA_CONFIRM_NEEDS_SENSORS (default on), every sensor answered at start; otherwise the bootloader returns to the previous image at the next reset. Images are signed with ECDSA P-256. v1 images are not accepted by v2 and vice versa, and a v1 board cannot be updated to v2 over the air: the flash layout differs, one cable flash is needed.

### Protocol and firmware version {#control-device_info}

| device_info | Wert |
|---|---|
| UUID | `cddf1021-30f7-4671-8b43-5e40ba53514a` |
| Eigenschaften | read |
| Service | `sensor_data` |

8 bytes: uint8 protocol version (2), uint8 firmware major, uint8 firmware minor, uint8 firmware patch level, uint32le number of live sensor notifications dropped since the connection was established (no free transmit slot).

8 bytes: uint8 protocol version (2), uint8 firmware major, uint8 firmware minor, uint8 firmware patch level, uint32le number of live sensor notifications dropped since the connection was established (no free transmit slot).

## Abläufe {#workflows}

### live measurement {#workflow-live_measurement}

Stream sensor data to a connected client (the phyphox use case).

1. `connect` `device`
2. `subscribe` `<sensor>.data` – write 0x0001 to the CCCD
3. `write` `<sensor>.config` – enable = 1 plus the sensor's parameters
4. `write` `control.run` = `0x01` – MUST be last - no notifications are sent before this
5. `receive` `<sensor>.data`
6. `write` `control.run` = `0x02` – stop

**Fallstricke**

- Writing control.run = 0x01 before the sensor configs still works, but the time reference is then set before the sensors start.
- control.run = 0x01 is ignored unless the device is in the reset state; send 0x02 first when restarting within one connection.
- On disconnect the firmware powers all sensors down and re-arms the reset state. A config read then shows enable = 0.

### standalone logging {#workflow-standalone_logging}

Log without a phone present, then collect the data later.

1. `connect` `device`
2. `write` `datalog.config` – one 4-byte write: 0x01, mask, interval (uint16le)
3. `disconnect` – logging only runs while no client is connected
4. `connect` `device` – later
5. `subscribe` `datalog.data`
6. `write` `control.run` = `0x01` – required: a readout is only sent while a measurement runs
7. `write` `datalog.config` – one 4-byte write: 0x02, 0x00, max age in minutes (uint16le)
8. `receive` `datalog.data` – parse records using the mask read back from datalog.config

**Fallstricke**

- Read datalog.config first to learn the mask actually in use - it may have been restored from flash rather than set this session.
- Starting environment logging while the fob is in motion mode erases the motion recordings; command 0x02 sends nothing in motion mode.
- Earlier sessions are placed at their real distance only if the run control write carried the time (17 byte event frame, see control.run). With a 1 byte write all sessions follow each other without gaps.
- Starting with a different mask keeps the log; the readout layout follows the mask set last, values a stored record lacks arrive as NaN and values outside that mask are not sent.

### motion logging {#workflow-motion_logging}

Record acceleration / angular rate without a phone, read it out later.

1. `connect` `device`
2. `write` `control.run` = `0x01 (+ experiment time, system time)` – phyphox sends the 17-byte form; it dates the recording
3. `write` `datalog.config` – one 7-byte write: 0x05, sensors, start delay (uint16le), rate, range acc, range gyro
4. `disconnect` – the recording begins after the start delay
5. `connect` `device` – ends the recording (at the latest auto-stop after 30 min)
6. `read` `datalog.config` – samples, duration, utc_start of the newest recording
7. `subscribe` `datalog.data`
8. `write` `control.run` = `0x01`
9. `write` `datalog.config` – one 4-byte write: 0x06, 0x00, recording (uint16le, 0 = newest)
10. `receive` `datalog.data` – parse with motion_record, size from the sensors read back

**Fallstricke**

- Arm again for every recording: a connect ends it, and a reset neither continues nor restarts it.
- The gyroscope settles for ~40 ms after switching on; the firmware drops the first 80 ms when it is recorded (also in live measurements).
- While a motion recording is armed or running the live LSM6DSR measurement of the next connection works as usual; the recording ends at the connect.
