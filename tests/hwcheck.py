#!/usr/bin/env python3
"""Quick hardware check of phyphox:mini boards.

The full suite (run_all.py) walks through filters, rates and formats to
catch firmware regressions. This one assumes the firmware is fine and asks
only whether the hardware of a board works: every sensor answers, delivers
plausible values, is neither stuck nor noisy, and the LSM6DSR keeps up at a
high data rate, where a bad solder joint on the bus or the interrupt line
shows up first. About 30 s per board, 55 s with the flash check.

    python hwcheck.py --board A19
    python hwcheck.py --boards "A19, A20-A25, B03"
    python hwcheck.py --all --untested            # only boards never checked
    python hwcheck.py --all --calibrate-if 10,12  # CO2 calibration at 10..12 degC
    python hwcheck.py --report                    # rebuild report and CSV only

Results go to their own store, results/hwcheck.jsonl, in the same format as
measurements.jsonl, so make_report.py turns them into results/hwcheck_report.html
with histograms over all boards. results/hwcheck_summary.csv holds one line
per board for spreadsheets.

hwcheck_server.py drives the same functions from a local web page.
"""
import argparse
import asyncio
import csv
import math
import os
import re
import statistics
import struct
import sys
import time
from types import SimpleNamespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import make_report                                                 # noqa: E402
from bleak import BleakClient, BleakScanner                        # noqa: E402
from minitest import spec, store                                   # noqa: E402
from minitest.ble import Capture, MiniDevice                       # noqa: E402
from minitest.report import Report                                 # noqa: E402
from minitest.runner import identify                               # noqa: E402
from test_datalog import parse_records, parse_state                # noqa: E402

RESULTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "results")
STORE = os.path.join(RESULTS, "hwcheck.jsonl")
REPORT = os.path.join(RESULTS, "hwcheck_report.html")
SUMMARY_CSV = os.path.join(RESULTS, "hwcheck_summary.csv")
REPORT_TITLE = "phyphox:mini Hardware-Check"

TESTS = ["hw-device", "hw-bmp581", "hw-hdc1080", "hw-stcc4", "hw-lsm6dsr",
         "hw-flash", "hw-co2cal"]
CAL_TEST = "hw-co2cal"

# Fixed measuring configuration. Do not change it: the histograms compare
# boards, which only makes sense if every board was measured the same way.
SESSION_CONN = spec.conn_params(30.0, 30.0, 0, 2500)
LSM_CONN = spec.conn_params(15.0, 15.0, 0, 2500)   # 3332 Hz x 2 needs 15 ms
LSM_RATE = 0x09                                    # 3332 Hz, acc and gyro
LSM_ACC_RANGE = 0x00                               # +/-2 g, finest resolution
LSM_GYR_RANGE = 0x02                               # +/-125 deg/s
LSM_EVENT_SIZE = spec.LSM_INT16_MAX_EVENT_SIZE     # 40 samples, 244 byte packets
LSM_SECONDS = 4.0
ENV_SETTLE, ENV_SECONDS = 3.0, 8.0
PROBE_SETTLE, PROBE_SECONDS = 2.0, 4.0                  # before a calibration
BMP_OSR, BMP_IIR = 0x00, 0x00                      # 1x, bypass: ~490 Hz, raw noise
HDC_INTERVAL_MS, STCC4_INTERVAL_MS = 300, 1000
FLASH_INTERVAL_S, FLASH_OFFLINE_S = 1, 10.0
# the firmware measures 30 s before it applies the forced recalibration
CAL_WAIT_S, CAL_TOLERANCE_PPM = 34.0, 75.0
CO2_FLOOR_PPM = 380.0
RAW_POINTS = 200                                   # per raw series, keeps the report small
G = 9.81

DEFAULT_SETTINGS = {
    "flash": True,            # datalog flash check, +~25 s per board
    "cal_enabled": False,     # CO2 forced recalibration when the condition holds
    "cal_t_min": 10.0,
    "cal_t_max": 12.0,
    "cal_ref_ppm": 420,
    "cal_again": False,       # also boards that were calibrated before
    "cal_retry_min": 10.0,    # server: re-check the condition this often
    "scan_seconds": 30.0,
    "auto_pause_s": 20.0,     # server: pause between scans in continuous mode
}


# -- small helpers ------------------------------------------------------------
def thin(seq, n=RAW_POINTS):
    step = max(1, math.ceil(len(seq) / n))
    return list(seq[::step])


def diff_noise(values):
    """Noise from consecutive differences, blind to a slow drift (an open
    window changes temperature and pressure while we measure)."""
    d = [b - a for a, b in zip(values, values[1:])]
    return statistics.pstdev(d) / math.sqrt(2) if len(d) > 1 else None


async def capture_many(streams, seconds, settle=0.0):
    """One window over several streams, so they line up."""
    if settle:
        await asyncio.sleep(settle)
    for s in streams:
        s.packets.clear()
    t0 = time.monotonic()
    await asyncio.sleep(seconds)
    duration = time.monotonic() - t0
    return [Capture(list(s.packets), duration) for s in streams]


def parse_board_list(text):
    """'A19, A20-A25; b3' -> ['A19', 'A20', ..., 'A25', 'B03']. Anything
    that does not look like letter+number is taken as it is (custom names)."""
    out = []
    text = re.sub(r"\s*-\s*", "-", text or "")
    for token in re.split(r"[,;\s]+", text):
        if not token:
            continue
        m = re.fullmatch(r"([A-Za-z])(\d{1,2})(?:-([A-Za-z])?(\d{1,2}))?", token)
        if not m:
            out.append(token)
            continue
        letter = m.group(1).upper()
        first = int(m.group(2))
        last = int(m.group(4)) if m.group(4) else first
        for n in range(first, last + 1):
            out.append(f"{letter}{n:02d}")
    return list(dict.fromkeys(out))           # keep order, drop duplicates


class LogReport(Report):
    """Report that sends every line to a log function instead of stderr."""
    MARK = {"PASS": "[ ok ]", "FAIL": "[FAIL]", "WARN": "[warn]", "SKIP": "[skip]",
            "INFO": "      "}

    def __init__(self, name, log):
        super().__init__(name, quiet=True)
        self.log = log

    def section(self, title):
        super().section(title)
        self.log(f"--- {self.name}: {title}")

    def _add(self, verdict, title, detail=""):
        ok = super()._add(verdict, title, detail)
        self.log(f"{self.MARK[verdict]} {title}" + (f"  --  {detail}" if detail else ""))
        return ok

    def limit(self, title, value, hi, unit="", fail=False):
        """value <= hi passes; above it warns, or fails with fail=True."""
        if value is None:
            return self.check(title, False, "kein Messwert")
        detail = f"{value:.4g}{unit} (Grenze {hi:g}{unit})"
        if value <= hi:
            return self.check(title, True, detail)
        return self.check(title, False, detail) if fail else self.warn(title, detail)

    def status(self):
        c = self.counts()
        return "FAIL" if c["FAIL"] else "WARN" if c["WARN"] else "PASS"


