#!/usr/bin/env python3
"""Device information, battery and GATT structure of a phyphox:mini (v2).

    python test_device_info.py --address E8:C6:21:E2:29:78

v2 specifics:

* The sensor service has its own UUID (cddf1100); in v1 it was the same as the
  accelerometer characteristic (app/src/ble/gatt.c, uuid_sensor_svc).
* Data characteristics are notify only, config characteristics read + write.
* cddf1021 returns 8 bytes: protocol version (2), firmware major/minor/patch,
  uint32le count of dropped live notifications (gatt.c: device_info_read).
* The device name has no trailing newline any more (device_name.c).
* The Battery Service exists and carries a measured value (power/battery.c).
* The SMP service (FOTA) exists only in a build with bootloader.
"""
import asyncio
import struct
import sys

from minitest import spec
from minitest.runner import standalone

# Battery: first measurement 1 s after start, then 2 s after every connection
# (power/battery.c). Until then the value is 100.
BATTERY_SETTLE_S = 3.5


def props(char):
    return {p for p in char.properties if p != "write-without-response"} if char else set()


async def run(dev, rep, args):
    rep.section("Name und GATT-Struktur")
    rep.check("Geraetename beginnt mit 'phyphox:mini'",
              dev.name.startswith("phyphox:mini"), repr(dev.name))
    rep.check("MTU reicht fuer 244-Byte-Notifications",
              dev.client.mtu_size >= 247, f"MTU {dev.client.mtu_size}")

    for title, service in (("Sensor-Service cddf1100", spec.SENSOR_SERVICE),
                           ("Run-Control-Service cddf0001", spec.RUN_SERVICE),
                           ("Battery Service 0x180F", spec.BATTERY_SERVICE)):
        rep.check(f"{title} vorhanden", dev.has_service(service))

    missing = [c for c in spec.ALL_PHYFOB_CHARS if not dev.has_char(c)]
    n = len(spec.ALL_PHYFOB_CHARS)
    rep.check("alle phyphox:mini-Characteristics vorhanden",
              not missing, f"fehlen: {[m[:8] for m in missing]}" if missing
              else f"{n} von {n}")

    # data characteristics: notify only, config: read + write (YAML properties)
    wrong = []
    for char, expected in spec.PROPERTIES.items():
        got = props(dev.get_char(char))
        if dev.has_char(char) and got != expected:
            wrong.append(f"{char[4:8]}: {sorted(got)} statt {sorted(expected)}")
    rep.check("GATT-Eigenschaften wie in phyfob-interface.yaml", not wrong,
              "; ".join(wrong) if wrong else f"{len(spec.PROPERTIES)} Characteristics geprueft")

    # The name in the GAP service follows the advertised one (bt_set_name).
    if dev.has_char(spec.GAP_DEVICE_NAME):
        try:
            gap_raw = (await dev.read(spec.GAP_DEVICE_NAME)).decode("utf-8", "replace")
            # dev.name is stripped by MiniDevice, so the raw GAP value is where
            # v1's trailing newline would show
            rep.check("GAP-Name ohne Zeilenumbruch am Ende (v1 hatte '\\n')",
                      "\n" not in gap_raw, repr(gap_raw))
            rep.check("GAP-Name stimmt mit dem beworbenen Namen ueberein",
                      gap_raw.strip() == dev.name, f"GAP {gap_raw!r}, Advertising {dev.name!r}")
        except Exception as exc:                  # noqa: BLE001
            rep.warn("GAP-Name lesbar", f"{type(exc).__name__}: {exc}")

    # ------------------------------------------------------------------
    rep.section("Protokoll- und Firmware-Version (cddf1021)")
    info = None
    try:
        raw = await dev.read(spec.DEVICE_INFO)
        rep.check("acht Byte lang", len(raw) == struct.calcsize(spec.DEVICE_INFO_FORMAT),
                  f"{len(raw)} Byte: {raw.hex()}")
        if len(raw) >= 8:
            proto, major, minor, patch, dropped = struct.unpack_from(
                spec.DEVICE_INFO_FORMAT, raw)
            info = (proto, (major, minor, patch), dropped)
    except Exception as exc:                      # noqa: BLE001
        rep.check("cddf1021 lesbar", False, f"{type(exc).__name__}: {exc}")

    if info:
        proto, version, dropped = info
        rep.check(f"Protokollversion {spec.PROTOCOL_VERSION}", proto == spec.PROTOCOL_VERSION,
                  f"gelesen {proto}")
        rep.check("Firmware-Version wie in phyfob-interface.yaml",
                  version == spec.FIRMWARE_VERSION,
                  f"gelesen {'.'.join(map(str, version))}, "
                  f"YAML {'.'.join(map(str, spec.FIRMWARE_VERSION))}")
        # The counter restarts with every connection and only counts live
        # notifications that found no free transmit slot.
        rep.check("keine verworfenen Notifications seit dem Verbinden", dropped == 0,
                  f"{dropped} verworfen")
        rep.metric("device.dropped_notifications", dropped,
                   label="verworfene Notifications (cddf1021)")

    # ------------------------------------------------------------------
    rep.section("Device Information Service")
    strings = {}
    for title, char in (("Hersteller", spec.DIS_MANUFACTURER),
                        ("Modell", spec.DIS_MODEL),
                        ("Firmware-Version", spec.DIS_FIRMWARE)):
        if not dev.has_char(char):
            rep.skip(title, "Characteristic nicht vorhanden")
            continue
        try:
            strings[title] = await dev.read_string(char)
            rep.check(title, bool(strings[title]), repr(strings[title]))
        except Exception as exc:                  # noqa: BLE001
            rep.check(title, False, f"{type(exc).__name__}: {exc}")
    if strings.get("Hersteller") is not None:
        rep.check("Hersteller ist 'phyphox:tools'", strings["Hersteller"] == "phyphox:tools",
                  repr(strings["Hersteller"]))
    if strings.get("Modell") is not None:
        rep.check("Modell ist 'mini'", strings["Modell"] == "mini", repr(strings["Modell"]))
    if info and strings.get("Firmware-Version"):
        want = ".".join(map(str, info[1]))
        rep.check("DIS-Firmware-String beginnt mit der Version aus cddf1021",
                  strings["Firmware-Version"].startswith(want),
                  f"DIS {strings['Firmware-Version']!r}, cddf1021 {want}")

    # ------------------------------------------------------------------
    rep.section("Update-Dienst (SMP)")
    if dev.has_service(spec.SMP_SERVICE):
        rep.info("SMP-Service vorhanden", "Build mit Bootloader (FOTA moeglich)")
    else:
        rep.info("SMP-Service fehlt", "Build ohne Bootloader - erwartet bei einem "
                                      "Bau ohne --sysbuild, FOTA geht dann nicht")

    # ------------------------------------------------------------------
    rep.section("Batterie")
    if not dev.has_char(spec.BATTERY_LEVEL):
        rep.check("Battery Service vorhanden", False, "0x2A19 fehlt")
        return
    await asyncio.sleep(BATTERY_SETTLE_S)          # let the measurement after connect run
    raw = await dev.read(spec.BATTERY_LEVEL)
    if len(raw) != 1:
        rep.check("Ladezustand ist ein Byte", False, f"{len(raw)} Byte: {raw.hex()}")
        return
    lo, hi = spec.PLAUSIBLE["battery"]
    rep.metric("device.battery_pct", raw[0], unit="%", label="Ladezustand")
    rep.within("Ladezustand plausibel", raw[0], lo, hi, unit=" %")
    if raw[0] == 100:
        rep.info("Ladezustand 100 %", "kann ein frischer Akku sein, ist aber auch der Wert "
                                      "vor der ersten Messung - bei verdaechtigem Wert "
                                      "spaeter erneut pruefen")


if __name__ == "__main__":
    sys.exit(standalone(run, "device-info"))
