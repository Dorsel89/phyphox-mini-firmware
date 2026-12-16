#!/usr/bin/env python3
"""Standalone logging (datalog) of a phyphox:mini, firmware v2.

Logging only runs while no client is connected, so the test configures the
device, drops the link, waits, reconnects and then asks for the data. It
checks that as many records come back as were written, that the record
layout follows the sensor mask, that a different mask keeps the log (values
a record does not hold come back as NaN), and that the age filter works.

v2 specifics (app/src/datalog/datalog.c, record format 2):

* A readout (0x02) is only answered while a measurement runs, i.e. after 0x01
  was written to cddf0004, and while cddf1010 is subscribed. Without that
  nothing is sent.
* The readout runs in its own work queue: the GATT write returns at once.
* Time stamps are seconds relative to the start of the measurement, so
  records logged before it are negative. The records themselves carry no time:
  a segment header gives the time of the first record behind it, the others
  follow at the logging interval. This test sends no wall-clock time (1-byte
  run control writes only), so every time stamp comes from the logger clock of
  the running session; test_datalog_time.py covers the wall-clock time.
* The records lie on a fixed raster (start + n * interval). Inside one logging
  phase the distance between two records is therefore the interval, or a
  multiple of it if a point was missed. A start command restarts the raster
  (first record one interval after the command), so between two phases - here:
  the partial mask and the full mask - the distance can be any whole number
  of seconds from one interval up. The test judges the distances inside each
  phase strictly and the phase boundary separately.
* Starting with another sensor mask does not erase the log any more (every
  segment header holds its mask; values it lacks come back as NaN).
* Unknown commands and a start mask above 0x0F are rejected with ATT 0x13.
* Capacity: spec.DL_CAPACITY_RECORDS (taken from the interface file).

The original datalog configuration is restored at the end. The log itself is
erased at the start of the test (as before).

    python test_datalog.py --address E8:C6:21:E2:29:78 --log-seconds 180
"""
import asyncio
import math
import struct
import sys
import time

from minitest import spec
from minitest.runner import standalone

# Scan, connect and service discovery cost this much recording time per
# reconnect: the fob only pauses logging once the connection is up, but we
# measure from the moment we disconnect until the reconnect has returned.
RECONNECT_OVERHEAD_S = 12.0

# Between the last record and the start of the measurement lie: up to one
# interval, service discovery, the 3 s "nothing without start" check below.
START_MARGIN_S = 30.0

# The cut-off of the age filter is computed on whole seconds of the logger
# clock; the expected record count is taken with this much room on each side.
AGE_TOL_S = 3.0

# phase 1 logs only these two values, phase 2 all four
PARTIAL_MASK = spec.DL_TEMP | spec.DL_PRESSURE


def extra(p):
    p.add_argument("--interval", type=int, default=2,
                   help="Aufzeichnungsintervall in Sekunden")
    p.add_argument("--log-seconds", type=float, default=180.0,
                   help="wie lange ohne Verbindung aufgezeichnet wird "
                        "(ein Drittel davon mit Teilmaske)")
    p.add_argument("--max-age", type=int, default=2,
                   help="Minuten fuer den zweiten, gefilterten Dump (0 = aus)")
    p.add_argument("--idle", type=float, default=4.0,
                   help="Ruhezeit, nach der ein Dump als beendet gilt")
    p.add_argument("--no-restore", dest="restore", action="store_false",
                   help="die urspruengliche Datalog-Konfiguration nicht zuruecksetzen")


def parse_state(raw):
    if len(raw) < 5:
        return None
    return {"running": raw[0], "mask": raw[1],
            "interval_s": struct.unpack_from("<H", raw, 2)[0], "bthome": raw[4]}