class HwDevice(MiniDevice):
    """MiniDevice that does not sit out Zephyr's parameter update.

    MiniDevice waits ~6 s after connecting so its parameter request is the
    last one. Here the repeat runs in the background while the first
    sensors measure; settled() waits for it before anything switches the
    parameters again. The scan also keeps the RSSI of the advertisement.
    """

    def __init__(self, *a, **kw):
        super().__init__(*a, **kw)
        self._repeat = None
        self.rssi = None
        self.adv_name = None

    async def _find(self):
        target = f"{self.name_prefix} {self.board}" if self.board else None

        def match(d, a):
            if self.address:
                return d.address.upper() == self.address.upper()
            return (a.local_name or d.name or "").strip() == target

        seen = {}

        def keep(d, a):
            if match(d, a):
                seen["rssi"] = a.rssi
                seen["name"] = (a.local_name or d.name or "").strip()
                return True
            return False

        for n in range(1, self.attempts + 1):
            t0 = time.time()
            dev = await BleakScanner.find_device_by_filter(keep, timeout=self.scan_timeout)
            if dev:
                self.rssi, self.adv_name = seen.get("rssi"), seen.get("name")
                self.log(f"gefunden nach {time.time() - t0:.1f}s: {self.adv_name} "
                         f"({dev.address}), RSSI {self.rssi} dBm")
                return dev
            self.log(f"{self.address or target} nicht gesehen (Versuch {n}/{self.attempts})")
        raise RuntimeError(f"{self.address or target} nicht gefunden")

    async def _connect(self):
        dev = await self._find()
        self.name = (self.adv_name or dev.name or "").strip()
        try:
            self.client = BleakClient(dev, timeout=30.0,
                                      winrt=dict(use_cached_services=False))
        except TypeError:
            self.client = BleakClient(dev, timeout=30.0)
        await self.client.connect()
        connected_at = time.monotonic()
        self.address = self.client.address
        self.log(f"verbunden mit {self.name!r}, MTU {self.client.mtu_size}")
        if self.conn_params:
            await self.write(spec.DEVICE_CFG, self.conn_params)
            self._repeat = asyncio.ensure_future(self._repeat_params(connected_at))

    async def _repeat_params(self, connected_at):
        wait = self.AUTO_UPDATE_DELAY_S + 1.0 - (time.monotonic() - connected_at)
        if wait > 0:
            await asyncio.sleep(wait)
        if self.client and self.client.is_connected:
            await self.write(spec.DEVICE_CFG, self.conn_params)

    async def settled(self):
        if self._repeat:
            try:
                await self._repeat
            except Exception:                     # noqa: BLE001
                pass
            self._repeat = None

    async def disconnect(self):
        if self._repeat:
            self._repeat.cancel()
            self._repeat = None
        await super().disconnect()

    async def __aexit__(self, *exc):
        if self._repeat:
            self._repeat.cancel()
            self._repeat = None
        await super().__aexit__(*exc)


# -- the store ----------------------------------------------------------------
def load(store_path=STORE):
    return [r for r in store.load(store_path) if str(r.get("test", "")).startswith("hw-")]


def tested_ids(records):
    return {r.get("board_id") for r in records}


def calibrated_ids(records):
    return {r.get("board_id") for r in records
            if r.get("test") == CAL_TEST and not (r.get("counts") or {}).get("FAIL")}


def save(rep, ident, run_id, store_path, extra=None):
    board_id, board_name, firmware = ident
    record = store.make_record(rep, run_id=run_id, board_id=board_id,
                               board_name=board_name, firmware=firmware, extra=extra)
    store.append(record, store_path)


# -- phases -------------------------------------------------------------------
def phase_device(dev, rep, firmware):
    rep.section("Geraet")
    rep.check("Geraetename beginnt mit 'phyphox:mini'",
              (dev.name or "").startswith("phyphox:mini"), repr(dev.name))
    rep.check("MTU reicht fuer 244-Byte-Pakete", dev.client.mtu_size >= 247,
              f"MTU {dev.client.mtu_size}")
    missing = [c for c in spec.ALL_PHYFOB_CHARS if not dev.has_char(c)]
    rep.check("alle phyphox:mini-Characteristics vorhanden", not missing,
              f"fehlen: {[m[:8] for m in missing]}" if missing
              else f"{len(spec.ALL_PHYFOB_CHARS)} von {len(spec.ALL_PHYFOB_CHARS)}")
    rep.check("Firmware-Version lesbar", bool(firmware), repr(firmware))
    if dev.rssi is not None:
        rep.metric("device.rssi_dbm", dev.rssi, unit="dBm",
                   label="Signalstaerke beim Scan (RSSI)",
                   detail="haengt vom Abstand ab, nur zwischen gleich weit "
                          "entfernten Boards vergleichbar")


async def phase_battery(dev, rep):
    if not dev.has_char(spec.BATTERY_LEVEL):
        rep.skip("Ladezustand", "Battery Service fehlt")
        return
    raw = await dev.read(spec.BATTERY_LEVEL)
    if len(raw) != 1:
        rep.check("Ladezustand lesbar", False, raw.hex())
        return
    rep.metric("device.battery_pct", raw[0], unit="%", label="Ladezustand")
    rep.check("Ladezustand plausibel", 0 <= raw[0] <= 100, f"{raw[0]} %")
    if raw[0] < 20:
        rep.warn("Knopfzelle fast leer", f"{raw[0]} %")


