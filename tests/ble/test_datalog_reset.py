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

What is compared: the raw log records (without time stamps, which are relative
to the start of the measurement and therefore differ between connections), the
spacing of the time stamps and the datalog settings. Records added after the
reset come after the old ones and are ignored.
"""
import asyncio
import json
import os
import struct
import sys

from minitest import spec, store
from minitest.runner import standalone
from test_datalog import collect_dump, parse_state, record_offline

DEFAULT_STATE = os.path.join(os.path.dirname(store.DEFAULT_PATH), "datalog_reset_state.json")
REBOOT_WAIT_S = 5.0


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


def reset_unavailable(dev):
    """Why a reset over BLE is not possible, or None."""
    if not dev.has_service(spec.SMP_SERVICE):
        return ("kein SMP-Service: Build ohne Bootloader. Zweiphasig testen: "
                "--phase before, Strom trennen, --phase after")
    try:
        import smpclient                                   # noqa: F401
    except ImportError:
        return "Python-Paket smpclient fehlt (pip install smpclient)"
    return None


async def smp_reset(address, timeout=30.0):
    from smpclient import SMPClient
    from smpclient.generics import error
    from smpclient.requests.os_management import ResetWrite
    from smpclient.transport.ble import SMPBLETransport

    async with SMPClient(SMPBLETransport(), address, timeout) as client:
        response = await client.request(ResetWrite(), timeout)
        if error(response):
            raise RuntimeError(f"SMP-Reset fehlgeschlagen: {response}")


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

    # time stamps differ (relative to the new measurement start), values do not
    n = min(len(before), len(after))
    same = sum(1 for a, b in zip(before[:n], after[:n]) if a[4:] == b[4:])
    rep.check("die alten Datensaetze stehen unveraendert am Anfang", same == len(before),
              f"{same} von {len(before)} gleich (ohne Zeitstempel)")
    dt_before = [b - a for a, b in zip(times(before), times(before)[1:])]
    dt_after = [b - a for a, b in zip(times(after[:n]), times(after[:n])[1:])]
    rep.check("Zeitabstaende der alten Datensaetze unveraendert", dt_before[:n - 1] == dt_after,
              f"{sum(1 for a, b in zip(dt_before, dt_after) if a != b)} abweichend")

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
            rep.skip("Log ueberlebt einen Reset", reason)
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
