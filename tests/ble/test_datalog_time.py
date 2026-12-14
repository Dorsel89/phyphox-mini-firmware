#!/usr/bin/env python3
"""Datalog and wall-clock time of a phyphox:mini (firmware v2, record format 2).

The records in the flash carry no time. The logger clock runs with the uptime
and carries on across resets; phyphox sends the wall-clock time with its run
control event (17 bytes on cddf0004), and the first one of a session (= since
the last reset) dates all records of that session, also those taken before it
arrived. A readout places the sessions at their real distance if the reading
client knows the time, else one after the other without a gap
(app/src/datalog/datalog.c, file comment).

This test builds the phyphox event with a fake clock, so it can pretend that
an hour (--gap) passed between two sessions without waiting for it:

  session A  erase, log at --interval, some records, then the time arrives
             (fake clock), more records. A second, wrong time in the same
             session must be ignored.
  reset
  session B  logs, never gets a time (the phone is only there for the reset)
  reset
  session C  logs, then a time --gap seconds ahead of the real one arrives and
             everything is read out
  reset
  session D  logs, then the readout is started with the 1-byte event only (no
             time): everything must follow without a gap

Checked: C exact before the measurement start; B directly before C; A (the
records from before the time arrived and those after it) --gap seconds before
where it really was; a readout with a maximum age of one minute holds B and C
but not A; without a time in the reading session no gaps between sessions.

Resets: through SMP over BLE (a build with bootloader and the smpclient package,
as in test_datalog_reset.py), or with --reset cmd --reset-cmd "<command>" (a
shell command that resets the board, e.g. over a debug probe), or --reset
manual (the test asks you to cut and restore the power). Without any of those
the test skips itself before touching the board.

The log content is replaced by this test (it erases at the start and then
holds sessions A to D). The original datalog configuration (mask, interval,
running) is restored at the end, as in test_datalog.py. The run takes four
resets and several reconnects, 4 to 8 minutes depending on how fast Windows
finds the board.

    python test_datalog_time.py --board A50
"""
import asyncio
import math
import subprocess
import sys
import time

from minitest import spec
from minitest.ble import reset_unavailable, smp_reset
from minitest.runner import standalone
from test_datalog import collect_dump, parse_records, parse_state

# The fake clock starts here (2026-11-11T12:00:00Z); the firmware only needs a
# time between 2020 and 2100, and only differences matter.
FAKE_UTC_START_S = 1794398400
# The second, wrong time of session A (28 hours ahead). Must be ignored.
LATE_TIME_S = 100000

# Quantisation (whole seconds at several places in the firmware), BLE latency
# of the write that carries the time, our own timing marks: records are placed
# with this much room.
TOL_S = 5.0
# Uptime of the logger when it starts after a reset, per session boundary.
BOOT_SLACK_S = 3
# Time from the end of the reset call until the logger runs (reboot, init).
BOOT_MAX_S = 8.0
# Time from the return of disconnect() until the fob sees the end of the
# connection and logs again. Windows keeps the link and ends it later; measured
# four times with the RTT log of a debug build (2026-11-12): 3.10 to 3.13 s.
LINK_END_S = 3.5


# ---------------------------------------------------------------------------
# fake clock
# ---------------------------------------------------------------------------
class FakeClock:
    """Wall-clock time that runs with the host clock but starts somewhere else.
    utc_ms(at, extra_s): the time at host time `at`, `extra_s` seconds ahead."""

    def __init__(self, start_utc_s=FAKE_UTC_START_S):
        self.start_utc_s = start_utc_s
        self.t_ref = time.time()

    def utc_ms(self, at=None, extra_s=0.0):
        at = time.time() if at is None else at
        return int((self.start_utc_s + extra_s + at - self.t_ref) * 1000)


# ---------------------------------------------------------------------------
# analysis of a readout (pure functions, no device)
# ---------------------------------------------------------------------------
def groups_of(ts, interval):
    """Split time stamps into runs whose neighbours are exactly one interval
    apart. A logging phase is one run; every other distance (a pause while the
    phone was connected, the start of a new session) starts a new one."""
    if not ts:
        return []
    groups = [[ts[0]]]
    for a, b in zip(ts, ts[1:]):
        if b - a == interval:
            groups[-1].append(b)
        else:
            groups.append([b])
    return groups