async def phase_env(dev, reps):
    """BMP581, HDC1080 and STCC4 at the same time. Returns what the
    calibration decision needs."""
    bmp, hdc, co2 = reps["hw-bmp581"], reps["hw-hdc1080"], reps["hw-stcc4"]
    async with dev.stream(spec.BMP_DATA) as bmp_s, dev.stream(spec.HDC_DATA) as hdc_s, \
            dev.stream(spec.STCC4_DATA) as co2_s:
        await dev.restart_run()
        await dev.write(spec.BMP_CFG, spec.bmp_config(spec.BMP_ON, BMP_OSR, BMP_IIR))
        await dev.write(spec.HDC_CFG, spec.interval_config(
            0x01, HDC_INTERVAL_MS, spec.HDC_MIN_INTERVAL_MS)[0])
        await dev.write(spec.STCC4_CFG, spec.interval_config(
            0x01, STCC4_INTERVAL_MS, spec.STCC4_MIN_INTERVAL_MS)[0])
        caps = await capture_many([bmp_s, hdc_s, co2_s], ENV_SECONDS, settle=ENV_SETTLE)
        await dev.write(spec.BMP_CFG, spec.bmp_config(spec.BMP_OFF))
        await dev.write(spec.HDC_CFG, bytes([0x00, 0x05]))
        await dev.write(spec.STCC4_CFG, bytes([0x00, 0x0A]))
    out = {}
    out["bmp_t"] = eval_bmp(bmp, caps[0])
    out["hdc_t"], out["hdc_rh"] = eval_hdc(hdc, caps[1])
    out["co2"] = eval_stcc4(co2, caps[2])

    hdc.section("Vergleich mit dem BMP581")
    if out["hdc_t"] is not None and out["bmp_t"] is not None:
        diff = out["hdc_t"] - out["bmp_t"]
        hdc.metric("hdc.t_minus_bmp_degC", diff, unit="degC",
                   label="Temperatur HDC1080 minus BMP581")
        if abs(diff) > 8:
            hdc.check("Temperaturen von HDC1080 und BMP581 passen zusammen", False,
                      f"{diff:+.2f} K - einer der Sensoren misst falsch")
        elif abs(diff) > 3:
            hdc.warn("Temperaturen von HDC1080 und BMP581 weichen ab",
                     f"{diff:+.2f} K (Sonne, Zugluft oder ein Sensor misst falsch)")
        else:
            hdc.check("Temperaturen von HDC1080 und BMP581 passen zusammen", True,
                      f"{diff:+.2f} K")
    else:
        hdc.skip("Temperaturvergleich", "ein Sensor lieferte nichts")
    return out


def eval_bmp(rep, cap):
    fmt, names, size = spec.FRAMES["bmp581"]
    rep.section(f"BMP581: Oversampling 1x, kein Filter, {ENV_SECONDS:g} s")
    frames = cap.frames(fmt, names, size)
    if not rep.check("Daten kommen an", len(frames) >= 10,
                     f"{len(cap)} Pakete, {len(frames)} Messwerte"):
        return None
    bad = [n for n in cap.lengths if n % size]
    rep.check(f"Paketlaengen sind Vielfache von {size} Byte", not bad,
              f"Laengen {dict(cap.lengths)}")
    st = cap.timestamp_stats(frames)
    rep.check("Zeitstempel streng aufsteigend", st and st["non_monotonic"] == 0,
              f"{st['non_monotonic']} Rueckspruenge" if st else "")
    if st and st["rate_hz"]:
        rep.metric("bmp.rate_hz", st["rate_hz"], unit="Hz", label="Messrate")
        rep.check("Messrate ueber 200 Hz", st["rate_hz"] > 200, f"{st['rate_hz']:.0f} Hz")
    p = [f["pressure"] for f in frames]
    t = [f["temperature"] for f in frames]
    rep.raw("bmp.hw", {"Druck": (thin(p), "hPa"), "Temperatur": (thin(t), "degC")},
            t=thin([f["t"] for f in frames]), label="BMP581")
    rep.metric("bmp.pressure_mean", statistics.mean(p), unit="hPa", label="Luftdruck")
    rep.metric("bmp.temperature_mean", statistics.mean(t), unit="degC",
               label="Temperatur BMP581")
    rep.within("Druck plausibel", statistics.mean(p), *spec.PLAUSIBLE["pressure"], unit=" hPa")
    rep.within("Temperatur plausibel", statistics.mean(t), *spec.PLAUSIBLE["temperature"],
               unit=" degC")
    rep.check("Druck ist kein eingefrorener Wert", len(set(p)) > 1,
              f"{len(set(p))} verschiedene Werte")
    noise = diff_noise(p)
    rep.metric("bmp.pressure_noise_hpa", noise, unit="hPa", label="Druckrauschen")
    rep.limit("Druckrauschen klein", noise, 0.05, " hPa", fail=noise is not None and noise > 0.5)
    rep.metric("bmp.temperature_noise_degC", diff_noise(t), unit="degC",
               label="Temperaturrauschen BMP581")
    return statistics.mean(t)


def eval_hdc(rep, cap):
    fmt, names, size = spec.FRAMES["hdc1080"]
    rep.section(f"HDC1080: alle {HDC_INTERVAL_MS} ms, {ENV_SECONDS:g} s")
    frames = cap.frames(fmt, names, size)
    expected = ENV_SECONDS * 1000 / HDC_INTERVAL_MS
    if not rep.check("Daten kommen an", len(frames) >= 3,
                     f"{len(frames)} Messwerte, erwartet etwa {expected:.0f}"):
        return None, None
    t = [f["temperature"] for f in frames]
    rh = [f["humidity"] for f in frames]
    rep.raw("hdc.hw", {"Temperatur": (t, "degC"), "Feuchte": (rh, "%RH")},
            t=[f["t"] for f in frames], label="HDC1080")
    # a failed conversion comes out as -40 degC with 0 % or 100 %
    failed = [i for i, (a, b) in enumerate(zip(t, rh)) if a == -40.0 and b in (0.0, 100.0)]
    if len(failed) == len(frames):
        rep.check("Sensor antwortet", False,
                  "nur -40 degC - der Sensor liefert keine Messwerte (I2C 0x40)")
        return None, None
    rep.check("Sensor antwortet", True, f"{len(frames) - len(failed)} gueltige Messwerte")
    if failed:
        rep.warn("einzelne Fehlmessungen", f"{len(failed)} von {len(frames)} mit -40 degC")
    good = [i for i in range(len(frames)) if i not in set(failed)]
    t = [t[i] for i in good]
    rh = [rh[i] for i in good]
    rep.check("Messrate wie eingestellt", len(frames) >= 0.6 * expected,
              f"{len(frames)} Messwerte, erwartet etwa {expected:.0f}")
    tm, rhm = statistics.mean(t), statistics.mean(rh)
    rep.metric("hdc.temperature_mean", tm, unit="degC", label="Temperatur HDC1080")
    rep.metric("hdc.humidity_mean", rhm, unit="%RH", label="Luftfeuchte")
    rep.within("Temperatur plausibel", tm, *spec.PLAUSIBLE["temperature"], unit=" degC")
    rep.check("Feuchte plausibel", 1.0 <= rhm <= 99.0, f"{rhm:.1f} %RH")
    rep.metric("hdc.temperature_noise_degC", diff_noise(t), unit="degC",
               label="Temperaturrauschen HDC1080")
    rep.metric("hdc.humidity_noise_pct", diff_noise(rh), unit="%RH",
               label="Feuchterauschen")
    if len(set(t)) == 1 and len(set(rh)) == 1 and len(t) > 5:
        rep.warn("Werte aendern sich nicht", f"{tm:.2f} degC / {rhm:.1f} %RH")
    return tm, rhm