def parse_records(packets, mask):
    """Records of the layout `mask` (the mask in effect when the dump ran).
    A value the stored record did not contain arrives as NaN."""
    size = spec.datalog_record_size(mask)
    names = [n for bit, n in spec.DL_FIELDS if mask & bit]
    fmt = "<i" + "f" * len(names)
    records, bad = [], []
    for _, p in packets:
        if len(p) % size:
            bad.append(len(p))
        for off in range(0, len(p) - size + 1, size):
            values = struct.unpack_from(fmt, p, off)
            records.append(dict(zip(["t"] + names, values)))
    return records, size, bad


def finite(v):
    return not math.isnan(v)


async def collect_dump(dev, stream, mask, cmd_param, idle, timeout=180.0):
    """Ask for a dump and wait until the notifications stop.

    Returns the packets and the time from the write until the last packet.
    The write itself returns at once in v2, the firmware sends from its own
    work queue."""
    stream.packets.clear()
    t0 = time.monotonic()
    await dev.write(spec.DATALOG_CFG,
                    spec.datalog_command(spec.DL_DUMP, mask, cmd_param))
    seen, quiet_since = -1, time.monotonic()
    while time.monotonic() - t0 < timeout:
        if len(stream.packets) != seen:
            seen, quiet_since = len(stream.packets), time.monotonic()
        if time.monotonic() - quiet_since > idle:
            break
        await asyncio.sleep(0.2)
    packets = list(stream.packets)
    last = packets[-1][0] - t0 if packets else 0.0
    return packets, last


async def record_offline(dev, seconds):
    """Disconnect, let the fob log for `seconds`, reconnect. Returns how long
    the link really was down (an upper bound for the recording time)."""
    await dev.disconnect()
    t_disconnect = time.time()
    await asyncio.sleep(seconds)
    await dev.reconnect()
    return time.time() - t_disconnect