def jumps_of(groups):
    """Distance between the last record of each group and the first of the next."""
    return [b[0] - a[-1] for a, b in zip(groups, groups[1:])]


def count_window(start, end, interval, margin):
    """How many records a stretch of logging can hold when it began somewhere in
    `start` (lo, hi) and ended somewhere in `end` (lo, hi), host seconds."""
    most = math.floor((end[1] - start[0]) / interval) + 1
    least = max(0, math.ceil((end[0] - start[1] - margin) / interval) - 1)
    return least, most


def same_values(a, b, names):
    """Two decoded records have the same values (NaN equals NaN)."""
    for n in names:
        x, y = a[n], b[n]
        if not ((math.isnan(x) and math.isnan(y)) or x == y):
            return False
    return True


def evaluate_c(rep, ts, interval, gap, mk):
    """Checks on the readout of session C (the reading client knows the time).

    ts: time stamps in seconds relative to the measurement start in C.
    mk: timing marks in host seconds relative to that start (negative = before).
    Returns the groups, or None if the sessions could not be told apart.
    """
    groups = groups_of(ts, interval)
    jumps = jumps_of(groups)
    sizes = [len(g) for g in groups]
    ok = len(groups) == 4 and jumps[1] == max(jumps) and jumps[1] >= gap / 2
    rep.check("Sitzungen lassen sich trennen (A vor/nach der Zeit, B, C)", ok,
              f"{len(groups)} Gruppen {sizes[:8]}, Spruenge {jumps[:8]} s; erwartet 4 Gruppen "
              f"und der mittlere Sprung ist der groesste (mindestens {gap / 2:.0f} s)"
              if not ok else
              f"Gruppen {sizes}, Spruenge {jumps} s (A-Pause, A nach B, B nach C)")
    if not ok:
        rep.skip("Lage der Sitzungen", "Gruppen nicht zuzuordnen, siehe oben")
        return None
    a1, a2, b, c = groups
    # host time of a record of session A: the dump puts it gap seconds before
    # where it really was
    a1h = [t + gap for t in a1]
    a2h = [t + gap for t in a2]

    # --- counts against the marks ---------------------------------------
    # Both parts of A begin with a disconnect() here: the fob logs again
    # LINK_END_S later at most, and its first record comes up to two intervals
    # after that (seen: 4.3 and 4.9 s after disconnect() at 1 s interval).
    after_disc = LINK_END_S + interval
    spans = [
        ("A vor der Zeit", len(a1), count_window((mk["A_start"], mk["A_disc1"]),
                                                 (mk["A_conn1_lo"], mk["A_conn1_hi"]),
                                                 interval, after_disc)),
        ("A nach der Zeit", len(a2), count_window((mk["A_disc2_lo"], mk["A_disc2_hi"]),
                                                  (mk["RB_lo"], mk["RB_hi"]), interval,
                                                  after_disc)),
        ("B", len(b), count_window((mk["RB_lo"], mk["RB_hi"]), (mk["RC_lo"], mk["RC_hi"]),
                                   interval, BOOT_MAX_S)),
        ("C", len(c), count_window((mk["RC_lo"], mk["RC_hi"]),
                                   (mk["C_conn_lo"], mk["C_conn_hi"]), interval, BOOT_MAX_S)),
    ]
    rep.check("Anzahl je Sitzung passt zu den Zeitmarken",
              all(lo <= n <= hi and n >= 1 for _, n, (lo, hi) in spans),
              "; ".join(f"{name}: {n} (erlaubt {lo}..{hi})" for name, n, (lo, hi) in spans))

    # --- C: exact, just before the start ---------------------------------
    rep.check("C: Datensaetze liegen kurz vor dem Messstart",
              c[-1] <= 0 and c[-1] >= mk["C_conn_lo"] - interval - TOL_S
              and c[0] >= mk["RC_lo"] - TOL_S,
              f"C von {c[0]} bis {c[-1]} s; letzter erwartet zwischen "
              f"{mk['C_conn_lo'] - interval - TOL_S:.0f} und 0 s, erster nicht vor "
              f"{mk['RC_lo'] - TOL_S:.0f} s")

    # --- B: directly before C --------------------------------------------
    jbc = jumps[2]
    rep.check("B liegt direkt vor C (Uhr laeuft ueber den Reset weiter)",
              2 * interval <= jbc <= 2 * interval + BOOT_SLACK_S,
              f"{jbc} s zwischen letztem Datensatz von B und erstem von C "
              f"(erwartet {2 * interval}..{2 * interval + BOOT_SLACK_S} s: zwei Intervalle "
              f"plus Betriebszeit beim Start)")
    rep.metric("datalog_time.b_to_c_jump_s", jbc, unit="s",
               label="Abstand B zu C (Sprung der Logger-Uhr)")

    # --- A: gap seconds before where it really was -----------------------
    lo1, hi1 = mk["A_start"] - TOL_S, mk["A_conn1_hi"] + TOL_S
    rep.check(f"A vor Ankunft der Zeit liegt {gap} s vor der wirklichen Lage (rueckwirkend)",
              all(lo1 <= x <= hi1 for x in a1h)
              and a1h[0] <= mk["A_disc1"] + interval + TOL_S
              and a1h[-1] >= mk["A_conn1_lo"] - interval - TOL_S,
              f"{len(a1)} Datensaetze, um {gap} s verschoben von {a1h[0]:+.1f} bis {a1h[-1]:+.1f} s; "
              f"erwartet {lo1:+.1f}..{hi1:+.1f} s, der letzte nicht vor "
              f"{mk['A_conn1_lo'] - interval - TOL_S:+.1f} s (Verbindungsaufbau)")
    lo2, hi2 = mk["A_sync"] - TOL_S, mk["RB_hi"] + TOL_S
    rep.check(f"A nach Ankunft der Zeit liegt {gap} s vor der wirklichen Lage",
              all(lo2 <= x <= hi2 for x in a2h)
              and a2h[0] <= mk["A_disc2_hi"] + interval + TOL_S
              and a2h[-1] >= mk["RB_lo"] - interval - TOL_S,
              f"{len(a2)} Datensaetze, um {gap} s verschoben von {a2h[0]:+.1f} bis {a2h[-1]:+.1f} s; "
              f"erwartet {lo2:+.1f}..{hi2:+.1f} s, erster hoechstens "
              f"{mk['A_disc2_hi'] + interval + TOL_S:+.1f} s (nach dem Trennen), letzter nicht vor "
              f"{mk['RB_lo'] - interval - TOL_S:+.1f} s")
    rep.metric("datalog_time.a_after_first_delay_s", a2h[0] - mk["A_disc2_hi"], unit="s",
               label="A: erster Datensatz nach dem Trennen, Verzug")
    # The pause in the log is the time the phone was connected, rounded up to the
    # raster: at least from the end of connect() to the start of disconnect(),
    # at most from before connect() to after disconnect() plus the two raster
    # points around it. The fob sees the end of the connection later than
    # disconnect() returns here: Windows keeps the link and ends it about 3.1 s
    # later (measured four times with the RTT log of a debug build, 2026-11-12:
    # 3.10 to 3.13 s, reason 0x13 "remote user terminated", so no supervision
    # timeout). Hence TOL_S on top.
    pause = jumps[0]
    p_lo = mk["A_disc2_lo"] - mk["A_conn1_hi"] - 1
    p_hi = mk["A_disc2_hi"] - mk["A_conn1_lo"] + 2 * interval + TOL_S
    rep.check("Pause in A (Telefon verbunden) passt zur Verbindungsdauer",
              pause % interval == 0 and p_lo <= pause <= p_hi,
              f"{pause} s Pause im Log, erwartet {p_lo:.1f}..{p_hi:.1f} s")
    rep.info("Sprung von A nach B", f"{jumps[1]} s (Luecke {gap} s plus alles, was die "
                                    f"Logger-Uhr nicht zaehlt: Resets, Verbindungen)")
    return groups