def eval_stcc4(rep, cap):
    fmt, names, size = spec.FRAMES["stcc4"]
    rep.section(f"STCC4: jede Sekunde, {ENV_SECONDS:g} s")
    frames = cap.frames(fmt, names, size)
    if not rep.check("Daten kommen an", len(frames) >= 3,
                     f"{len(frames)} Messwerte in {ENV_SECONDS:g} s"):
        return None
    co2 = [f["co2"] for f in frames]
    rep.raw("stcc4.hw", {"CO2": (co2, "ppm")}, t=[f["t"] for f in frames], label="STCC4")
    good = [c for c in co2 if c != 0.0]
    if not rep.check("Sensor liefert Messwerte", bool(good),
                     f"{len(good)} von {len(co2)} ungleich 0"):
        return None
    mean = statistics.mean(good)
    rep.metric("stcc4.co2_mean_ppm", mean, unit="ppm", label="CO2")
    rep.metric("stcc4.co2_noise_ppm", statistics.pstdev(good), unit="ppm",
               label="CO2 Rauschen (stdev)")
    rep.within("CO2 plausibel", mean, *spec.PLAUSIBLE["co2"], unit=" ppm")
    distinct = len(set(good))
    if distinct == 1 and good[0] == CO2_FLOOR_PPM:
        rep.warn("CO2 steht auf der Untergrenze",
                 "380 ppm durchgehend: der Sensor misst zu niedrig und muss "
                 "kalibriert werden")
    else:
        rep.check("CO2 ist kein eingefrorener Wert", distinct > 1,
                  f"{distinct} verschiedene Werte, {min(good):.0f}..{max(good):.0f} ppm")
    return mean


