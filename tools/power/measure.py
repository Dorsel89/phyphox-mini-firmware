#!/usr/bin/env python3
"""Measure the current of one phyphox:mini state with a Nordic PPK2.

Usage:
  measure.py --state advertising_idle --seconds 120
  measure.py --plan plan_v1_baseline.json
  measure.py --selftest
"""
import argparse
import csv
import datetime as dt
import json
import subprocess
import sys
import time
from pathlib import Path

import numpy as np

SAMPLE_RATE = 100_000  # PPK2 samples per second
HERE = Path(__file__).resolve().parent
CSV_HEADER = ["timestamp", "state", "seconds", "voltage_mv", "mean_ua",
              "median_ua", "max_ua", "p99_ua", "note"]


# ---------------------------------------------------------------- statistics
def downsample(samples, rate_hz, hz):
    """Return (mean per bin, max per bin, bin size)."""
    n = max(1, int(round(rate_hz / hz)))
    nb = len(samples) // n
    if nb == 0:
        return np.array([samples.mean()]), np.array([samples.max()]), n
    body = samples[:nb * n].reshape(nb, n)
    return body.mean(axis=1), body.max(axis=1), n


def compute_stats(samples, rate_hz):
    s = np.asarray(samples, dtype=np.float64)
    if s.size == 0:
        raise ValueError("no samples")
    return {
        "sample_count": int(s.size),
        "duration_s": float(s.size / rate_hz),
        "mean_ua": float(s.mean()),
        "median_ua": float(np.median(s)),
        "min_ua": float(s.min()),
        "max_ua": float(s.max()),
        "p99_ua": float(np.percentile(s, 99)),
        "charge_uc": float(s.sum() / rate_hz),  # uA * s = uC
    }