def evaluate_age(rep, all_ts, sub_ts, interval, gap, cutoff, max_age, tol=3.0):
    """Checks on the readout with a maximum age: B and C but not A.
    cutoff: oldest time stamp that should be included, relative to the start."""
    lo = sum(1 for t in all_ts if t >= cutoff + tol)
    hi = sum(1 for t in all_ts if t >= cutoff - tol)
    rep.check(f"Altersfilter {max_age} min: kein Datensatz aus A",
              bool(sub_ts) and all(t >= -gap / 2 for t in sub_ts),
              f"{len(sub_ts)} Datensaetze, aeltester {min(sub_ts) if sub_ts else None} s")
    rep.check(f"Altersfilter {max_age} min: Anzahl passt zu den Zeitstempeln",
              lo <= len(sub_ts) <= hi,
              f"{len(sub_ts)} von {len(all_ts)} Datensaetzen, erwartet {lo}..{hi} "
              f"(Zeitstempel ab {cutoff:.0f} s +/-{tol:.0f} s)")
    ok = bool(sub_ts) and sub_ts == all_ts[-len(sub_ts):]
    rep.check(f"Altersfilter {max_age} min: neueste Datensaetze (Ende des vollstaendigen Abrufs)",
              ok, "" if ok else "die Antwort ist nicht das Ende des vollstaendigen Abrufs")