def decode_lsm(cap):
    """int16 packets: float32 timestamp, then triples. Returns the packet
    timestamps and the raw samples."""
    ts, samples, bad = [], [], 0
    for _, p in cap.packets:
        if len(p) != 4 + 6 * LSM_EVENT_SIZE:
            bad += 1
        if len(p) < 10:
            continue
        ts.append(struct.unpack_from("<f", p, 0)[0])
        for i in range((len(p) - 4) // 6):
            samples.append(struct.unpack_from("<hhh", p, 4 + 6 * i))
    return ts, samples, bad


def eval_lsm_stream(rep, cap, what):
    """Timing of one stream. Returns the decoded samples."""
    nominal = spec.LSM_RATES[LSM_RATE]
    ts, samples, bad = decode_lsm(cap)
    if not rep.check(f"{what}: Daten kommen an", len(ts) >= 10,
                     f"{len(cap)} Pakete, {len(samples)} Messwerte"):
        return None
    rep.check(f"{what}: alle Pakete {4 + 6 * LSM_EVENT_SIZE} Byte", bad == 0,
              f"{bad} abweichend, Laengen {dict(cap.lengths)}")
    deltas = [b - a for a, b in zip(ts, ts[1:])]
    back = sum(1 for d in deltas if d <= 0)
    rep.check(f"{what}: Zeitstempel streng aufsteigend", back == 0, f"{back} Rueckspruenge")
    good = [d for d in deltas if d > 0]
    if not good:
        return samples
    median = statistics.median(good)
    rate = LSM_EVENT_SIZE / median
    ratio = rate / nominal
    rep.check(f"{what}: Datenrate {nominal:g} Hz", 0.8 <= ratio <= 1.25,
              f"{rate:.0f} Hz, Faktor {ratio:.3f}")
    # packets that never arrived leave a gap of a multiple of the spacing
    lost = sum(max(0, round(d / median) - 1) for d in good)
    frac = lost / (len(ts) + lost)
    key = "acc" if what.startswith("Beschl") else "gyr"
    rep.metric(f"lsm.{key}_rate_hz", rate, unit="Hz", label=f"{what}: Datenrate")
    rep.metric(f"lsm.{key}_lost_fraction", frac, label=f"{what}: Anteil verlorener Pakete")
    if frac > 0.10:
        rep.check(f"{what}: keine Luecken", False, f"{lost} Pakete fehlen ({frac:.1%})")
    elif frac > 0.01:
        rep.warn(f"{what}: Luecken im Datenstrom",
                 f"{lost} Pakete fehlen ({frac:.1%}) - Funkstrecke oder Bus")
    else:
        rep.check(f"{what}: keine Luecken", True, f"{lost} Pakete fehlen")
    return samples


def eval_axes(rep, samples, scale, unit, what, names="XYZ"):
    """Stuck or saturated axes. Returns the scaled axes."""
    axes = list(zip(*samples))
    sat = [names[i] for i, ax in enumerate(axes) if max(abs(v) for v in ax) >= 32760]
    rep.check(f"{what}: keine Achse am Anschlag", not sat,
              f"uebersteuert: {', '.join(sat)}" if sat else "")
    stuck = [names[i] for i, ax in enumerate(axes) if len(set(ax)) == 1]
    rep.check(f"{what}: jede Achse rauscht", not stuck,
              f"konstant: {', '.join(stuck)} - Achse liefert keinen Messwert" if stuck else "")
    return [[v * scale for v in ax] for ax in axes]


async def phase_lsm(dev, rep):
    await dev.settled()
    await dev.set_conn_params(LSM_CONN)
    nominal = spec.LSM_RATES[LSM_RATE]
    rep.section(f"LSM6DSR: Beschleunigung und Drehrate je {nominal:g} Hz, "
                f"int16, {LSM_SECONDS:g} s in Ruhe")
    try:
        async with dev.stream(spec.ACC_DATA) as acc_s, dev.stream(spec.GYR_DATA) as gyr_s:
            await dev.restart_run()
            await dev.write(spec.LSM_CFG, spec.lsm_config(
                spec.LSM_ACC_BIT | spec.LSM_GYR_BIT, LSM_RATE, range_acc=LSM_ACC_RANGE,
                range_gyr=LSM_GYR_RANGE, fmt=spec.LSM_FORMAT_INT16,
                event_size=LSM_EVENT_SIZE))
            acc, gyr = await capture_many([acc_s, gyr_s], LSM_SECONDS, settle=1.0)
            await dev.write(spec.LSM_CFG, spec.lsm_config(0x00, LSM_RATE))
    finally:
        await dev.set_conn_params(SESSION_CONN)

    acc_raw = eval_lsm_stream(rep, acc, "Beschleunigung")
    gyr_raw = eval_lsm_stream(rep, gyr, "Drehrate")
    if acc_raw and gyr_raw:
        n_a, n_g = len(acc), len(gyr)
        rep.check("gleich viele Pakete von beiden Sensoren",
                  abs(n_a - n_g) <= max(2, 0.03 * max(n_a, n_g)),
                  f"Beschleunigung {n_a}, Drehrate {n_g}")

    rep.section("Messwerte in Ruhe")
    if acc_raw:
        ax = eval_axes(rep, acc_raw, spec.LSM_ACC_MG_PER_LSB[LSM_ACC_RANGE], "mg",
                       "Beschleunigung")
        rep.raw("lsm.hw_acc", {f"Acc {a}": (v[:RAW_POINTS], "mg") for a, v in zip("XYZ", ax)},
                label=f"Beschleunigung, die ersten {RAW_POINTS} Werte")
        mag = statistics.mean(math.dist((0, 0, 0), s) for s in zip(*ax)) / 1000.0
        rep.metric("lsm.acc_magnitude_g", mag, unit="g", label="Betrag der Beschleunigung")
        rep.metric("lsm.acc_offset_mg", (mag - 1.0) * 1000.0, unit="mg",
                   label="Abweichung des Betrags von 1 g")
        rep.near("Betrag in Ruhe ist 1 g", mag, 1.0, tol_rel=0.05, unit=" g")
        for a, v in zip("xyz", ax):
            noise = statistics.pstdev(v)
            rep.metric(f"lsm.acc_noise_{a}_mg", noise, unit="mg",
                       label=f"Acc-Rauschen {a.upper()} (stdev)")
            # ~2.3 mg is normal at this rate (A28)
            rep.limit(f"Acc-Rauschen {a.upper()} klein", noise, 8.0, " mg")
    if gyr_raw:
        ax = eval_axes(rep, gyr_raw, spec.LSM_GYR_MDPS_PER_LSB[LSM_GYR_RANGE] / 1000.0,
                       "deg/s", "Drehrate")
        rep.raw("lsm.hw_gyr", {f"Gyro {a}": (v[:RAW_POINTS], "deg/s") for a, v in zip("XYZ", ax)},
                label=f"Drehrate, die ersten {RAW_POINTS} Werte")
        for a, v in zip("xyz", ax):
            bias, noise = statistics.mean(v), statistics.pstdev(v)
            rep.metric(f"lsm.gyr_bias_{a}_dps", bias, unit="deg/s",
                       label=f"Gyro-Nullpunkt {a.upper()}")
            rep.metric(f"lsm.gyr_noise_{a}_dps", noise, unit="deg/s",
                       label=f"Gyro-Rauschen {a.upper()} (stdev)")
            rep.within(f"Gyro-Nullpunkt {a.upper()} im Rahmen", abs(bias), 0.0, 5.0,
                       unit=" deg/s")
            # ~0.5 deg/s is normal at this rate (A28: 0.50..0.51)
            rep.limit(f"Gyro-Rauschen {a.upper()} klein", noise, 1.5, " deg/s")


async def dump_recent(dev, stream, mask, max_age_min=1, first_timeout=25.0, idle=2.0):
    """Only the last minute of the log. The firmware still reads every slot
    of the ring and skips the old ones, so with a long log the first packet
    takes seconds - wait for it before the idle timeout starts."""
    stream.packets.clear()
    await dev.write(spec.DATALOG_CFG, spec.datalog_command(spec.DL_DUMP, mask, max_age_min))
    t0 = time.monotonic()
    while not stream.packets and time.monotonic() - t0 < first_timeout:
        await asyncio.sleep(0.2)
    seen, quiet_since = -1, time.monotonic()
    while time.monotonic() - t0 < first_timeout + 30.0:
        if len(stream.packets) != seen:
            seen, quiet_since = len(stream.packets), time.monotonic()
        if time.monotonic() - quiet_since > idle:
            break
        await asyncio.sleep(0.2)
    return list(stream.packets)


async def phase_flash(dev, rep, log):
    """Short datalog run: the records go through the external SPI flash, the
    same chip that holds the FOTA update slot."""
    rep.section("Datenlogger im externen Flash")
    original = parse_state(await dev.read(spec.DATALOG_CFG))
    if not rep.check("Konfiguration lesbar", original is not None, str(original)):
        return
    rep.info("Ausgangszustand", str(original))
    # keep the mask a board already uses: a new mask erases the log
    mask = original["mask"] or spec.DL_ALL
    erase = mask != original["mask"]
    await dev.write(spec.DATALOG_CFG,
                    spec.datalog_command(spec.DL_START, mask, FLASH_INTERVAL_S))
    await asyncio.sleep(3.0 if erase else 0.5)
    got = parse_state(await dev.read(spec.DATALOG_CFG))
    rep.check("Aufzeichnung gestartet",
              got and got["running"] == 1 and got["mask"] == mask
              and got["interval_s"] == FLASH_INTERVAL_S, str(got))

    await dev.disconnect()
    t_off = time.time()
    log(f"getrennt, {FLASH_OFFLINE_S:.0f} s Aufzeichnung ohne Verbindung")
    await asyncio.sleep(FLASH_OFFLINE_S)
    await dev.reconnect()
    offline = time.time() - t_off

    async with dev.stream(spec.DATALOG_DATA) as stream:
        await dev.restart_run()
        t0 = time.monotonic()
        packets = await dump_recent(dev, stream, mask)
        await dev.clear_run()
    rep.info("Abruf", f"{time.monotonic() - t0:.1f} s - die Firmware liest dafuer den "
                      f"ganzen Ring, ein langes Log kostet Zeit")
    records, size, bad = parse_records(packets, mask)
    rep.check("Datensaetze aus dem Flash gelesen", len(records) >= 3,
              f"{len(records)} Datensaetze nach {offline:.0f} s ohne Verbindung")
    rep.check(f"Paketlaengen sind Vielfache von {size} Byte", not bad, f"abweichend: {bad}")
    rep.metric("flash.records", len(records), label="gelesene Datensaetze")
    if len(records) >= 3:
        recent = records[-5:]
        steps = [b["t"] - a["t"] for a, b in zip(recent, recent[1:])]
        rep.check(f"Abstand {FLASH_INTERVAL_S} s", all(s == FLASH_INTERVAL_S for s in steps),
                  f"Abstaende {steps}")
        for bit, name in spec.DL_FIELDS:
            if not mask & bit or name == "co2":
                continue
            values = [r[name] for r in recent]
            lo, hi = spec.PLAUSIBLE[name]
            rep.check(f"{name} plausibel", all(lo <= v <= hi for v in values),
                      f"{min(values):.2f}..{max(values):.2f}")

    rep.section("Aufraeumen")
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
    rep.check("Aufzeichnung wie vorgefunden",
              restored and restored["running"] == original["running"]
              and (not original["mask"] or restored["mask"] == original["mask"]),
              f"{restored} vs vorher {original}")


async def phase_probe(dev):
    """Short measurement before the calibration: the temperature for its
    condition, and whether the STCC4 answers at all."""
    async with dev.stream(spec.HDC_DATA) as hdc_s, dev.stream(spec.STCC4_DATA) as co2_s, \
            dev.stream(spec.BMP_DATA) as bmp_s:
        await dev.restart_run()
        await dev.write(spec.HDC_CFG, spec.interval_config(
            0x01, HDC_INTERVAL_MS, spec.HDC_MIN_INTERVAL_MS)[0])
        await dev.write(spec.STCC4_CFG, spec.interval_config(
            0x01, STCC4_INTERVAL_MS, spec.STCC4_MIN_INTERVAL_MS)[0])
        await dev.write(spec.BMP_CFG, spec.bmp_config(spec.BMP_ON, 0x05, 0x00))
        hdc, co2, bmp = await capture_many([hdc_s, co2_s, bmp_s], PROBE_SECONDS,
                                           settle=PROBE_SETTLE)
        await dev.write(spec.HDC_CFG, bytes([0x00, 0x05]))
        await dev.write(spec.STCC4_CFG, bytes([0x00, 0x0A]))
        await dev.write(spec.BMP_CFG, spec.bmp_config(spec.BMP_OFF))
    hdc_t = [f["temperature"] for f in hdc.frames(*spec.FRAMES["hdc1080"])
             if f["temperature"] != -40.0]
    bmp_t = [f["temperature"] for f in bmp.frames(*spec.FRAMES["bmp581"])]
    ppm = [f["co2"] for f in co2.frames(*spec.FRAMES["stcc4"]) if f["co2"]]
    temperature, source = ((statistics.mean(hdc_t), "HDC1080") if hdc_t else
                           (statistics.mean(bmp_t), "BMP581") if bmp_t else (None, None))
    return {"temperature": temperature, "source": source,
            "co2": statistics.mean(ppm) if ppm else None, "co2_n": len(ppm)}


def calibration_decision(opts, temperature, co2_n, already, force=False):
    """(do it, reason)."""
    if not force and not opts.cal_enabled:
        return False, "Kalibrierung nicht aktiviert"
    if not co2_n:
        return False, "STCC4 liefert keine Messwerte"
    if force:
        return True, "von Hand ausgeloest"
    if temperature is None:
        return False, "keine Temperatur gemessen"
    if not opts.cal_t_min <= temperature <= opts.cal_t_max:
        return False, (f"Temperatur {temperature:.1f} degC ausserhalb "
                       f"{opts.cal_t_min:g}..{opts.cal_t_max:g} degC")
    if already and not opts.cal_again:
        return False, "bereits kalibriert"
    return True, (f"Temperatur {temperature:.1f} degC innerhalb "
                  f"{opts.cal_t_min:g}..{opts.cal_t_max:g} degC")


async def phase_calibration(dev, rep, opts, temperature, co2_before, reason, log):
    ref = int(round(float(opts.cal_ref_ppm) / 10.0))
    ref = min(255, max(1, ref))
    ref_ppm = ref * 10
    rep.section("Bedingung")
    rep.info("Kalibrierung ausgeloest", reason)
    if temperature is not None:
        rep.metric("stcc4.cal_temperature_degC", temperature, unit="degC",
                   label="Temperatur bei der Kalibrierung")
    rep.metric("stcc4.cal_ref_ppm", ref_ppm, unit="ppm", label="Referenzwert")

    rep.section("Forced Recalibration")
    fmt, names, size = spec.FRAMES["stcc4"]
    async with dev.stream(spec.STCC4_DATA) as stream:
        await dev.restart_run()
        stream.packets.clear()
        await dev.write(spec.STCC4_CFG, bytes([spec.STCC4_CALIBRATION, ref]))
        log(f"STCC4 misst {CAL_WAIT_S - 4:.0f} s und stellt sich dann auf {ref_ppm} ppm ein")
        t0 = time.monotonic()
        while time.monotonic() - t0 < CAL_WAIT_S:
            await asyncio.sleep(1.0)
        during = Capture(list(stream.packets), CAL_WAIT_S).frames(fmt, names, size)
        await dev.write(spec.STCC4_CFG, spec.interval_config(
            0x01, STCC4_INTERVAL_MS, spec.STCC4_MIN_INTERVAL_MS)[0])
        after_cap = await stream.capture(8.0, settle=4.0)
        await dev.write(spec.STCC4_CFG, bytes([0x00, 0x0A]))
    before = [f["co2"] for f in during if f["co2"]][-10:]
    after = [f["co2"] for f in after_cap.frames(fmt, names, size) if f["co2"]]
    before_mean = statistics.mean(before) if before else co2_before
    rep.metric("stcc4.cal_before_ppm", before_mean, unit="ppm", label="CO2 vor der Kalibrierung")
    if not rep.check("Messwerte nach der Kalibrierung", len(after) >= 3,
                     f"{len(after)} Werte"):
        return
    after_mean = statistics.mean(after)
    rep.metric("stcc4.cal_after_ppm", after_mean, unit="ppm", label="CO2 nach der Kalibrierung")
    if before_mean is not None:
        rep.metric("stcc4.cal_shift_ppm", after_mean - before_mean, unit="ppm",
                   label="Verschiebung durch die Kalibrierung")
    rep.near(f"CO2 liegt jetzt beim Referenzwert", after_mean, ref_ppm,
             tol_abs=CAL_TOLERANCE_PPM, tol_rel=0.0, unit=" ppm")


# -- one board ----------------------------------------------------------------
async def check_board(target, opts, log=print, progress=None, mode="full",
                      force_cal=False, store_path=STORE, run_id=None):
    """Check one board.

    target: {"address": ...} or {"name": "A19"}
    mode:   "full" - calibration if the condition holds, then all checks
            "cal"  - only measure the temperature and calibrate if it holds,
                     followed by a fresh BMP/HDC/STCC4 test
    Returns {"label", "address", "name", "status", "problem", "calibration"}:
    status PASS/WARN/FAIL, SKIP (not a phyphox:mini) or None (nothing done).
    """
    progress = progress or (lambda phase: None)
    run_id = run_id or store.new_run_id()
    result = {"label": target.get("name") or target.get("address"),
              "address": target.get("address"), "name": target.get("name"),
              "status": None, "problem": None, "calibration": None}
    statuses = []
    state = {"ident": None}
    for attempt in (1, 2):
        progress("Verbinden" if attempt == 1 else "Verbinden (2. Versuch)")
        dev = HwDevice(address=target.get("address"),
                       board=None if target.get("address") else target.get("name"),
                       name_prefix=opts.name_prefix, scan_timeout=opts.scan_timeout,
                       attempts=2, log=log, conn_params=SESSION_CONN)
        try:
            async with dev:
                await _run_phases(dev, opts, log, progress, mode, force_cal, store_path,
                                  run_id, result, statuses, state)
            break
        except asyncio.CancelledError:
            raise
        except Exception as exc:                  # noqa: BLE001
            result["problem"] = f"{type(exc).__name__}: {exc}"
            log(f"Abbruch: {result['problem']}")
            if state["ident"] is None and attempt == 1:
                result["problem"] = None
                await asyncio.sleep(2.0)
                continue                          # never got connected: once more
            statuses.append("FAIL")
            if mode == "full" and (state["ident"] or target.get("address")):
                # stored, so the board shows up as failed instead of being
                # tried again and again in continuous mode
                ident = state["ident"] or (target["address"], target.get("name"), None)
                rep = LogReport("hw-device", log)
                rep.section("Verbindung")
                rep.check("Test ohne Verbindungsabbruch", False, result["problem"])
                save(rep, ident, run_id, store_path)
            break

    if statuses:
        result["status"] = ("FAIL" if "FAIL" in statuses else
                            "WARN" if "WARN" in statuses else "PASS")
    return result


async def _run_phases(dev, opts, log, progress, mode, force_cal, store_path, run_id,
                      result, statuses, state):
    """Everything that happens while connected. Saves each test as soon as it
    is done, so a dropped connection keeps what was measured so far.

    The CO2 calibration comes before the sensor tests, so the STCC4 test
    already sees the calibrated sensor instead of warning about a reading
    that is too low."""
    ident = await identify(dev)
    state["ident"] = ident
    result.update(address=ident[0], name=ident[1], firmware=ident[2],
                  label=f"{ident[1] or '?'} ({ident[0]})")
    missing = [c for c in (spec.RUN_CONTROL, spec.LSM_CFG) if not dev.has_char(c)]
    if missing:
        result.update(status="SKIP", problem="keine phyphox:mini-Firmware")
        return
    log(f"Board {result['label']}, Firmware {ident[2]}")
    already = ident[0] in calibrated_ids(load(store_path))

    def finish(rep):
        save(rep, ident, run_id, store_path)
        statuses.append(rep.status())

    if mode == "full":
        progress("Geraet")
        rep = LogReport("hw-device", log)
        phase_device(dev, rep, ident[2])
        await phase_battery(dev, rep)
        finish(rep)

    # -- calibration first ----------------------------------------------------
    probe = None
    if force_cal or opts.cal_enabled:
        progress("Vormessung: Temperatur und CO2")
        probe = await phase_probe(dev)
        t, ppm = probe["temperature"], probe["co2"]
        log("Vormessung: " + ("-" if t is None else f"{t:.2f} degC")
            + f" ({probe['source'] or '-'}), CO2 "
            + ("-" if ppm is None else f"{ppm:.0f} ppm") + f" aus {probe['co2_n']} Werten")
    temperature = probe["temperature"] if probe else None
    do_cal, reason = calibration_decision(opts, temperature, probe["co2_n"] if probe else 0,
                                          already, force_cal)
    cal = result["calibration"] = {"done": False, "reason": reason, "temperature": temperature}
    log(f"CO2-Kalibrierung: {'ja' if do_cal else 'nein'} - {reason}")
    if do_cal:
        progress(f"CO2-Kalibrierung (~{CAL_WAIT_S + 12:.0f} s)")
        rep = LogReport(CAL_TEST, log)
        await phase_calibration(dev, rep, opts, temperature, probe["co2"], reason, log)
        finish(rep)
        cal.update(done=True, status=rep.status(),
                   after=(rep.metrics.get("stcc4.cal_after_ppm") or {}).get("value"))

    # -- sensor tests ---------------------------------------------------------
    # after a calibration-only visit too, so the STCC4 result is up to date
    if mode == "full" or cal["done"]:
        progress("BMP581, HDC1080, STCC4")
        env_reps = {n: LogReport(n, log) for n in ("hw-bmp581", "hw-hdc1080", "hw-stcc4")}
        await phase_env(dev, env_reps)
        rep = env_reps["hw-stcc4"]
        rep.section("Kalibrierung")
        rep.info("CO2-Kalibrierung",
                 f"vor diesem Test ausgefuehrt ({cal['status']})" if cal["done"]
                 else f"nicht ausgefuehrt: {reason}")
        for rep in env_reps.values():
            finish(rep)

    if mode == "full":
        progress("LSM6DSR")
        rep = LogReport("hw-lsm6dsr", log)
        await phase_lsm(dev, rep)
        finish(rep)

    if mode == "full" and opts.flash:
        progress("Flash-Speicher (Datenlogger)")
        rep = LogReport("hw-flash", log)
        try:
            await phase_flash(dev, rep, log)
        except Exception as exc:                  # noqa: BLE001
            rep.check("Flash-Test ohne Ausnahme", False, f"{type(exc).__name__}: {exc}")
        finish(rep)
    try:
        await dev.all_sensors_off()
    except Exception:                             # noqa: BLE001
        pass


# -- scanning -----------------------------------------------------------------
async def scan(seconds, prefix="phyphox:mini", want=None):
    """{address: {"address", "name", "rssi"}} of every board seen. With
    `want` (a set of names) the scan ends as soon as all of them showed up."""
    found = {}
    done = asyncio.Event()

    def seen(d, a):
        name = (a.local_name or d.name or "").strip()
        if not name.startswith(prefix):
            return
        found[d.address] = {"address": d.address, "name": store.short_name(name),
                            "rssi": a.rssi}
        if want and want <= {f["name"] for f in found.values()}:
            done.set()

    async with BleakScanner(detection_callback=seen):
        try:
            await asyncio.wait_for(done.wait(), seconds)
        except asyncio.TimeoutError:
            pass
    return found


# -- outputs ------------------------------------------------------------------
SUMMARY_COLUMNS = [
    ("device.battery_pct", "Batterie %"), ("device.rssi_dbm", "RSSI dBm"),
    ("bmp.pressure_mean", "Druck hPa"), ("bmp.temperature_mean", "T BMP degC"),
    ("hdc.temperature_mean", "T HDC degC"), ("hdc.humidity_mean", "Feuchte %"),
    ("stcc4.co2_mean_ppm", "CO2 ppm"), ("lsm.acc_offset_mg", "Acc-Offset mg"),
    ("lsm.gyr_bias_x_dps", "Gyro-Bias X"), ("lsm.gyr_bias_y_dps", "Gyro-Bias Y"),
    ("lsm.gyr_bias_z_dps", "Gyro-Bias Z"), ("lsm.acc_rate_hz", "LSM Rate Hz"),
    ("stcc4.cal_after_ppm", "CO2 nach Kalibr. ppm"),
]


def summaries(records):
    """One dict per board from its latest record of each test."""
    out = {}
    for rec in sorted(records, key=lambda r: r.get("ts") or ""):
        bid = rec.get("board_id")
        if not bid:
            continue
        b = out.setdefault(bid, {"id": bid, "name": None, "firmware": None, "last": None,
                                 "tests": {}, "values": {}, "calibrated": None,
                                 "problems": {}})
        b["name"] = rec.get("board_name") or b["name"]
        b["firmware"] = rec.get("firmware") or b["firmware"]
        b["last"] = rec.get("ts")
        test = rec.get("test")
        c = rec.get("counts") or {}
        st = "FAIL" if c.get("FAIL") else "WARN" if c.get("WARN") else "PASS"
        b["tests"][test] = st
        b["problems"][test] = [f"{e.get('title')}: {e.get('detail')}"
                               for e in rec.get("checks") or []
                               if e.get("verdict") in ("FAIL", "WARN")]
        for key, m in (rec.get("metrics") or {}).items():
            if isinstance(m, dict) and m.get("value") is not None:
                b["values"][key] = m["value"]
        if test == CAL_TEST:
            b["calibrated"] = {"ts": rec.get("ts"), "status": st,
                               "after": (rec.get("metrics") or {}).get(
                                   "stcc4.cal_after_ppm", {}).get("value")}
    for b in out.values():
        sts = set(b["tests"].values())
        b["status"] = "FAIL" if "FAIL" in sts else "WARN" if "WARN" in sts else "PASS"
    return sorted(out.values(), key=lambda b: b["name"] or b["id"])


def write_summary_csv(records, path=SUMMARY_CSV):
    """Semicolons and decimal commas, so a German Excel opens it as is."""
    def num(v):
        return "" if v is None else f"{v:.4g}".replace(".", ",")

    rows = summaries(records)
    with open(path, "w", encoding="utf-8-sig", newline="") as f:
        w = csv.writer(f, delimiter=";")
        w.writerow(["Board", "Adresse", "Firmware", "letzter Test", "Ergebnis"]
                   + TESTS + [label for _, label in SUMMARY_COLUMNS]
                   + ["kalibriert am", "Probleme"])
        for b in rows:
            problems = [p for t in TESTS for p in b["problems"].get(t, [])]
            w.writerow([b["name"], b["id"], b["firmware"], b["last"], b["status"]]
                       + [b["tests"].get(t, "") for t in TESTS]
                       + [num(b["values"].get(k)) for k, _ in SUMMARY_COLUMNS]
                       + [(b["calibrated"] or {}).get("ts", ""), " | ".join(problems)])
    return path


def write_outputs(store_path=STORE):
    records = load(store_path)
    if not records:
        return None
    write_summary_csv(records, os.path.join(os.path.dirname(store_path), "hwcheck_summary.csv"))
    return make_report.write_report(store_path,
                                    os.path.join(os.path.dirname(store_path),
                                                 "hwcheck_report.html"),
                                    title=REPORT_TITLE)


# -- command line -------------------------------------------------------------
def build_args(argv=None):
    p = argparse.ArgumentParser(prog="hwcheck", description=__doc__.split("\n\n")[0])
    sel = p.add_mutually_exclusive_group()
    sel.add_argument("--board", help="ein Board, z.B. A19")
    sel.add_argument("--address", help="ein Board ueber die BLE-Adresse")
    sel.add_argument("--boards", help="Liste, z.B. 'A19, A20-A25, B03'")
    sel.add_argument("--all", action="store_true", help="alle Boards in Reichweite")
    sel.add_argument("--report", action="store_true", help="nur Report und CSV erzeugen")
    p.add_argument("--untested", action="store_true",
                   help="mit --all: nur Boards, die noch nie geprueft wurden")
    p.add_argument("--scan-seconds", type=float, default=DEFAULT_SETTINGS["scan_seconds"])
    p.add_argument("--scan-timeout", type=float, default=20.0,
                   help="Suchdauer je Verbindungsversuch")
    p.add_argument("--name-prefix", default="phyphox:mini")
    p.add_argument("--no-flash", dest="flash", action="store_false",
                   help="Flash-Test auslassen (spart ~25 s je Board)")
    p.add_argument("--calibrate-if", metavar="TMIN,TMAX",
                   help="CO2 vor den Tests kalibrieren, wenn die Temperatur in diesem "
                        "Bereich liegt; negative Werte als --calibrate-if=-5,2")
    p.add_argument("--ref-ppm", type=float, default=DEFAULT_SETTINGS["cal_ref_ppm"],
                   help="CO2-Referenzwert der Frischluft (Standard 420 ppm)")
    p.add_argument("--cal-again", action="store_true",
                   help="auch bereits kalibrierte Boards erneut kalibrieren")
    p.add_argument("--store", default=STORE)
    args = p.parse_args(argv)
    if not (args.board or args.address or args.boards or args.all or args.report):
        p.error("--board, --address, --boards, --all oder --report angeben")
    return args


def options_from_args(args):
    opts = dict(DEFAULT_SETTINGS)
    opts.update(flash=args.flash, cal_ref_ppm=args.ref_ppm, cal_again=args.cal_again,
                name_prefix=args.name_prefix, scan_timeout=args.scan_timeout)
    if args.calibrate_if:
        lo, hi = (float(x) for x in args.calibrate_if.split(","))
        opts.update(cal_enabled=True, cal_t_min=lo, cal_t_max=hi)
    return SimpleNamespace(**opts)


async def main_async(args):
    if args.report:
        return 0 if write_outputs(args.store) else 1
    opts = options_from_args(args)
    log = lambda *a: print(*a, file=sys.stderr, flush=True)   # noqa: E731
    run_id = store.new_run_id()

    if args.board or args.address:
        targets = [{"name": args.board, "address": args.address}]
    else:
        want = set(parse_board_list(args.boards)) if args.boards else None
        log(f"Suche bis zu {args.scan_seconds:.0f} s ...")
        found = await scan(args.scan_seconds, args.name_prefix, want)
        boards = sorted(found.values(), key=lambda b: b["name"])
        if want:
            missing = sorted(want - {b["name"] for b in boards})
            boards = [b for b in boards if b["name"] in want]
            if missing:
                log(f"nicht gefunden: {', '.join(missing)}")
        if args.untested:
            done = tested_ids(load(args.store))
            boards = [b for b in boards if b["address"] not in done]
        log(f"{len(boards)} Boards: " + ", ".join(b["name"] for b in boards))
        targets = [{"name": b["name"], "address": b["address"]} for b in boards]

    results = []
    for i, target in enumerate(targets, 1):
        log(f"\n{'#' * 60}\n## {i}/{len(targets)}: {target['name'] or target['address']}")
        t0 = time.time()
        res = await check_board(target, opts, log, store_path=args.store, run_id=run_id)
        res["duration"] = time.time() - t0
        results.append(res)

    log(f"\n{'=' * 60}\nErgebnis")
    for r in results:
        cal = r.get("calibration") or {}
        cal_text = (f", kalibriert ({cal.get('status')})" if cal.get("done") else "")
        log(f"  [{r['status'] or '----':>4}] {r['label']}  {r.get('duration', 0):.0f} s"
            f"{cal_text}{'  ' + r['problem'] if r['problem'] else ''}")
    out = write_outputs(args.store)
    if out:
        log(f"Report: {out}")
    return 1 if any(r["status"] in ("FAIL", None) for r in results) else 0


def main():
    return asyncio.run(main_async(build_args()))


if __name__ == "__main__":
    sys.exit(main())
