# phyphox:mini firmware

Firmware for the **phyphox:mini** : a key-fob sized sensor
module (31 mm, coin cell) that streams its measurements via Bluetooth LE to the
smartphone app [phyphox](https://phyphox.org). Built with Zephyr / nRF Connect SDK v3.0.2.

The machine-readable description of the BLE interface is
[`phyfob-interface.yaml`](phyfob-interface.yaml).

## Contents
- [Hardware](#hardware)
- [Quick start: getting data](#quick-start-getting-data)
- [GATT overview](#gatt-overview)
- Sensors: [BMP581](#bmp581) · [LSM6DSR](#lsm6dsr) · [HDC1080](#hdc1080) · [STCC4](#stcc4)
- [Run control](#run-control)
- [Data logger](#data-logger)
- [Device settings](#device-settings)
- [BTHome](#bthome)
- [Advertising, battery, device information](#advertising-battery-device-information)
- [Firmware update (FOTA)](#firmware-update-fota)
- [Current consumption](#current-consumption)

## Hardware

| part | measures | datasheet |
|------|----------|-----------|
| nRF52832 | microcontroller + Bluetooth LE | [nRF52832](https://docs.nordicsemi.com/bundle/ps_nrf52832/page/keyfeatures_html5.html) |
| BMP581 | pressure, temperature | [BMP581](https://www.bosch-sensortec.com/media/boschsensortec/downloads/datasheets/bst-bmp581-ds004.pdf) |
| LSM6DSR | acceleration, rotation rate | [LSM6DSR](https://www.st.com/resource/en/datasheet/lsm6dsr.pdf) |
| HDC1080 | temperature, relative humidity | [HDC1080](https://www.ti.com/lit/gpn/hdc1080) |
| STCC4 | CO₂ | [STCC4](https://sensirion.com/resource/datasheet/STCC4) |
| AT25FF161A | 2 MB SPI flash: data logger + firmware update slot | |

The device advertises as `phyphox:mini <letter><2-digit number>`, e.g. `phyphox:mini A19`.
The number is printed on the device.

## Quick start: getting data

1. Connect and subscribe to the data characteristic of the sensor (notifications).
2. Write the sensor's configuration characteristic (byte 0 = enable plus the sensor's parameters).
3. Write **`0x01` to the run control `cddf0004`**. **Without it the firmware sends nothing at all.**
   phyphox does this itself when you press ▶. Your own scripts have to do it.
4. To stop: write `0x02` to `cddf0004`. A new `0x01` within the same connection only
   works after a `0x02`.

General rules:
- All values are **little endian**; measured values are **float32**.
- Timestamps are **seconds since the start command** (`0x01` on `cddf0004`).
- A notification can carry several records. Always compute the number of records from
  the notification length: `records = length / record size`.
- **Connection interval: not below 30 ms.** At 15 ms every HDC1080 measurement fails and the
  firmware sends −40 °C / 100 %. Only the highest LSM6DSR rates (6667 Hz) need 15 ms.

## GATT overview

All custom UUIDs share the base `cddfXXXX-30f7-4671-8b43-5e40ba53514a`.

| function | data | configuration |
|----------|------|---------------|
| [LSM6DSR](#lsm6dsr) rotation rate / acceleration | `cddf1000` / `cddf1001` | `cddf1002` |
| [HDC1080](#hdc1080) | `cddf1005` | `cddf1006` |
| [BMP581](#bmp581) | `cddf1007` | `cddf1008` |
| [STCC4](#stcc4) | `cddf100b` | `cddf100c` |
| [Data logger](#data-logger) | `cddf1010` | `cddf1011` |
| [Run control](#run-control) | – | `cddf0004` |
| [Device settings](#device-settings) | – | `cddf1022` |
| Battery (standard) | `0x2A19` in service `0x180F` | – |
| Device information (standard) | service `0x180A` | – |
| Firmware update (MCUmgr SMP) | `8d53dc1d-1db7-4cd3-868b-8a527460aa84` | – |

The sensor service has the UUID `cddf1001`, the same as the acceleration characteristic.
Clients must not identify characteristics by UUID alone.

---

### BMP581

| sensor data | `cddf1007-30f7-4671-8b43-5e40ba53514a` |
|-------------|------|
| byte 0–3 | pressure in hPa (float32) |
| byte 4–7 | temperature in °C (float32) |
| byte 8–11 | timestamp in s (float32) |

Record size 12 bytes. A notification carries 1–10 records, depending on the oversampling
(1x: 10, 2x: 6, 4x: 4, 8x: 3, 16x: 2, 32x and above: 1).

| configuration | `cddf1008-30f7-4671-8b43-5e40ba53514a` |
|---------------|------|
| byte 0 | enable: `0x00` off, `0x01` on |
| byte 1 | pressure oversampling (default `0x00`) |
| byte 2 | IIR filter (default `0x01`) |

| value | oversampling | IIR filter |
|-------|--------------|------------|
| `0x00` | 1x | bypass |
| `0x01` | 2x | coefficient 1 |
| `0x02` | 4x | coefficient 3 |
| `0x03` | 8x | coefficient 7 |
| `0x04` | 16x | coefficient 15 |
| `0x05` | 32x | coefficient 31 |
| `0x06` | 64x | coefficient 63 |
| `0x07` | 128x | coefficient 127 |

Values `0x03`/`0x04` in byte 0 belong to an old logging path; use the [data logger](#data-logger) instead.

---

### LSM6DSR

Accelerometer and gyroscope share one configuration. The data layout depends on the
data format (configuration byte 4).

**Float format** (byte 4 = `0`): one record per sample, 16 bytes, timestamp **first**.

| rotation rate `cddf1000` / acceleration `cddf1001` | |
|-------------|------|
| byte 0–3 | timestamp in s (float32) |
| byte 4–7 | x (float32) |
| byte 8–11 | y (float32) |
| byte 12–15 | z (float32) |

Units: acceleration in m/s², rotation rate in °/s.

**int16 format** (byte 4 = `1`): one timestamp per notification, followed by raw values.

| | |
|-------------|------|
| byte 0–3 | timestamp of the first sample in s (float32) |
| then per sample, 6 bytes | x, y, z (int16, raw sensor values) |

The other samples follow at intervals of 1/rate. Conversion of the raw values:

| acceleration range | m/s² per LSB | | rotation range | °/s per LSB |
|---|---|---|---|---|
| 2 g | 0.000598 | | 125 °/s | 0.004375 |
| 4 g | 0.001197 | | 250 °/s | 0.00875 |
| 8 g | 0.002394 | | 500 °/s | 0.0175 |
| 16 g | 0.004788 | | 1000 °/s | 0.035 |
| | | | 2000 °/s | 0.07 |
| | | | 4000 °/s | 0.14 |

| configuration | `cddf1002-30f7-4671-8b43-5e40ba53514a` |
|---------------|------|
| byte 0 | enable (bit mask): bit 0 = accelerometer, bit 1 = gyroscope, e.g. `0x03` = both, `0x00` = off |
| byte 1 | rate (for both): `0x01` 12.5 Hz · `0x02` 26 Hz · `0x03` 52 Hz · `0x04` 104 Hz · `0x05` 208 Hz · `0x06` 416 Hz · `0x07` 833 Hz · `0x08` 1666 Hz · `0x09` 3332 Hz · `0x0A` 6667 Hz |
| byte 2 | acceleration range: `0x00` 2 g · `0x02` 4 g · `0x03` 8 g · `0x01` 16 g |
| byte 3 | rotation range: `0x02` 125 °/s · `0x00` 250 °/s · `0x04` 500 °/s · `0x08` 1000 °/s · `0x0C` 2000 °/s · `0x01` 4000 °/s |
| byte 4 | data format: `0` float · `1` int16 |
| byte 5 | samples per notification: **max. 15 in float format, max. 40 in int16 format** |

Notes:
- From firmware 1.1.4 on, byte 5 is limited to 1–15 (float) or 1–40 (int16). **Up to 1.1.3 it is
  not range-checked**: 0 or larger values overrun the send buffer.
- Up to firmware 1.1.3, the first acceleration sample after writing this configuration is often
  invalid, up to full scale (e.g. 156.85 m/s² at 16 g): the sensor has not settled yet after
  switching on. From 1.1.4 on, the firmware drops the first two samples. With older firmware,
  discard the first sample after every configuration change.
- The actual sampling rate is about 6 % above the nominal rate. Compute frequencies from the timestamps.
- Acceleration in float format is correct in all ranges only from firmware 1.1.1 on (before,
  2/4/8 g were too large by a factor of 9.81). Gyroscope only (byte 0 = `0x02`) delivers data from 1.1.1 on.

---

### HDC1080

| sensor data | `cddf1005-30f7-4671-8b43-5e40ba53514a` |
|-------------|------|
| byte 0–3 | temperature in °C (float32) |
| byte 4–7 | relative humidity in % (float32) |
| byte 8–11 | timestamp in s (float32) |

One record (12 bytes) per notification.

| configuration | `cddf1006-30f7-4671-8b43-5e40ba53514a` |
|---------------|------|
| byte 0 | enable: `0x00` off, `0x01` on |
| byte 1 | measurement interval in **steps of 100 ms**, minimum 300 ms, e.g. `0x0A` = 1 s |

The driver reports "Failed to get correct manufacturer ID" on start-up but measures anyway.

---

### STCC4

| sensor data | `cddf100b-30f7-4671-8b43-5e40ba53514a` |
|-------------|------|
| byte 0–3 | CO₂ in ppm (float32) |
| byte 4–7 | timestamp in s (float32) |

One record (8 bytes) per notification. If the sensor has no new result, nothing is sent.

| configuration | `cddf100c-30f7-4671-8b43-5e40ba53514a` |
|---------------|------|
| byte 0 | `0x00` off · `0x01` on · `0x02` forced recalibration |
| byte 1 | measurement interval in **steps of 100 ms**, minimum 1 s, e.g. `0x0A` = 1 s, `0x28` = 4 s |

**Forced recalibration** (byte 0 = `0x02`): byte 1 is the reference concentration in steps
of 10 ppm (e.g. `42` = 420 ppm, fresh outdoor air). The sensor measures for 30 s at a 1 s
interval, then applies the correction. If the sensor reads too low, the value sticks at
380 ppm. Recalibrate in that case.

---

## Run control

| run control | `cddf0004-30f7-4671-8b43-5e40ba53514a` |
|-------------|------|
| `0x01` start | sets the time reference (t = 0) and enables notifications. Only takes effect after connecting or after `0x02`. |
| `0x02` clear | stops notifications and allows the next start |
| `0x00` pause | no effect |

When the connection drops, all sensors are switched off and, from firmware 1.1.4 on,
notifications stop until the next `0x01`.

Up to firmware 1.1.3:
- A session that ended without `0x02` (the app just disconnected, or paused first) left
  notifications enabled. In the next connection the sensors sent as soon as they were
  configured, before `0x01`, with timestamps relative to the *old* start (e.g. t = 65 s).
  Send `0x02` before disconnecting, or ignore data that arrives before your `0x01`.
- The time reference was stored as a float in seconds of uptime. Its resolution drops with the
  uptime, so after days or weeks without a restart all timestamps carry an offset of a few ms
  up to about 0.1 s. From 1.1.4 on the reference is exact.

## Data logger

Without a phone connected, the phyphox:mini can record CO₂, temperature, humidity and pressure
at a fixed interval into its flash memory. The data can be read out later.

| configuration | `cddf1011-30f7-4671-8b43-5e40ba53514a` (write) |
|---------------|------|
| byte 0 | command: `0x00` stop · `0x01` start · `0x02` read out · `0x03` erase · `0x04` BTHome on/off |
| byte 1 | quantities to log (bit mask, only for start): `0x01` CO₂ · `0x02` temperature · `0x04` humidity · `0x08` pressure, e.g. `0x0F` = all |
| byte 2–3 | parameter (uint16): for start the interval in s (0 → 30 s) · for read-out the maximum age in minutes (0 = everything) · for BTHome 0 = off, otherwise on |

Write all 4 bytes in **one** write. The command is executed when byte 0 is written.

**Reading** `cddf1011` returns the settings currently in effect:

| byte | meaning |
|------|---------|
| 0 | 1 = logging, 0 = stopped |
| 1 | bit mask of the logged quantities |
| 2–3 | interval in s (uint16) |
| 4 | 1 = BTHome on |

**Read-out** (command `0x02`) is sent as notifications on `cddf1010`. A record is:

| byte | content |
|------|---------|
| 0–3 | time in s (**int32**), relative to the start command on `cddf0004`. Records from before are negative. |
| then 4 bytes each (float32) | only the logged quantities, in this order: CO₂ (ppm), temperature (°C), humidity (%), pressure (hPa) |

Record size = 4 + 4 × number of logged quantities (e.g. 20 bytes for all four). Notifications carry
up to 244 bytes; a record is never split. Read the bit mask (byte 1 when reading `cddf1011`)
before parsing.

Important:
- The read-out only runs while the **measurement is started** (`0x01` on `cddf0004`) and
  `cddf1010` is **subscribed**. Otherwise it is aborted without notice.
- **Logging pauses while a phone is connected**, and resumes after disconnecting.
- **Every restart (e.g. a coin cell change or a firmware update) erases the recorded data.**
  The settings are kept and logging continues automatically.
- Starting with a **different selection of quantities erases** the recorded data.
- Capacity: 32 640 records. Then the oldest records are overwritten.
  At a 60 s interval that is about 22 days, at 30 s about 11 days.
- From firmware 1.1.3 on, a full log is read out in about 8 s. Before, the read-out of large
  logs broke off after about 30 s.

## Device settings

| configuration | `cddf1022-30f7-4671-8b43-5e40ba53514a` (write) |
|---------------|------|
| `0x01`, min, max, latency, timeout | request connection parameters: interval min/max in units of 1.25 ms, latency in connection events, supervision timeout in units of 10 ms (one byte each). Applied after about 200 ms. |
| `0x02`, 4 ASCII characters | set a custom name: the device is then called `phyphox:mini <4 characters>`. The characters are shown in **reverse** order (to get `ABCD`, write `0x02 'D' 'C' 'B' 'A'`). The device **restarts immediately**. The name survives firmware updates. |

## BTHome

When switched on (data logger command `0x04`), the phyphox:mini broadcasts its logged values
as [BTHome v2](https://bthome.io/format/) advertisements for 10 s after each logger sample
(e.g. for Home Assistant). Only the quantities in the logger's bit mask are included. During a
burst the device name is missing from the advertising.

## Advertising, battery, device information

- Advertising interval 2 s; for 10 s after a disconnect 50 ms, so it reconnects quickly.
- Battery service `0x180F`: coin cell level in %.
- Device information `0x180A`: manufacturer `phyphox:tools`, model `mini`,
  firmware revision e.g. `1.1.4+0`.

## Firmware update (FOTA)

Over Bluetooth via MCUmgr/SMP (MCUboot). The image has to be uploaded, **marked for the
update** and the device reset. A plain `smpmgr upgrade` with default settings does not mark
it, so the device stays on the old firmware. From 1.1.2 on, the new firmware confirms itself
once it is running. The current version is in [`VERSION`](VERSION).

**Step-by-step guide with the smartphone app nRF Connect (German, with screenshots):**
[`docs/firmware-update-nrfconnect.md`](docs/firmware-update-nrfconnect.md)

## Current consumption

| component | datasheet |
|-----------|-----------|
| BMP581 | 0.55 µA |
| STCC4 | 1 µA |
| HDC1080 | 0.1 µA |
| LSM6DSR | 3 µA |
| nRF52832 | 2 µA (idle) / 8.5 µA (2 s advertising interval) |
| *total* | 6.65 µA / 13.15 µA |

| state | measured |
|-------|----------|
| power down | 5.5 µA |
| idle | 7.8 µA |
| average (2 s advertising interval) | 12.7 µA |