def evaluate_d(rep, ts_d, groups_c, jump_pause_c, interval, recs_c, recs_d, names):
    """Checks on the readout of session D: the reading client sent no time, so
    every session follows the one before without a gap."""
    groups = groups_of(ts_d, interval)
    jumps = jumps_of(groups)
    sizes = [len(g) for g in groups]
    # After the readout in C the phone disconnects and the SMP reset connects
    # again some seconds later; C logs in between. If that took a full
    # interval, C has a second run of records behind a pause: six groups
    # instead of five.
    ok = len(groups) in (5, 6)
    rep.check("ohne Zeit: Gruppen A vor/nach der Zeit, B, C (ggf. C nach dem Abruf), D", ok,
              f"{len(groups)} Gruppen {sizes[:8]}, Spruenge {jumps[:8]} s; erwartet 5 oder 6")
    if not ok:
        rep.skip("ohne Zeit: Sitzungen ohne Luecke", "Gruppen nicht zuzuordnen, siehe oben")
        return
    # A to B, B to C, and the last one (to D); the pause inside C is not a session boundary
    between = [jumps[1], jumps[2], jumps[-1]]
    rep.check("ohne Zeit: Sitzungen folgen ohne Luecke aufeinander",
              all(2 * interval <= j <= 2 * interval + BOOT_SLACK_S for j in between),
              f"Spruenge A nach B, B nach C, C nach D: {between} s "
              f"(erwartet je {2 * interval}..{2 * interval + BOOT_SLACK_S} s)")
    rep.metric("datalog_time.gapless_jump_s", sum(between) / len(between), unit="s",
               label="Sprung zwischen Sitzungen ohne Zeit (Mittel)")
    if len(groups) == 6:
        rep.check("ohne Zeit: Pause in C (Telefon verbunden) ist ein Vielfaches des Intervalls",
                  jumps[3] % interval == 0 and jumps[3] > 0, f"{jumps[3]} s")
    rep.check("ohne Zeit: Pause in A unveraendert gegenueber dem Abruf mit Zeit",
              jumps[0] == jump_pause_c,
              f"{jumps[0]} s, mit Zeit {jump_pause_c} s")
    rep.check("ohne Zeit: Gruppen A bis C gleich gross wie beim Abruf mit Zeit",
              sizes[:4] == [len(g) for g in groups_c],
              f"{sizes[:4]} gegenueber {[len(g) for g in groups_c]}")
    n = len(recs_c)
    rep.check("alle frueheren Datensaetze unveraendert, dazu die von D",
              len(recs_d) > n and all(same_values(a, b, names)
                                      for a, b in zip(recs_c, recs_d)),
              f"{len(recs_d)} Datensaetze statt {n}; Werte der ersten {n} "
              f"{'gleich' if all(same_values(a, b, names) for a, b in zip(recs_c, recs_d)) else 'veraendert'}")
    rep.check("D liegt kurz vor dem Messstart",
              -(interval + 30.0) <= groups[-1][-1] <= 0,
              f"letzter Datensatz {groups[-1][-1]} s")