async def run(dev, rep, args):
    rep.section("Konfiguration lesen und schreiben")
    original = parse_state(await dev.read(spec.DATALOG_CFG))
    if not rep.check("Konfiguration lesbar", original is not None, str(original)):
        return
    rep.info("Ausgangszustand", str(original))

    probe_mask = spec.DL_TEMP | spec.DL_PRESSURE
    await dev.write(spec.DATALOG_CFG,
                    spec.datalog_command(spec.DL_START, probe_mask, 77))
    await asyncio.sleep(0.4)
    got = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("geschriebene Konfiguration wird zurueckgelesen",
              got and got["mask"] == probe_mask and got["interval_s"] == 77
              and got["running"] == 1,
              f"gelesen {got}")
    rep.check("Teilmaske ergibt kleineren Datensatz",
              spec.datalog_record_size(probe_mask) == 12,
              f"{spec.datalog_record_size(probe_mask)} Byte bei 2 Groessen")

    # ------------------------------------------------------------------
    rep.section("Ungueltige Befehle werden abgelehnt (ATT 0x13)")
    before = await dev.read(spec.DATALOG_CFG)
    # 0x7E is the test-fill command of a special test build, never sent here
    for title, frame in (
            ("unbekannter Befehl 0x07", spec.datalog_command(0x07)),
            ("Bewegung ohne Sensoren (0x05, Sensoren 0)", spec.motion_start_command(0)),
            ("Bewegung mit Rate 0x06", spec.motion_start_command(spec.MOTION_ACC, rate=0x06)),
            ("unbekannter Befehl 0xFF", spec.datalog_command(0xFF)),
            ("Start mit Maske 0x10", spec.datalog_command(spec.DL_START, 0x10, 5)),
            ("Start mit Maske 0xF8", spec.datalog_command(spec.DL_START, 0xF8, 5))):
        code = await dev.write_expect_error(spec.DATALOG_CFG, frame)
        rep.check(title, code == spec.ATT_VALUE_NOT_ALLOWED,
                  f"Antwort: {'angenommen' if code is None else hex(code)}")
    rep.check("Konfiguration nach abgelehnten Befehlen unveraendert",
              await dev.read(spec.DATALOG_CFG) == before,
              f"vorher {before.hex()}, nachher {(await dev.read(spec.DATALOG_CFG)).hex()}")
    code = await dev.write_expect_error(spec.DATALOG_CFG,
                                        bytes([spec.DL_STOP] + [0] * spec.DL_CMD_MAX_LEN))
    rep.check(f"Frame ueber {spec.DL_CMD_MAX_LEN} Byte wird abgelehnt (ATT 0x0D)",
              code == spec.ATT_INVALID_LENGTH,
              f"Antwort: {'angenommen' if code is None else hex(code)}")

    # ------------------------------------------------------------------
    rep.section("Aufzeichnen (Teilmaske, dann alle Groessen ohne Loeschen)")
    mask = spec.DL_ALL
    await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_ERASE))
    await asyncio.sleep(1.5)

    t_partial = max(args.log_seconds / 3, 3 * args.interval)
    t_full = max(args.log_seconds - t_partial, 3 * args.interval)

    await dev.write(spec.DATALOG_CFG,
                    spec.datalog_command(spec.DL_START, PARTIAL_MASK, args.interval))
    await asyncio.sleep(0.4)
    got = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("Aufzeichnung mit Teilmaske laeuft",
              got and got["running"] == 1 and got["mask"] == PARTIAL_MASK, str(got))
    rep.info("getrennt", f"zeichnet {t_partial:.0f}s mit Maske {PARTIAL_MASK:#04x} auf")
    logged_partial = await record_offline(dev, t_partial)

    await dev.write(spec.DATALOG_CFG,
                    spec.datalog_command(spec.DL_START, mask, args.interval))
    await asyncio.sleep(0.4)
    got = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("Maske gewechselt, Aufzeichnung laeuft",
              got and got["running"] == 1 and got["mask"] == mask, str(got))
    rep.info("getrennt", f"zeichnet {t_full:.0f}s mit Maske {mask:#04x} auf")
    logged_full = await record_offline(dev, t_full)

    logged_for = logged_partial + logged_full
    expected = logged_for / args.interval
    rep.info("wieder verbunden",
             f"{logged_for:.1f}s getrennt, erwartet etwa {expected:.0f} Datensaetze")

    # ------------------------------------------------------------------
    rep.section("Abruf nur bei laufender Messung")
    async with dev.stream(spec.DATALOG_DATA) as stream:
        # Subscribed, but no measurement yet (0x01 on cddf0004 missing):
        # the firmware answers a dump request with nothing.
        packets, _ = await collect_dump(dev, stream, mask, 0, idle=3.0, timeout=10.0)
        rep.check("ohne Start der Messung kommt nichts", len(packets) == 0,
                  f"{len(packets)} Pakete trotzdem erhalten")

        # --------------------------------------------------------------
        rep.section("Alle Daten abrufen")
        await dev.restart_run()
        t_run0 = time.monotonic()          # time zero of the time stamps, host side
        packets, last_packet_s = await collect_dump(dev, stream, mask, 0, args.idle)
        records, size, bad = parse_records(packets, mask)

        rep.check("Datensaetze kommen an", len(records) > 0,
                  f"{len(packets)} Pakete, {len(records)} Datensaetze")
        rep.check(f"Paketlaengen sind Vielfache von {size} Byte", not bad,
                  f"abweichend: {bad}")
        # Aufzeichnen beginnt erst, wenn die Verbindung wirklich getrennt ist,
        # und endet schon beim Verbindungsaufbau - Scan und Connect kosten
        # einige Sekunden Aufzeichnungszeit. Deshalb eine einseitige Grenze.
        lower = (max(0.0, logged_partial - RECONNECT_OVERHEAD_S)
                 + max(0.0, logged_full - RECONNECT_OVERHEAD_S)) / args.interval
        rep.check("Anzahl passt zur Aufzeichnungsdauer",
                  lower <= len(records) <= expected + 2,
                  f"{len(records)} Datensaetze, erwartet {lower:.0f}..{expected:.0f} "
                  f"(bis zu {RECONNECT_OVERHEAD_S:.0f}s je Wiederverbinden gehen ab)")
        rep.metric("datalog.records_expected", expected,
                   label="erwartete Datensaetze")
        rep.metric("datalog.records_received", len(records),
                   label="empfangene Datensaetze")
        if expected:
            rep.metric("datalog.completeness", len(records) / expected,
                       label="empfangen / erwartet")

        all_ts = [r["t"] for r in records]
        if records:
            ts = all_ts
            deltas = [b - a for a, b in zip(ts, ts[1:])]
            rep.check("Zeitstempel streng aufsteigend",
                      all(d > 0 for d in deltas),
                      f"{sum(1 for d in deltas if d <= 0)} Rueckspruenge")
            rep.check("Datensaetze passen in den Speicher",
                      len(records) <= spec.DL_CAPACITY_RECORDS,
                      f"{len(records)} von hoechstens {spec.DL_CAPACITY_RECORDS} Datensaetzen")

            # Phase 1 had no CO2 and no humidity: those arrive as NaN, the
            # log must not have been erased by the mask change.
            early = 0
            for r in records:
                if math.isnan(r["co2"]) and math.isnan(r["humidity"]):
                    early += 1
                else:
                    break
            phases = (("Teilmaske", ts[:early]), ("alle Groessen", ts[early:]))

            # Inside a phase the records lie on one raster: every distance is
            # the interval, or a whole multiple if a point was missed.
            inside = [(name, [b - a for a, b in zip(part, part[1:])]) for name, part in phases]
            off_raster = [(name, d) for name, ds in inside for d in ds
                          if d <= 0 or d % args.interval]
            rep.check("Abstaende innerhalb einer Phase sind Vielfache des Intervalls (feste Rasterung)",
                      not off_raster,
                      f"{len(off_raster)} Abstaende nicht auf dem Raster, z. B. {off_raster[:3]}"
                      if off_raster else
                      f"{sum(len(ds) for _, ds in inside)} Abstaende geprueft")
            all_inside = [d for _, ds in inside for d in ds]
            missed = [d for d in all_inside if d > args.interval]
            rep.check(f"Abstand innerhalb einer Phase betraegt {args.interval}s",
                      len(missed) <= max(1, len(all_inside) // 20),
                      f"{len(missed)} von {len(all_inside)} Abstaenden groesser "
                      "(ausgelassene Rasterpunkte)")
            # The start command that changes the mask restarts the raster: the
            # first record of phase 2 is one interval behind that command,
            # which came after the reconnect. Last record of phase 1 and
            # first of phase 2 are therefore at least one interval apart and
            # at most the interval, the reconnect time and one more interval.
            if 0 < early < len(ts):
                jump = ts[early] - ts[early - 1]
                rep.check("Phasenuebergang (Raster neu gestartet)",
                          args.interval <= jump <= 2 * args.interval + RECONNECT_OVERHEAD_S,
                          f"{jump} s zwischen letztem Datensatz der Teilmaske und erstem mit "
                          f"allen Groessen (erlaubt {args.interval}.."
                          f"{2 * args.interval + RECONNECT_OVERHEAD_S:.0f} s)")
            else:
                rep.skip("Phasenuebergang (Raster neu gestartet)",
                         "eine der beiden Phasen ist leer")
            # Seconds relative to the start of the measurement: everything
            # was logged before it.
            rep.check("Zeitstempel sind relativ zum Messstart (alle <= 0)",
                      ts[-1] <= 0 and ts[0] < ts[-1],
                      f"erster {ts[0]} s, letzter {ts[-1]} s")
            rep.check("letzter Datensatz liegt kurz vor dem Messstart",
                      -(args.interval + START_MARGIN_S) <= ts[-1] <= 0,
                      f"letzter Datensatz {ts[-1]} s vor/bei Messstart")

            want_early = max(0.0, logged_partial - RECONNECT_OVERHEAD_S) / args.interval
            rep.check("Maskenwechsel loescht das Log nicht: frueher Teil ohne CO2/Feuchte (NaN)",
                      early >= 0.5 * want_early and early > 0,
                      f"{early} Datensaetze mit NaN am Anfang, erwartet etwa "
                      f"{want_early:.0f}..{logged_partial / args.interval:.0f}")
            later = records[early:]
            full = [r for r in later if all(finite(r[n]) for _, n in spec.DL_FIELDS
                                            if n != "co2")]
            rep.check("spaeterer Teil hat Temperatur, Feuchte und Druck",
                      later and len(full) >= 0.8 * len(later),
                      f"{len(full)} von {len(later)} vollstaendig")

            for bit, name in spec.DL_FIELDS:
                if not mask & bit:
                    continue
                values = [r[name] for r in later if finite(r[name])]
                if not values:
                    rep.check(f"{name} plausibel", False, "keine Werte")
                    continue
                lo, hi = spec.PLAUSIBLE[name]
                inside = sum(1 for v in values if lo <= v <= hi)
                rep.check(f"{name} plausibel",
                          inside >= 0.9 * len(values),
                          f"{inside} von {len(values)} in {lo:g}..{hi:g}, "
                          f"Spanne {min(values):.2f}..{max(values):.2f}")

        rate = len(records) / last_packet_s if last_packet_s else 0
        rep.metric("datalog.dump_records_per_s", rate,
                   label="Abrufgeschwindigkeit")
        rep.info("Abrufdauer", f"{last_packet_s:.2f}s bis zum letzten von {len(packets)} "
                               f"Paketen (der Schreibvorgang selbst kehrt sofort zurueck)")

        # --------------------------------------------------------------
        if args.max_age:
            rep.section(f"Nur die letzten {args.max_age} Minuten abrufen")
            t_ask = time.monotonic()
            packets, _ = await collect_dump(dev, stream, mask, args.max_age, args.idle)
            subset, _, _ = parse_records(packets, mask)
            sub_ts = [r["t"] for r in subset]
            rep.check("Altersfilter liefert weniger Datensaetze",
                      0 < len(subset) <= len(records),
                      f"{len(subset)} von {len(records)}")
            # The firmware keeps records newer than (now - age) on its logger
            # clock; "now" in seconds since the measurement start is the time
            # that passed on our side since 0x01 was written.
            cutoff = (t_ask - t_run0) - args.max_age * 60
            lo = sum(1 for t in all_ts if t >= cutoff + AGE_TOL_S)
            hi = sum(1 for t in all_ts if t >= cutoff - AGE_TOL_S)
            rep.check("Anzahl passt zum Altersfilter",
                      lo <= len(subset) <= hi,
                      f"{len(subset)} Datensaetze, erwartet {lo}..{hi} "
                      f"(Zeitstempel ab {cutoff:.0f} s +/-{AGE_TOL_S:.0f} s)")
            rep.check("Altersfilter liefert die neuesten Datensaetze",
                      bool(subset) and sub_ts == all_ts[-len(subset):],
                      "die Antwort ist das Ende des vollstaendigen Abrufs"
                      if subset and sub_ts == all_ts[-len(subset):]
                      else f"erster {sub_ts[0] if sub_ts else None}, "
                           f"Ende des Abrufs ab {all_ts[-len(subset):][0] if subset else None}")

        await dev.clear_run()

    # ------------------------------------------------------------------
    rep.section("Aufraeumen")
    if not args.restore:
        rep.skip("urspruengliche Konfiguration", "per --no-restore abgewaehlt")
        return
    if original["mask"] and original["interval_s"]:
        await dev.write(spec.DATALOG_CFG, spec.datalog_command(
            spec.DL_START, original["mask"], original["interval_s"]))
        if not original["running"]:
            await asyncio.sleep(0.3)
            await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_STOP))
    else:
        await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_STOP))
    await asyncio.sleep(0.4)
    restored = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("urspruengliche Konfiguration wiederhergestellt",
              restored and restored["mask"] == original["mask"]
              and restored["interval_s"] == original["interval_s"]
              and restored["running"] == original["running"],
              f"{restored} vs urspruenglich {original}")


if __name__ == "__main__":
    sys.exit(standalone(run, "datalog", extra))
