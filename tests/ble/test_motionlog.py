#!/usr/bin/env python3
"""Motion datalogger of a phyphox:mini (firmware v2; 1.2.0 had the same protocol).

Acceleration and angular rate are recorded while no phone is connected: the
test arms a recording (command 0x05), drops the link, waits, reconnects -
which ends the recording - and reads it out (command 0x06). It checks the
state read, the number of samples, the time axis (strictly increasing,
constant spacing, real rate), the values of a fob lying still (|a| = 1 g,
angular rate about 0, no settling spike of the gyroscope at the start), the
wall-clock time of the recording, that invalid start commands are rejected
(ATT 0x13), that other motion settings keep the recording (v2, unlike
1.2.0) and that the environment readout (0x02) sends nothing in motion mode.

Switching to motion mode erases the environment log of the board. At the
end the original datalog configuration is restored (also erasing the motion
recording if the board was in environment mode).

    python test_motionlog.py --board A14 --log-seconds 30
"""
import asyncio
import math
import struct
import time

from minitest import spec
from minitest.runner import standalone


def extra(p):
    p.add_argument("--log-seconds", type=float, default=60.0,
                   help="wie lange ohne Verbindung aufgezeichnet wird")
    p.add_argument("--rate", type=int, default=0x05,
                   help="Ratencode 1-5 (12,5 ... 208 Hz)")
    p.add_argument("--idle", type=float, default=3.0,
                   help="Ruhezeit, nach der ein Abruf als beendet gilt")
    p.add_argument("--no-restore", dest="restore", action="store_false",
                   help="die urspruengliche Datalog-Konfiguration nicht zuruecksetzen")


NOMINAL_HZ = {1: 12.5, 2: 26.0, 3: 52.0, 4: 104.0, 5: 208.0}
SENSORS = spec.MOTION_ACC | spec.MOTION_GYR
RANGE_ACC, RANGE_GYR = 0x02, 0x04          # 4 g, 500 dps


async def read_state(dev):
    return spec.parse_datalog_state(await dev.read(spec.DATALOG_CFG))


async def collect(dev, stream, command, idle, timeout=180.0):
    """Send a dump command and wait until the notifications stop."""
    stream.packets.clear()
    t0 = time.monotonic()
    await dev.write(spec.DATALOG_CFG, command)
    seen, quiet_since = -1, time.monotonic()
    while time.monotonic() - t0 < timeout:
        if len(stream.packets) != seen:
            seen, quiet_since = len(stream.packets), time.monotonic()
        if time.monotonic() - quiet_since > idle:
            break
        await asyncio.sleep(0.2)
    return list(stream.packets), quiet_since - t0


def parse_samples(packets, sensors):
    size = spec.motion_record_size(sensors)
    names = spec.motion_record_fields(sensors)
    fmt = "<" + "f" * len(names)
    rows, bad = [], []
    for _, p in packets:
        if len(p) % size:
            bad.append(len(p))
        for off in range(0, len(p) - size + 1, size):
            rows.append(dict(zip(names, struct.unpack_from(fmt, p, off))))
    return rows, bad