# ---------------------------------------------------------------------------
# on the device
# ---------------------------------------------------------------------------
def extra(p):
    p.add_argument("--interval", type=int, default=1,
                   help="Aufzeichnungsintervall in Sekunden")
    p.add_argument("--a-seconds", type=float, default=8.0,
                   help="Aufzeichnung in Sitzung A vor und nach der Zeit (je)")
    p.add_argument("--b-seconds", type=float, default=10.0,
                   help="Aufzeichnung in Sitzung B (ohne Telefon)")
    p.add_argument("--c-seconds", type=float, default=6.0,
                   help="Aufzeichnung in Sitzung C vor dem Abruf")
    p.add_argument("--d-seconds", type=float, default=6.0,
                   help="Aufzeichnung in Sitzung D vor dem Abruf")
    p.add_argument("--gap", type=int, default=3600,
                   help="so viele Sekunden spaeter ist die Zeit, die C meldet")
    p.add_argument("--max-age", type=int, default=1,
                   help="Minuten fuer den gefilterten Abruf (0 = aus)")
    p.add_argument("--idle", type=float, default=3.0,
                   help="Ruhezeit, nach der ein Abruf als beendet gilt")
    p.add_argument("--reset", choices=["auto", "smp", "cmd", "manual"], default="auto",
                   help="auto/smp: Reset ueber BLE (SMP); cmd: Befehl aus --reset-cmd; "
                        "manual: Strom selbst trennen")
    p.add_argument("--reset-cmd",
                   help="Shell-Befehl, der das Board zuruecksetzt (fuer --reset cmd)")
    p.add_argument("--reboot-wait", type=float, default=5.0,
                   help="Wartezeit nach einem Reset bis zum Wiederverbinden")
    p.add_argument("--no-restore", dest="restore", action="store_false",
                   help="die urspruengliche Datalog-Konfiguration nicht zuruecksetzen")


def reset_mode(dev, args):
    """(mode, reason): how to reset, or why that is not possible."""
    if args.reset == "cmd":
        return ("cmd", None) if args.reset_cmd else (None, "--reset cmd braucht --reset-cmd")
    if args.reset == "manual":
        return "manual", None
    reason = reset_unavailable(dev)
    if reason:
        return None, (reason + " - alternativ --reset cmd --reset-cmd \"<Befehl>\" "
                               "oder --reset manual")
    return "smp", None


async def do_reset(dev, args, mode, label):
    """Reset the board. Returns (before, after): host times around the call; the
    board stops logging somewhere in between (the SMP call connects first)."""
    await dev.disconnect()
    loop = asyncio.get_running_loop()
    lo = time.time()
    if mode == "smp":
        await smp_reset(dev.address)
    elif mode == "cmd":
        await loop.run_in_executor(None, lambda: subprocess.run(
            args.reset_cmd, shell=True, check=True, capture_output=True))
    else:
        print(f"\n>>> Reset {label}: Strom des Boards trennen und wieder anlegen, "
              f"dann Enter", file=sys.stderr, flush=True)
        await loop.run_in_executor(None, sys.stdin.readline)
    return lo, time.time()


