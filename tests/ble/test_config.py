#!/usr/bin/env python3
"""Configuration characteristics of a phyphox:mini (v2): read-back and rejection.

    python test_config.py --address E8:C6:21:E2:29:78

What v2 does (app/src/ble/gatt.c: cfg_read / cfg_write,
app/src/sensors/sensor_common.c: phyfob_sensor_merge_config, <sensor>_cfg.c):

* A config characteristic can be read and returns the configuration in effect.
* A write is merged with that configuration: bytes that are not written keep
  their value. The merged result is checked; if it is invalid the write is
  answered with ATT error 0x13 (Value Not Allowed) and nothing changes.
* The raw bytes are returned, not what the sensor did with them (an HDC1080
  interval byte below 3 reads back as written although the sensor measures
  every 300 ms).
* When the connection ends, enable is set to 0; all other bytes stay.

Also checked here: cddf1022 (device settings) rejects invalid commands. Valid
name commands are NOT sent, they would change the name stored in the fob.

No sensor is ever sent enable = 2 with a usable reference value: for the STCC4
that starts a forced recalibration, which changes the sensor permanently.
"""
import sys

from minitest import spec
from minitest.runner import standalone

BAD = spec.ATT_VALUE_NOT_ALLOWED

SENSORS = [
    # title, characteristic, defaults (what a fresh fob reads)
    ("BMP581", spec.BMP_CFG, spec.BMP_DEFAULT),
    ("HDC1080", spec.HDC_CFG, spec.HDC_DEFAULT),
    ("STCC4", spec.STCC4_CFG, spec.STCC4_DEFAULT),
    ("LSM6DSR", spec.LSM_CFG, spec.LSM_DEFAULT),
]


def merged(current, payload):
    """What the firmware stores after a write at offset 0: the written bytes
    over the current ones, as long as the longer of the two."""
    out = bytearray(current)
    out[:len(payload)] = payload      # also extends if the payload is longer
    return bytes(out)


def lsm(**changes):
    """The default LSM config with single bytes replaced, by field name."""
    index = {"enable": 0, "rate": 1, "range_acc": 2, "range_gyr": 3, "format": 4,
             "event_size": 5}
    cfg = bytearray(spec.LSM_DEFAULT)
    for name, value in changes.items():
        cfg[index[name]] = value
    return bytes(cfg)


# --- valid writes: (title, payload) ------------------------------------------
# enable = 1 appears once per sensor; the run is not started in this test, so
# nothing is streamed even though the sensors are switched on.
VALID = {
    spec.BMP_CFG: [
        ("enable=1, 4x, IIR 3", bytes([1, 0x02, 0x02])),
        ("nur Byte 0 geschrieben (1 Byte): Rest bleibt", bytes([0])),
        ("128x, IIR 127 (hoechste Codes)", bytes([0, 0x07, 0x07])),
        ("Auslieferungszustand", spec.BMP_DEFAULT),
    ],
    spec.HDC_CFG: [
        ("enable=1, 500 ms", bytes([1, 5])),
        ("nur Byte 0 geschrieben (1 Byte): Intervall bleibt", bytes([0])),
        ("Intervallbyte 1 (unter dem Minimum): wird unveraendert zurueckgegeben", bytes([0, 1])),
        ("Auslieferungszustand", spec.HDC_DEFAULT),
    ],
    spec.STCC4_CFG: [
        ("enable=1, 2 s", bytes([1, 20])),
        ("nur Byte 0 geschrieben (1 Byte): Intervall bleibt", bytes([0])),
        ("Auslieferungszustand", spec.STCC4_DEFAULT),
    ],
    spec.LSM_CFG: [
        ("alles auf Nicht-Standardwerte (int16, 40 Samples), enable=0",
         spec.lsm_config(0, 0x06, range_acc=0x02, range_gyr=0x04,
                         fmt=spec.LSM_FORMAT_INT16, event_size=40)),
        ("nur Byte 0 und 1 geschrieben (2 Byte): Rest bleibt", bytes([0, 0x05])),
        ("float, 15 Samples (hoechster Wert im Float-Format)",
         spec.lsm_config(0, 0x05, fmt=spec.LSM_FORMAT_FLOAT, event_size=15)),
        ("sechs Byte ohne Byte 6", spec.lsm_config(0, 0x04)[:6]),
        ("enable=3 (Beschleunigung und Gyroskop)", spec.lsm_config(0x03, 0x04)),
        ("Auslieferungszustand", spec.LSM_DEFAULT),
    ],
}

