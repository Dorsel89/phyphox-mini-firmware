#!/usr/bin/env python3
"""The datalog survives a reset of the phyphox:mini (v2).

v1 deleted the log at every start; v2 keeps it in a ring buffer in the
external flash (app/src/datalog/datalog.c: ring_scan after a reset) and
restores its settings (mask, interval, running) from the settings partition.

There is exactly one way to reset a board over BLE: the SMP service
(MCUmgr "os reset"), which only exists in a build with bootloader (--sysbuild).
Without it the test can only be run in two phases with a power cycle in
between:

    python test_datalog_reset.py --board A19                  # --phase auto
    python test_datalog_reset.py --board A19 --phase before   # then remove and
    python test_datalog_reset.py --board A19 --phase after    # reinsert the battery

--phase auto resets through SMP (needs the smpclient package, the same one the
ble_ota_flasher uses) and skips with a message if that is not possible. It
does nothing to the board in that case.

What is compared: the raw log records (values only, without time stamps, which
are relative to the start of the measurement and therefore differ between
connections), the spacing of the time stamps and the datalog settings. Records
added after the reset come after the old ones.

Record format 2 keeps no time in the records. The old records come back at the
same distances because their segment headers hold the logger clock, and the
logger clock of the new session continues where the log left off: its first
record lies two intervals behind the last record before the reset (one
interval for the continuation, one for the raster of the new session) plus the
uptime that had passed when the logger started, a second or so. This test
sends no wall-clock time, so the old records are placed on the logger clock
and not by real time.
"""
import asyncio
import json
import os
import struct
import sys

from minitest import spec, store
from minitest.ble import reset_unavailable, smp_reset      # noqa: F401 - shared helpers
from minitest.runner import standalone
from test_datalog import collect_dump, parse_state, record_offline

DEFAULT_STATE = os.path.join(os.path.dirname(store.DEFAULT_PATH), "datalog_reset_state.json")
REBOOT_WAIT_S = 5.0
# Uptime that may have passed when the logger starts after a reset (the first
# record is due one interval after that). Measured: below one second.
BOOT_SLACK_S = 3


def extra(p):
    p.add_argument("--phase", choices=["auto", "before", "after"], default="auto",
                   help="auto: Reset ueber SMP; before/after: zweiphasig mit Stromunterbrechung")
    p.add_argument("--interval", type=int, default=1,
                   help="Aufzeichnungsintervall in Sekunden")
    p.add_argument("--log-seconds", type=float, default=20.0,
                   help="wie lange vor dem Reset ohne Verbindung aufgezeichnet wird")
    p.add_argument("--idle", type=float, default=3.0,
                   help="Ruhezeit, nach der ein Dump als beendet gilt")
    p.add_argument("--state", default=DEFAULT_STATE,
                   help="Zwischenstand fuer --phase before/after")
    p.add_argument("--no-restore", dest="restore", action="store_false",
                   help="die urspruengliche Datalog-Konfiguration nicht zuruecksetzen")


def raw_records(packets, mask):
    """The records as raw bytes, so NaN values compare equal."""
    size = spec.datalog_record_size(mask)
    return [bytes(p[off:off + size]) for _, p in packets
            for off in range(0, len(p) - size + 1, size)]


def times(records):
    return [struct.unpack_from("<i", r, 0)[0] for r in records]


async def read_log(dev, mask, idle):
    async with dev.stream(spec.DATALOG_DATA) as stream:
        await dev.restart_run()
        packets, _ = await collect_dump(dev, stream, mask, 0, idle)
        await dev.clear_run()
    return raw_records(packets, mask)


async def phase_before(dev, rep, args):
    rep.section("Vor dem Reset: aufzeichnen und abrufen")
    original = parse_state(await dev.read(spec.DATALOG_CFG))
    if not rep.check("Konfiguration lesbar", original is not None, str(original)):
        return None
    mask = spec.DL_ALL
    await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_ERASE))
    await asyncio.sleep(1.5)
    await dev.write(spec.DATALOG_CFG,
                    spec.datalog_command(spec.DL_START, mask, args.interval))
    await asyncio.sleep(0.4)
    await record_offline(dev, args.log_seconds)
    records = await read_log(dev, mask, args.idle)
    state = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("Datensaetze vor dem Reset vorhanden", len(records) >= 3,
              f"{len(records)} Datensaetze")
    rep.check("Aufzeichnung laeuft", state and state["running"] == 1, str(state))
    if len(records) < 3:
        return None
    return {"board": dev.name, "original": original, "state": state,
            "records": [r.hex() for r in records]}