async def read_everything(dev, rep, args, mask, start_event, age_after=None):
    """Connected: start the measurement with `start_event` (bytes), read the whole
    log and, if age_after is not None, the part of the last minutes.
    Returns (records, t_start, aged): t_start is the host time at which the start
    event was written, aged is (records, seconds from t_start to the request)
    or None."""
    async with dev.stream(spec.DATALOG_DATA) as stream:
        t_start = time.time()
        await dev.write(spec.RUN_CONTROL, start_event(t_start))
        packets, _ = await collect_dump(dev, stream, mask, 0, args.idle)
        records, size, bad = parse_records(packets, mask)
        aged = None
        if age_after:
            t_ask = time.time()
            sub_packets, _ = await collect_dump(dev, stream, mask, age_after, args.idle)
            aged = (parse_records(sub_packets, mask)[0], t_ask - t_start)
        await dev.clear_run()
    rep.check(f"Paketlaengen sind Vielfache von {size} Byte", not bad, f"abweichend: {bad}")
    return records, t_start, aged


async def restore_config(dev, rep, original, args):
    rep.section("Aufraeumen")
    if not args.restore:
        rep.skip("urspruengliche Konfiguration", "per --no-restore abgewaehlt")
        return
    if not dev.client or not dev.client.is_connected:
        await dev.reconnect()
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