# --- invalid writes: (title, payload), every one must give ATT 0x13 ----------
INVALID = {
    spec.BMP_CFG: [
        ("enable=2", bytes([2])),
        ("enable=3 (v1: RAM-Logging, entfaellt)", bytes([3])),
        ("enable=4 (v1: RAM-Logging, entfaellt)", bytes([4])),
        ("enable=0xFF", bytes([0xFF])),
        ("Oversampling 8", bytes([1, 8])),
        ("IIR 8", bytes([1, 0, 8])),
    ],
    spec.HDC_CFG: [
        ("enable=2", bytes([2])),
        ("enable=0xFF", bytes([0xFF])),
    ],
    spec.STCC4_CFG: [
        ("enable=3", bytes([3])),
        ("enable=0xFF", bytes([0xFF])),
        # enable=2 needs a reference value in byte 1; 0 is rejected. A 2 with a
        # usable reference would start a calibration, so this is the only form
        # ever sent - and it is followed by a write of the defaults.
        ("enable=2 mit Referenzwert 0", bytes([2, 0])),
    ],
    spec.LSM_CFG: [
        ("enable=4 (nur Bit 0 und 1 gueltig)", lsm(enable=4)),
        ("Rate 0", lsm(rate=0)),
        ("Rate 11", lsm(rate=11)),
        ("Beschleunigungsbereich 4", lsm(range_acc=4)),
        ("Gyroskopbereich 3", lsm(range_gyr=3)),
        ("Gyroskopbereich 0x10", lsm(range_gyr=0x10)),
        ("Format 2", lsm(format=2)),
        ("event_size 0", lsm(event_size=0)),
        ("float mit event_size 16 (Puffer fasst 15)",
         lsm(format=spec.LSM_FORMAT_FLOAT, event_size=spec.LSM_FLOAT_MAX_EVENT_SIZE + 1)),
        ("float mit event_size 40",
         lsm(format=spec.LSM_FORMAT_FLOAT, event_size=40)),
        ("int16 mit event_size 41 (4 + 6*41 > 244 Byte)",
         lsm(format=spec.LSM_FORMAT_INT16, event_size=spec.LSM_INT16_MAX_EVENT_SIZE + 1)),
    ],
}

# cddf1022: every one must give ATT 0x13 (device_settings.c: ble_device_settings_write)
INVALID_DEVICE = [
    ("Verbindungsparameter: Intervall unter 7,5 ms", bytes([0x01, 5, 5, 0, 100])),
    ("Verbindungsparameter: min groesser als max", bytes([0x01, 12, 6, 0, 100])),
    ("Verbindungsparameter: Timeout unter 100 ms", bytes([0x01, 12, 12, 0, 9])),
    ("Verbindungsparameter: zu kurz (3 Byte)", bytes([0x01, 12, 12])),
    ("Befehl 0x00", bytes([0x00])),
    ("Befehl 0x04 (unbekannt)", bytes([0x04])),
    ("Befehl 0xFF", bytes([0xFF])),
    ("Name 0x02 mit zu wenig Zeichen", bytes([0x02, 0x41, 0x42, 0x43])),
    ("Name 0x03 mit 9 Zeichen (hoechstens 8)", bytes([0x03]) + b"123456789"),
]