async def phase_after(dev, rep, args, saved):
    rep.section("Nach dem Reset: Einstellungen und Log noch da")
    before = [bytes.fromhex(h) for h in saved["records"]]
    want = saved["state"]
    rep.check("gleiches Board wie vor dem Reset", saved["board"] == dev.name,
              f"vorher {saved['board']!r}, jetzt {dev.name!r}")

    state = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("Datalog-Einstellungen uebernommen (Maske, Intervall, laeuft)",
              state and all(state[k] == want[k] for k in ("mask", "interval_s", "running")),
              f"jetzt {state}, vor dem Reset {want}")

    after = await read_log(dev, want["mask"], args.idle)
    rep.check("Datensaetze nach dem Reset abrufbar", len(after) > 0, f"{len(after)} Datensaetze")
    rep.metric("datalog_reset.records_before", len(before), label="Datensaetze vor dem Reset")
    rep.metric("datalog_reset.records_after", len(after), label="Datensaetze nach dem Reset")
    rep.check("kein Datensatz ging verloren", len(after) >= len(before),
              f"{len(after)} nach, {len(before)} vor dem Reset")

    # time stamps differ (relative to the new measurement start), values do not;
    # the distances between the old records do not change either
    n = min(len(before), len(after))
    same = sum(1 for a, b in zip(before[:n], after[:n]) if a[4:] == b[4:])
    rep.check("die alten Datensaetze stehen unveraendert am Anfang", same == len(before),
              f"{same} von {len(before)} gleich (ohne Zeitstempel)")
    dt_before = [b - a for a, b in zip(times(before), times(before)[1:])]
    dt_after = [b - a for a, b in zip(times(after[:n]), times(after[:n])[1:])]
    rep.check("Zeitabstaende der alten Datensaetze unveraendert", dt_before[:n - 1] == dt_after,
              f"{sum(1 for a, b in zip(dt_before, dt_after) if a != b)} abweichend")

    # The logger clock continues after the last stored record: one interval for
    # the continuation, one more until the first record of the new raster, plus
    # the uptime at which the logger started.
    #
    # The first new record is not always the first one after the reset: logging
    # pauses while a phone is connected, and between the readout before the
    # reset and the reset itself the fob may log again. Those records follow a
    # jump as long as the connection lasted (seen: 10 and 11 s). The reset is
    # the last jump in the log - after it nothing interrupts the logging until
    # this readout.
    iv = want["interval_s"]
    t_new = times(after)[len(before) - 1:] if before else []
    jumps = [b - a for a, b in zip(t_new, t_new[1:]) if b - a != iv]
    if iv and jumps:
        jump = jumps[-1]
        earlier = (f"; davor {len(jumps) - 1} Sprung/Spruenge von {jumps[:-1]} s (Pause, "
                   f"waehrend die Verbindung zum Auslesen bestand)" if len(jumps) > 1 else "")
        rep.check("Uhr des Loggers laeuft nach dem Reset nahtlos weiter",
                  2 * iv <= jump <= 2 * iv + BOOT_SLACK_S and len(jumps) <= 2,
                  f"{jump} s zwischen dem letzten Datensatz vor und dem ersten nach dem Reset "
                  f"(erwartet {2 * iv}..{2 * iv + BOOT_SLACK_S} s){earlier}")
        rep.metric("datalog_reset.clock_jump_s", jump, unit="s",
                   label="Sprung der Logger-Uhr beim Reset")
    else:
        rep.skip("Uhr des Loggers laeuft nach dem Reset nahtlos weiter",
                 "nach dem Reset wurde noch kein neuer Datensatz aufgezeichnet")

    rep.section("Aufraeumen")
    if not args.restore:
        rep.skip("urspruengliche Konfiguration", "per --no-restore abgewaehlt")
        return
    orig = saved["original"]
    if orig["mask"] and orig["interval_s"]:
        await dev.write(spec.DATALOG_CFG, spec.datalog_command(
            spec.DL_START, orig["mask"], orig["interval_s"]))
        if not orig["running"]:
            await asyncio.sleep(0.3)
            await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_STOP))
    else:
        await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_STOP))
    await asyncio.sleep(0.4)
    restored = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("urspruengliche Konfiguration wiederhergestellt",
              restored and restored["mask"] == orig["mask"]
              and restored["interval_s"] == orig["interval_s"]
              and restored["running"] == orig["running"],
              f"{restored} vs urspruenglich {orig}")


async def run(dev, rep, args):
    if args.phase == "after":
        if not os.path.exists(args.state):
            rep.check("Zwischenstand vorhanden", False,
                      f"{args.state} fehlt - zuerst --phase before ausfuehren")
            return
        with open(args.state, encoding="utf-8") as f:
            await phase_after(dev, rep, args, json.load(f))
        return

    if args.phase == "auto":
        rep.section("Reset ueber BLE")
        reason = reset_unavailable(dev)
        if reason:
            rep.skip("Log ueberlebt einen Reset",
                     reason + " - zweiphasig testen: --phase before, Strom trennen, "
                              "--phase after")
            return

    saved = await phase_before(dev, rep, args)
    if saved is None:
        return

    if args.phase == "before":
        os.makedirs(os.path.dirname(args.state), exist_ok=True)
        with open(args.state, "w", encoding="utf-8") as f:
            json.dump(saved, f)
        rep.info("Jetzt Strom trennen",
                 f"Batterie entnehmen und wieder einsetzen, dann --phase after "
                 f"(Zwischenstand: {args.state}, {len(saved['records'])} Datensaetze)")
        return

    rep.section("Reset per SMP")
    await dev.disconnect()
    await smp_reset(dev.address)
    rep.info("Reset gesendet", f"warte {REBOOT_WAIT_S:.0f} s auf den Neustart")
    await asyncio.sleep(REBOOT_WAIT_S)
    await dev.reconnect()
    await phase_after(dev, rep, args, saved)


if __name__ == "__main__":
    sys.exit(standalone(run, "datalog-reset", extra))