async def sessions(dev, rep, args, mode, mask):
    iv = args.interval
    clock = FakeClock()
    m = {}                       # timing marks, host time.time()

    # --- session A -------------------------------------------------------
    rep.section("Sitzung A: Zeit trifft mitten in der Aufzeichnung ein")
    m["RA_lo"], m["RA_hi"] = await do_reset(dev, args, mode, "A")
    rep.info("Reset A", f"{m['RA_hi'] - m['RA_lo']:.1f} s; warte {args.reboot_wait:.0f} s")
    await asyncio.sleep(args.reboot_wait)
    await dev.reconnect()
    await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_ERASE))
    await asyncio.sleep(1.5)
    m["A_start"] = time.time()
    await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_START, mask, iv))
    await asyncio.sleep(0.4)
    got = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("Aufzeichnung laeuft", got and got["running"] == 1 and got["mask"] == mask
              and got["interval_s"] == iv, str(got))
    await dev.disconnect()
    m["A_disc1"] = time.time()
    rep.info("A", f"zeichnet {args.a_seconds:.0f} s auf, dann kommt die Zeit")
    await asyncio.sleep(args.a_seconds)
    m["A_conn1_lo"] = time.time()
    await dev.reconnect()
    m["A_conn1_hi"] = time.time()
    m["A_sync"] = time.time()
    await dev.write(spec.RUN_CONTROL, spec.phyphox_event(
        spec.RUN_START, clock.utc_ms(m["A_sync"])))
    await asyncio.sleep(0.3)
    # a later time in the same session must not move anything
    await dev.write(spec.RUN_CONTROL, spec.phyphox_event(
        spec.RUN_CLEAR, clock.utc_ms(extra_s=LATE_TIME_S)))
    m["A_disc2_lo"] = time.time()
    await dev.disconnect()
    m["A_disc2_hi"] = time.time()
    rep.info("A", f"Zeit gesendet, zeichnet weitere {args.a_seconds:.0f} s auf")
    await asyncio.sleep(args.a_seconds)

    # --- session B -------------------------------------------------------
    rep.section("Sitzung B: ohne Zeit")
    m["RB_lo"], m["RB_hi"] = await do_reset(dev, args, mode, "B")
    rep.info("Reset B", f"{m['RB_hi'] - m['RB_lo']:.1f} s; zeichnet {args.b_seconds:.0f} s auf, "
                        "ohne dass ein Telefon eine Zeit meldet")
    await asyncio.sleep(args.b_seconds)

    # --- session C -------------------------------------------------------
    rep.section(f"Sitzung C: Zeit {args.gap} s voraus, alles abrufen")
    m["RC_lo"], m["RC_hi"] = await do_reset(dev, args, mode, "C")
    rep.info("Reset C", f"{m['RC_hi'] - m['RC_lo']:.1f} s; zeichnet {args.c_seconds:.0f} s auf")
    await asyncio.sleep(args.c_seconds)
    m["C_conn_lo"] = time.time()
    await dev.reconnect()
    m["C_conn_hi"] = time.time()

    def c_event(t):
        return spec.phyphox_event(spec.RUN_START, clock.utc_ms(t, args.gap))

    age = args.max_age if args.max_age and args.gap > args.max_age * 60 + 600 else None
    if args.max_age and not age:
        rep.skip("Altersfilter", f"--gap {args.gap} s ist nicht deutlich groesser als "
                                 f"{args.max_age} min")
    records_c, t0c, aged = await read_everything(dev, rep, args, mask, c_event, age)
    rep.check("Datensaetze kommen an", len(records_c) > 0, f"{len(records_c)} Datensaetze")
    rep.metric("datalog_time.records_c_readout", len(records_c),
               label="Datensaetze im Abruf mit Zeit")
    ts_c = [r["t"] for r in records_c]
    rep.raw("datalog_time.c_readout", {"Zeitstempel": (ts_c, "s")},
            label="Zeitstempel im Abruf mit Zeit (nach Reihenfolge)")
    rep.check("Zeitstempel streng aufsteigend", all(b > a for a, b in zip(ts_c, ts_c[1:])),
              f"{sum(1 for a, b in zip(ts_c, ts_c[1:]) if b <= a)} Rueckspruenge")

    rep.section("Lage der Sitzungen im Abruf mit Zeit")
    mk = {k: v - t0c for k, v in m.items()}
    rep.info("Zeitmarken (s relativ zum Messstart in C)",
             ", ".join(f"{k} {v:+.1f}" for k, v in sorted(mk.items(), key=lambda kv: kv[1])))
    groups_c = evaluate_c(rep, ts_c, iv, args.gap, mk) if ts_c else None
    if not ts_c:
        rep.skip("Lage der Sitzungen", "kein Datensatz")
    if aged is not None:
        sub, t_ask = aged
        rep.section(f"Nur die letzten {args.max_age} min abrufen")
        evaluate_age(rep, ts_c, [r["t"] for r in sub], iv, args.gap,
                     t_ask - args.max_age * 60, args.max_age)

    # --- session D -------------------------------------------------------
    rep.section("Sitzung D: Abruf ohne Zeit (1-Byte-Ereignis)")
    m["RD_lo"], m["RD_hi"] = await do_reset(dev, args, mode, "D")
    rep.info("Reset D", f"{m['RD_hi'] - m['RD_lo']:.1f} s; zeichnet {args.d_seconds:.0f} s auf")
    await asyncio.sleep(args.d_seconds)
    await dev.reconnect()
    records_d, _, _ = await read_everything(
        dev, rep, args, mask, lambda t: spec.phyphox_event(spec.RUN_START), None)
    rep.check("Datensaetze kommen an (ohne Zeit)", len(records_d) > 0,
              f"{len(records_d)} Datensaetze")
    if groups_c and records_d:
        names = [n for bit, n in spec.DL_FIELDS if mask & bit]
        jump_pause = jumps_of(groups_c)[0]
        evaluate_d(rep, [r["t"] for r in records_d], groups_c, jump_pause, iv,
                   records_c, records_d, names)
    else:
        rep.skip("Abruf ohne Zeit", "Abruf mit Zeit nicht auswertbar")


async def run(dev, rep, args):
    rep.section("Voraussetzungen")
    original = parse_state(await dev.read(spec.DATALOG_CFG))
    if not rep.check("Konfiguration lesbar", original is not None, str(original)):
        return
    rep.info("Ausgangszustand", str(original))
    mode, reason = reset_mode(dev, args)
    if reason:
        rep.skip("Sitzungen und Uhrzeit", reason)
        return
    rep.info("Reset-Verfahren", {"smp": "SMP ueber BLE", "cmd": f"Befehl {args.reset_cmd!r}",
                                 "manual": "Strom von Hand"}[mode])
    try:
        await sessions(dev, rep, args, mode, spec.DL_ALL)
    finally:
        try:
            await restore_config(dev, rep, original, args)
        except Exception as exc:                         # noqa: BLE001
            rep.check("urspruengliche Konfiguration wiederhergestellt", False,
                      f"{type(exc).__name__}: {exc} - Konfiguration des Boards pruefen "
                      f"(vorher {original})")


if __name__ == "__main__":
    sys.exit(standalone(run, "datalog-time", extra))