async def run(dev, rep, args):
    for title, char, _ in SENSORS:
        if not dev.has_char(char):
            rep.check(f"{title}: Config-Characteristic vorhanden", False, char[:8])
            return

    # ------------------------------------------------------------------
    rep.section("Lesen: die Konfiguration in Kraft")
    for title, char, default in SENSORS:
        cfg = await dev.read(char)
        rep.check(f"{title}: Config lesbar und mindestens {len(default)} Byte lang",
                  len(cfg) >= len(default), f"{cfg.hex()}")
        # Only byte 0 is certain on a connection that follows other tests;
        # the other bytes show what the last test left behind.
        rep.check(f"{title}: enable ist 0 nach dem Verbinden", cfg[:1] == b"\x00", f"{cfg.hex()}")
        if cfg != default:
            rep.info(f"{title}: Stand weicht vom Auslieferungszustand ab",
                     f"gelesen {cfg.hex()}, Auslieferungszustand {default.hex()} "
                     f"(normal, wenn vorher ein Test lief oder das Board nicht neu gestartet wurde)")

    # ------------------------------------------------------------------
    rep.section("Schreiben und Zuruecklesen (mit Bestand verschmolzen)")
    for title, char, _ in SENSORS:
        ok_all = True
        for case, payload in VALID[char]:
            before = await dev.read(char)
            code = await dev.write_expect_error(char, payload)
            after = await dev.read(char)
            want = merged(before, payload)
            ok = code is None and after == want
            ok_all &= ok
            rep.check(f"{title}: {case}", ok,
                      f"geschrieben {payload.hex()}, vorher {before.hex()}, "
                      f"gelesen {after.hex()}, erwartet {want.hex()}"
                      + ("" if code is None else f", Antwort ATT {code:#04x}"))
        rep.metric(f"config.{title.lower()}_readback_ok", 1.0 if ok_all else 0.0,
                   label=f"{title}: Zuruecklesen stimmt (1=ja)")

    # ------------------------------------------------------------------
    rep.section("Verbindungsende schaltet die Sensoren ab (enable = 0)")
    switched_on = {
        spec.BMP_CFG: spec.bmp_config(1, 0x02, 0x03),
        spec.HDC_CFG: bytes([1, 0x0A]),
        spec.STCC4_CFG: bytes([1, 0x0A]),
        spec.LSM_CFG: spec.lsm_config(0x01, 0x04, fmt=spec.LSM_FORMAT_INT16, event_size=40),
    }
    for char, payload in switched_on.items():
        await dev.write(char, payload)
    for title, char, _ in SENSORS:
        cfg = await dev.read(char)
        rep.check(f"{title}: enable=1 gelesen vor dem Trennen", cfg[:1] == b"\x01", cfg.hex())
    await dev.reconnect()
    for title, char, _ in SENSORS:
        cfg = await dev.read(char)
        want = b"\x00" + switched_on[char][1:]
        rep.check(f"{title}: nach neuer Verbindung enable=0, Rest unveraendert",
                  cfg == want, f"gelesen {cfg.hex()}, erwartet {want.hex()}")

    # ------------------------------------------------------------------
    rep.section("Ungueltige Konfiguration wird abgelehnt (ATT 0x13), Stand bleibt")
    defaults = {char: default for _, char, default in SENSORS}
    # known starting point, so that a write that is wrongly accepted shows
    for title, char, default in SENSORS:
        await dev.write(char, default)
    for title, char, _ in SENSORS:
        for case, payload in INVALID[char]:
            before = await dev.read(char)
            code = await dev.write_expect_error(char, payload)
            after = await dev.read(char)
            rep.check(f"{title}: {case}", code == BAD and after == before,
                      f"Antwort: {'angenommen' if code is None else hex(code)}; "
                      f"Config {before.hex()} -> {after.hex()}")
        # if anything was wrongly accepted (STCC4 enable=2!), put the sensor back
        await dev.write(char, defaults[char])

    # ------------------------------------------------------------------
    rep.section("Geraete-Einstellungen cddf1022")
    for case, payload in INVALID_DEVICE:
        code = await dev.write_expect_error(spec.DEVICE_CFG, payload)
        rep.check(f"abgelehnt: {case}", code == BAD,
                  f"Antwort: {'angenommen' if code is None else hex(code)}")
    code = await dev.write_expect_error(spec.DEVICE_CFG, spec.conn_params(30.0, 30.0, 0, 2500))
    rep.check("gueltig: 30 ms, Latenz 0, Timeout 2,5 s", code is None,
              f"Antwort: {'angenommen' if code is None else hex(code)}")
    rep.info("Namensbefehle 0x02/0x03", "nicht geprueft: ein gueltiger Befehl wuerde den im "
                                        "Board gespeicherten Namen aendern")

    # ------------------------------------------------------------------
    rep.section("Aufraeumen")
    for title, char, default in SENSORS:
        await dev.write(char, default)
    off = [bool((await dev.read(char))[0] == 0) for _, char, _ in SENSORS]
    rep.check("alle Sensoren aus", all(off), str(off))


if __name__ == "__main__":
    sys.exit(standalone(run, "config"))