async def run(dev, rep, args):
    rep.section("Zustand lesen")
    original = await read_state(dev)
    if not rep.check("Datalog-Zustand lesbar", original is not None, str(original)):
        return
    if original["motion"] is None:
        rep.skip("Bewegungs-Datalogger", "Firmware ohne Bewegungs-Datalogger (Zustand nur 5 Byte)")
        return
    rep.info("Ausgangszustand", str(original))

    # ------------------------------------------------------------------
    rep.section("Ungueltige Start-Befehle")
    for title, frame in (
            ("Sensoren = 0", spec.motion_start_command(0, 0, args.rate)),
            ("Sensoren = 0x04", spec.motion_start_command(0x04, 0, args.rate)),
            ("Rate 0", spec.motion_start_command(SENSORS, 0, 0x00)),
            ("Rate 0x06 (416 Hz)", spec.motion_start_command(SENSORS, 0, 0x06)),
            ("Beschleunigung Bereich 0x04", spec.motion_start_command(SENSORS, 0, args.rate, 0x04)),
            ("Drehrate Bereich 0x03", spec.motion_start_command(SENSORS, 0, args.rate, RANGE_ACC, 0x03))):
        code = await dev.write_expect_error(spec.DATALOG_CFG, frame)
        rep.check(f"{title} wird abgelehnt (ATT 0x13)", code == spec.ATT_VALUE_NOT_ALLOWED,
                  f"Antwort: {'angenommen' if code is None else hex(code)}")
    after = await read_state(dev)
    rep.check("Zustand nach abgelehnten Befehlen unveraendert",
              after["motion"]["mode"] == original["motion"]["mode"]
              and after["motion"]["sensors"] == original["motion"]["sensors"], str(after))

    # ------------------------------------------------------------------
    rep.section("Aufnahme vorbereiten")
    # the 17-byte run event: its system time dates the recording
    await dev.write(spec.RUN_CONTROL, spec.phyphox_event(spec.RUN_START, int(time.time() * 1000)))
    await dev.write(spec.DATALOG_CFG,
                    spec.motion_start_command(SENSORS, 0, args.rate, RANGE_ACC, RANGE_GYR))
    await asyncio.sleep(0.5)
    armed = (await read_state(dev))["motion"]
    rep.check("Betriebsart Bewegung, Aufnahme vorbereitet",
              armed["mode"] == spec.DL_MODE_MOTION and armed["state"] == spec.MOTION_ARMED,
              str(armed))
    rep.check("Einstellungen werden zurueckgelesen",
              (armed["sensors"], armed["rate"], armed["range_acc"], armed["range_gyr"])
              == (SENSORS, args.rate, RANGE_ACC, RANGE_GYR), str(armed))
    rep.check("Kapazitaet im Zustand (Byte 33-36)", armed["capacity"] == spec.MOTION_SAMPLES_BOTH,
              f"{armed['capacity']} (erwartet {spec.MOTION_SAMPLES_BOTH})")

    # ------------------------------------------------------------------
    rep.section("Aufzeichnen")
    await dev.disconnect()
    t_disc = time.time()
    rep.info("getrennt", f"zeichnet {args.log_seconds:.0f}s ohne Verbindung auf")
    await asyncio.sleep(args.log_seconds)
    await dev.reconnect()
    gone = time.time() - t_disc
    await asyncio.sleep(1.0)
    st = (await read_state(dev))["motion"]
    rep.info("wieder verbunden", f"{gone:.1f}s getrennt, Zustand {st}")
    rep.check("Aufnahme endete mit dem Verbinden",
              st["state"] == spec.MOTION_IDLE and st["end_reason"] == spec.END_CONNECT, str(st))
    rep.check("Aufnahme vorhanden", st["recordings"] >= 1 and st["samples"] > 0, str(st))
    duration = st["duration_ms"] / 1000.0
    rep.check("Dauer passt zur Trennzeit", args.log_seconds * 0.5 < duration <= gone + 1,
              f"{duration:.1f}s aufgenommen, {gone:.1f}s getrennt")
    # Windows keeps the link a few seconds after disconnect(); one second
    # resolution of the wall-clock time
    rep.check("Uhrzeit des Aufnahmebeginns passt",
              st["utc_start"] and -2 <= st["utc_start"] - t_disc <= 15,
              f"Beginn {st['utc_start'] - t_disc:+.0f}s nach dem Trennen")
    period = st["period_ns"] / 1e9
    nominal = NOMINAL_HZ.get(args.rate, 208.0)
    if period:
        rep.metric("motionlog.rate_hz", 1 / period, "Hz", label="gemessene Abtastrate")
        rep.check("Abtastrate plausibel (Nennrate +-10 %)",
                  0.9 * nominal < 1 / period < 1.1 * nominal,
                  f"{1 / period:.2f} Hz bei Nennrate {nominal:g} Hz")

    # ------------------------------------------------------------------
    rep.section("Auslesen")
    await dev.restart_run()
    async with dev.stream(spec.DATALOG_DATA) as stream:
        packets, took = await collect(dev, stream, spec.motion_dump_command(0), args.idle)
        rows, bad = parse_samples(packets, SENSORS)
        size = spec.motion_record_size(SENSORS)
        rep.check("Werte kommen an", len(rows) > 0, f"{len(packets)} Pakete, {len(rows)} Werte")
        rep.check(f"Paketlaengen sind Vielfache von {size} Byte", not bad, f"abweichend: {bad[:5]}")
        rep.check("Anzahl wie im Zustand", len(rows) == st["samples"],
                  f"{len(rows)} ausgelesen, Zustand {st['samples']}")
        if took > 0:
            rep.metric("motionlog.dump_samples_per_s", len(rows) / took, label="Abrufgeschwindigkeit")

        if len(rows) > 10:
            ts = [r["t"] for r in rows]
            d = [b - a for a, b in zip(ts, ts[1:])]
            mean = sum(d) / len(d)
            rep.check("Zeit beginnt bei 0", abs(ts[0]) < 1e-6, f"t0 = {ts[0]}")
            rep.check("Zeit streng aufsteigend", all(x > 0 for x in d),
                      f"{sum(1 for x in d if x <= 0)} Rueckspruenge")
            worst = max(abs(x - mean) for x in d)
            # gaps only after a FIFO overrun (flag bit 1)
            rep.check("Abstand gleichmaessig (+-10 %)",
                      worst < 0.1 * mean or st["flags"] & 0x02,
                      f"mittel {mean * 1e3:.4f} ms, groesste Abweichung {worst * 1e3:.3f} ms")
            if period:
                rep.near("Abstand = gemessene Periode", mean, period, tol_rel=0.001)

            mags = [math.sqrt(r["ax"] ** 2 + r["ay"] ** 2 + r["az"] ** 2) for r in rows]
            rep.near("|a| in Ruhe = 9,81 m/s2", sum(mags) / len(mags), 9.81, tol_rel=0.05)
            gyro = [max(abs(r["gx"]), abs(r["gy"]), abs(r["gz"])) for r in rows]
            rep.check("Drehrate in Ruhe < 5 dps (Mittel)", sum(gyro) / len(gyro) < 5,
                      f"Mittel {sum(gyro) / len(gyro):.2f} dps")
            # the gyroscope settles for ~40 ms after switching on
            rep.check("kein Einschwingen am Anfang (erste 10 Werte < 20 dps)",
                      max(gyro[:10]) < 20, f"max {max(gyro[:10]):.1f} dps")

        packets, _ = await collect(dev, stream, spec.datalog_command(spec.DL_DUMP), args.idle)
        rep.check("Umwelt-Abruf (0x02) sendet in Betriebsart Bewegung nichts",
                  not packets, f"{len(packets)} Pakete")
    await dev.clear_run()

    # ------------------------------------------------------------------
    rep.section("Ohne Start-Befehl wird nichts aufgenommen")
    await dev.disconnect()
    await asyncio.sleep(8)
    await dev.reconnect()
    again = (await read_state(dev))["motion"]
    rep.check("keine neue Aufnahme", again["recordings"] == st["recordings"]
              and again["samples"] == st["samples"], str(again))

    # ------------------------------------------------------------------
    rep.section("Andere Einstellungen loeschen die Aufnahme nicht")
    await dev.write(spec.DATALOG_CFG, spec.motion_start_command(spec.MOTION_ACC, 0, 0x01))
    await asyncio.sleep(0.5)
    await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_STOP))
    await asyncio.sleep(0.5)
    other = (await read_state(dev))["motion"]
    rep.check("Aufnahme noch vorhanden", other["recordings"] == st["recordings"]
              and other["samples"] == st["samples"], str(other))
    rep.check("nicht mehr vorbereitet nach Stopp", other["state"] == spec.MOTION_IDLE, str(other))
    rep.check("Kapazitaet mit einem Sensor", other["capacity"] == spec.MOTION_SAMPLES_ONE,
              f"{other['capacity']} (erwartet {spec.MOTION_SAMPLES_ONE})")

    # ------------------------------------------------------------------
    rep.section("Aufraeumen")
    if not args.restore:
        rep.skip("urspruengliche Konfiguration", "per --no-restore abgewaehlt")
        return
    om = original["motion"]
    if om["mode"] == spec.DL_MODE_MOTION and om["sensors"]:
        # back to the motion settings, without a recording armed
        await dev.write(spec.DATALOG_CFG, spec.motion_start_command(
            om["sensors"], om["delay_s"], om["rate"], om["range_acc"], om["range_gyr"]))
        await asyncio.sleep(0.3)
        await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_STOP))
    elif original["mask"] and original["interval_s"]:
        await dev.write(spec.DATALOG_CFG, spec.datalog_command(
            spec.DL_START, original["mask"], original["interval_s"]))
        if not original["running"]:
            await asyncio.sleep(0.3)
            await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_STOP))
    else:
        await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_STOP))
    await asyncio.sleep(0.5)
    restored = await read_state(dev)
    same = (restored["running"], restored["mask"], restored["interval_s"],
            restored["motion"]["mode"]) == (original["running"], original["mask"],
                                            original["interval_s"], om["mode"])
    rep.check("urspruengliche Konfiguration wiederhergestellt", same,
              f"{restored} vs urspruenglich {original}")


if __name__ == "__main__":
    raise SystemExit(standalone(run, "motionlog", extra))