def export(samples, rate_hz, out_dir, state, note, voltage_mv, mode,
           trace_hz=1000.0, keep_raw=False, ts=None):
    """Write JSON (+ optional npz) and append summary.csv. Returns JSON path."""
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    ts = ts or dt.datetime.now()
    stamp = ts.strftime("%Y%m%d_%H%M%S")
    samples = np.asarray(samples, dtype=np.float64)
    st = compute_stats(samples, rate_hz)
    mean_b, max_b, n = downsample(samples, rate_hz, trace_hz)
    doc = {
        "state": state, "note": note, "timestamp": ts.isoformat(timespec="seconds"),
        "mode": mode, "voltage_mv": voltage_mv, "sample_rate_hz": rate_hz,
        **st,
        "trace_rate_hz": rate_hz / n,
        "trace_mean_ua": [round(float(x), 3) for x in mean_b],
        "trace_max_ua": [round(float(x), 3) for x in max_b],
    }
    base = out_dir / f"{stamp}_{state}"
    jpath = base.with_suffix(".json")
    jpath.write_text(json.dumps(doc), encoding="utf-8")
    if keep_raw:
        np.savez_compressed(base.with_suffix(".npz"),
                            current_ua=samples.astype(np.float32),
                            sample_rate_hz=rate_hz)
    csv_path = out_dir / "summary.csv"
    new = not csv_path.exists()
    with open(csv_path, "a", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        if new:
            w.writerow(CSV_HEADER)
        w.writerow([doc["timestamp"], state, round(st["duration_s"], 2), voltage_mv,
                    round(st["mean_ua"], 3), round(st["median_ua"], 3),
                    round(st["max_ua"], 3), round(st["p99_ua"], 3), note])
    return jpath


# ------------------------------------------------------------------ hardware
def drain(port):
    """Stop a measurement left running by an aborted run and empty the port.
    Otherwise the samples still arriving end up in the metadata that
    get_modifiers() reads, and decoding it fails."""
    import serial
    with serial.Serial(port, timeout=0.2) as s:
        for _ in range(3):
            s.write(bytes([0x07]))  # AVERAGE_STOP
            time.sleep(0.3)
        quiet, t_end = 0, time.monotonic() + 10
        while quiet <= 10 and time.monotonic() < t_end:
            n = s.in_waiting
            if n:
                s.read(n)
                quiet = 0
            else:
                quiet += 1
            time.sleep(0.1)


def open_ppk2(port):
    from ppk2_api.ppk2_api import PPK2_API
    if port is None:
        devs = PPK2_API.list_devices()
        if not devs:
            sys.exit("Fehler: kein PPK2 gefunden (USB-Kabel, Treiber, Port belegt?).")
        if len(devs) > 1:
            sys.exit("Fehler: mehrere PPK2 gefunden (%s) - bitte --port angeben."
                     % ", ".join(devs))
        port = devs[0]
    drain(port)
    ppk = PPK2_API(port)
    ppk.get_modifiers()  # reads calibration, required before sampling
    return ppk


def setup_power(ppk, args):
    if args.ampere_mode:
        ppk.use_ampere_meter()
        # The supply at VIN is not measured; the value only enters the
        # conversion, so pass the voltage actually applied. start_measuring()
        # refuses without it.
        ppk.current_vdd = args.voltage_mv
        ppk.toggle_DUT_power("ON")  # without it VIN is not switched to VOUT
    else:
        ppk.use_source_meter()
        ppk.set_source_voltage(args.voltage_mv)
        ppk.toggle_DUT_power("ON")


def acquire(ppk, seconds, settle):
    """Sample for `seconds` after `settle`. Returns (uA array, interrupted)."""
    chunks, total = [], 0
    target = int(seconds * SAMPLE_RATE)
    ppk.start_measuring()
    t_end_settle = time.monotonic() + settle
    t_first = None
    interrupted = False
    try:
        while total < target:
            # The PPK2 sends 400 kB/s. Polled every 50 ms, a third of it was
            # lost on Windows (2026-11-13: 65 000 samples/s), which also
            # shrinks the time axis. 10 ms keeps up.
            time.sleep(0.01)
            data = ppk.get_data()
            if not data:
                continue
            samples, _ = ppk.get_samples(data)  # always parse: keeps byte alignment
            if time.monotonic() < t_end_settle or not samples:
                continue
            arr = np.asarray(samples, dtype=np.float32)
            if t_first is None:
                t_first = time.monotonic()
            chunks.append(arr)
            total += arr.size
            print("\r  %.0f s von %.0f s" % (min(total, target) / SAMPLE_RATE, seconds),
                  end="", flush=True)
    except KeyboardInterrupt:
        interrupted = True
        print("\nAbbruch (Ctrl+C) - speichere bisherige Daten.")
    finally:
        try:
            ppk.stop_measuring()
        except Exception:
            pass
    print()
    if t_first is not None and total:
        rate = total / max(time.monotonic() - t_first, 1e-3)
        if rate < 0.97 * SAMPLE_RATE:
            print("  WARNUNG: nur %.0f Samples/s angekommen (soll %d) - Messwerte gehen"
                  " verloren, die Zeitachse stimmt nicht." % (rate, SAMPLE_RATE))
    data = np.concatenate(chunks) if chunks else np.zeros(0, np.float32)
    return data[:target], interrupted


def run_state(ppk, args, state, seconds, settle, note, command=None):
    proc = None
    if command:
        print("  starte:", command)
        proc = subprocess.Popen(command, shell=True)
    try:
        data, interrupted = acquire(ppk, seconds, settle)
    finally:
        if proc and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
    if data.size == 0:
        print("  keine Daten gemessen.")
        return None, interrupted
    path = export(data, SAMPLE_RATE, args.out, state, note, args.voltage_mv,
                  "ampere" if args.ampere_mode else "source",
                  trace_hz=args.downsample, keep_raw=args.keep_raw)
    st = compute_stats(data, SAMPLE_RATE)
    print("  %s: Mittel %.2f uA, Median %.2f uA, Max %.1f uA -> %s"
          % (state, st["mean_ua"], st["median_ua"], st["max_ua"], path))
    return path, interrupted


# ------------------------------------------------------------------ selftest
def selftest():
    import tempfile
    rate, secs = SAMPLE_RATE, 10
    s = np.full(rate * secs, 6.0, dtype=np.float32)
    for k in range(0, secs, 2):  # 8 mA, 1 ms pulse every 2 s
        s[k * rate + 50:k * rate + 50 + rate // 1000] = 8000.0  # straddles 2 bins
    expect_mean = 6.0 + (8000.0 - 6.0) * 0.001 / 2
    with tempfile.TemporaryDirectory() as d:
        p = export(s, rate, d, "selftest", "synthetic", 3000, "source", keep_raw=True)
        export(s, rate, d, "selftest", "again", 3000, "source")
        doc = json.loads(p.read_text(encoding="utf-8"))
        assert doc["sample_count"] == rate * secs
        assert abs(doc["duration_s"] - secs) < 1e-9
        assert abs(doc["mean_ua"] - expect_mean) < 0.01, doc["mean_ua"]
        assert abs(doc["median_ua"] - 6.0) < 1e-6
        assert doc["min_ua"] == 6.0 and doc["max_ua"] == 8000.0
        assert abs(doc["p99_ua"] - 6.0) < 1e-6  # pulses are 0.05 % of samples
        assert abs(doc["charge_uc"] - expect_mean * secs) < 0.5
        assert len(doc["trace_mean_ua"]) == secs * 1000
        assert max(doc["trace_max_ua"]) == 8000.0   # peak survives downsampling
        assert max(doc["trace_mean_ua"]) < 8000.0 and doc["trace_rate_hz"] == 1000.0
        assert p.with_suffix(".npz").exists()
        with open(Path(d) / "summary.csv", encoding="utf-8") as f:
            rows = list(csv.reader(f))
        assert rows[0] == CSV_HEADER and len(rows) == 3
    print("Selftest OK (Mittel %.3f uA, erwartet %.3f uA)" % (doc["mean_ua"], expect_mean))


# ----------------------------------------------------------------------- CLI
def parse_args():
    ap = argparse.ArgumentParser(description="PPK2-Strommessung fuer phyphox:mini")
    ap.add_argument("--state", help="Name des Zustands")
    ap.add_argument("--seconds", type=float, help="Messdauer in s")
    ap.add_argument("--settle", type=float, default=2.0, help="Einschwingzeit in s (2)")
    ap.add_argument("--port", help="Serieller Port des PPK2, z. B. COM5")
    ap.add_argument("--out", default=str(HERE / "results"), help="Ausgabeordner")
    ap.add_argument("--note", default="", help="Freitext-Bemerkung")
    ap.add_argument("--keep-raw", action="store_true", help="Rohdaten als .npz speichern")
    ap.add_argument("--downsample", type=float, default=1000.0, help="Trace-Rate in Hz (1000)")
    ap.add_argument("--voltage-mv", type=int, default=3000,
                    help="Quellspannung in mV (3000); mit --ampere-mode die Spannung an VIN")
    ap.add_argument("--ampere-mode", action="store_true",
                    help="PPK2 als Amperemeter, externe Versorgung")
    ap.add_argument("--power-off-after", action="store_true",
                    help="Ausgang am Ende abschalten")
    ap.add_argument("--plan", help="Messplan (JSON)")
    ap.add_argument("--no-prompt", action="store_true", help="Plan ohne Enter-Abfragen")
    ap.add_argument("--selftest", action="store_true", help="Offline-Test ohne Hardware")
    a = ap.parse_args()
    if a.selftest:
        return a
    if a.plan is None and (not a.state or not a.seconds):
        ap.error("--state und --seconds sind noetig (oder --plan / --selftest)")
    if a.downsample <= 0 or a.downsample > SAMPLE_RATE:
        ap.error("--downsample muss zwischen 0 und 100000 liegen")
    return a


def main():
    args = parse_args()
    if args.selftest:
        selftest()
        return 0
    plan = None
    if args.plan:
        plan = json.loads(Path(args.plan).read_text(encoding="utf-8"))
        if not isinstance(plan, list):
            sys.exit("Fehler: Plan muss eine JSON-Liste sein.")
    ppk = open_ppk2(args.port)
    rc = 0
    try:
        setup_power(ppk, args)
        if plan is None:
            run_state(ppk, args, args.state, args.seconds, args.settle, args.note)
        else:
            for i, e in enumerate(plan, 1):
                print("[%d/%d] %s" % (i, len(plan), e["state"]))
                if e.get("prompt"):
                    print("  " + e["prompt"])
                    if not args.no_prompt:
                        try:
                            ans = input("  Enter = messen, 's' = ueberspringen: ")
                        except (KeyboardInterrupt, EOFError):
                            print()
                            break
                        if ans.strip().lower() == "s":
                            continue
                _, intr = run_state(ppk, args, e["state"], float(e["seconds"]),
                                    float(e.get("settle", args.settle)),
                                    e.get("note", args.note), e.get("command"))
                if intr:
                    break
    finally:
        try:
            if args.power_off_after:
                ppk.toggle_DUT_power("OFF")
        except Exception as ex:
            print("Warnung:", ex)
            rc = 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
