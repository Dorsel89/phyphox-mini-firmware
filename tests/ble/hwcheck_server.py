#!/usr/bin/env python3
"""Local web page that drives hwcheck.py.

    python hwcheck_server.py               # opens http://127.0.0.1:8765/
    python hwcheck_server.py --port 8800 --no-browser

The page can search for boards that were never checked and test them, test
a list of boards (A19, A20-A25), test every board in range, run a single
board again and calibrate the CO2 sensor of a board. In continuous mode it
keeps scanning, so new boards can simply be put on the window sill: each one
is tested once, and if the calibration is switched on, calibrated as soon as
its temperature lies in the configured range.

Only one board is handled at a time. The BLE work runs in the asyncio loop
of the main thread, the HTTP server in a thread of its own; the handlers
hand everything over to the loop, so all state lives in one place.
The server only listens on 127.0.0.1.
"""
import argparse
import asyncio
import collections
import concurrent.futures
import json
import os
import sys
import threading
import time
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from types import SimpleNamespace
from urllib.parse import parse_qs, urlparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import hwcheck                                                     # noqa: E402

UI_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "hwcheck_ui.html")
NAME_PREFIX = "phyphox:mini"


class Controller:
    def __init__(self, loop, store_path):
        self.loop = loop
        self.store_path = store_path
        self.settings_path = os.path.join(os.path.dirname(store_path), "hwcheck_settings.json")
        self.settings = self._load_settings()
        self.boot = f"{time.time():.0f}"
        self.log_lines = collections.deque(maxlen=3000)
        self.seq = 0
        self.queue = []
        self.current = None
        self.auto = False
        self.task = None
        self.current_job = None
        self.wake = asyncio.Event()
        self.version = 0          # bumps after every job, the page then reloads the table
        self.seen = {}            # address -> what the last scan saw
        self.notes = {}           # address -> last outcome that is not in the store
        self.cal_checked = {}     # address -> when the calibration condition was checked
        self.skipped = set()      # addresses without phyphox:mini firmware
        self._cache = (None, [])

    # -- plumbing ----------------------------------------------------------
    def call(self, fn, *args):
        """Run fn in the loop thread and wait for its result (HTTP thread)."""
        fut = concurrent.futures.Future()

        def run():
            try:
                fut.set_result(fn(*args))
            except Exception as exc:              # noqa: BLE001
                fut.set_exception(exc)
        self.loop.call_soon_threadsafe(run)
        return fut.result(timeout=10)

    def log(self, *parts):
        text = " ".join(str(p) for p in parts)
        stamp = time.strftime("%H:%M:%S")
        for line in text.split("\n"):
            self.seq += 1
            self.log_lines.append((self.seq, stamp, line))
        print(text, file=sys.stderr, flush=True)

    def records(self):
        try:
            mtime = os.path.getmtime(self.store_path)
        except OSError:
            return []
        if self._cache[0] != mtime:
            self._cache = (mtime, hwcheck.load(self.store_path))
        return self._cache[1]

    def _load_settings(self):
        settings = dict(hwcheck.DEFAULT_SETTINGS)
        try:
            with open(self.settings_path, encoding="utf-8") as f:
                stored = json.load(f)
            settings.update({k: v for k, v in stored.items() if k in settings})
        except (OSError, ValueError):
            pass
        return settings

    def options(self):
        return SimpleNamespace(**self.settings, name_prefix=NAME_PREFIX, scan_timeout=20.0)

    # -- what the page reads -----------------------------------------------
    def state(self, after, boot):
        if boot != self.boot:
            after = 0                             # server restarted, send the whole log
        cur = dict(self.current) if self.current else None
        return {"boot": self.boot, "now": time.time(), "busy": self.task is not None,
                "current": cur, "auto": self.auto, "settings": self.settings,
                "queue": [self.job_label(j) for j in self.queue],
                "version": self.version, "seq": self.seq,
                "log": [line for line in self.log_lines if line[0] > after][-800:]}

    def boards(self):
        rows = {b["id"]: b for b in hwcheck.summaries(self.records())}
        for addr, seen in self.seen.items():
            row = rows.setdefault(addr, {"id": addr, "name": seen["name"], "status": None,
                                         "tests": {}, "values": {}, "calibrated": None,
                                         "problems": {}, "firmware": None, "last": None})
            row["rssi_scan"], row["seen"] = seen["rssi"], seen["seen"]
        for addr, note in self.notes.items():
            if addr in rows:
                rows[addr]["note"] = note
        for addr in self.skipped:
            if addr in rows:
                rows[addr]["skipped"] = True
        return sorted(rows.values(), key=lambda b: (b["name"] or "", b["id"]))

    @staticmethod
    def job_label(job):
        if job["kind"] == "scan":
            return {"untested": "Suche: neue Boards", "all": "Suche: alle Boards",
                    "list": f"Suche: {', '.join(job.get('names') or [])}"}[job["mode"]]
        what = {"full": "Test", "cal": "Kalibrierung"}[job["mode"]]
        return f"{what} {job.get('name') or job['address']}"

    # -- what the page asks for --------------------------------------------
    def enqueue(self, job):
        for j in self.queue + ([self.current_job] if self.task else []):
            if j and j.get("kind") == "board" == job.get("kind") \
                    and j.get("address") == job.get("address") and j.get("mode") == job.get("mode"):
                return False
        self.queue.append(job)
        self.wake.set()
        return True

    def act_scan(self, data):
        mode = data.get("mode", "untested")
        if mode == "list":
            names = hwcheck.parse_board_list(data.get("names", ""))
            if not names:
                return {"ok": False, "message": "keine Boardnummern erkannt"}
            self.enqueue({"kind": "scan", "mode": "list", "names": names})
            return {"ok": True, "message": f"suche {len(names)} Boards: {', '.join(names)}"}
        self.enqueue({"kind": "scan", "mode": mode})
        return {"ok": True, "message": "Suche eingeplant"}

    def act_board(self, data):
        if not data.get("address"):
            return {"ok": False, "message": "keine Adresse"}
        job = {"kind": "board", "address": data["address"], "name": data.get("name"),
               "mode": data.get("mode", "full"), "force": bool(data.get("force"))}
        self.skipped.discard(job["address"])
        if not self.enqueue(job):
            return {"ok": False, "message": "ist schon eingeplant"}
        return {"ok": True, "message": f"{self.job_label(job)} eingeplant"}

    def act_auto(self, data):
        self.auto = bool(data.get("on"))
        self.wake.set()
        self.log(f"Dauerbetrieb {'an' if self.auto else 'aus'}")
        return {"ok": True, "message": f"Dauerbetrieb {'an' if self.auto else 'aus'}"}

    def act_stop(self, data):
        self.auto = False
        dropped = len(self.queue)
        self.queue.clear()
        if self.task:
            self.task.cancel()
        self.wake.set()
        self.log(f"Stopp: laufender Auftrag abgebrochen, {dropped} eingeplante verworfen")
        return {"ok": True, "message": "gestoppt"}

    def act_settings(self, data):
        for key, default in hwcheck.DEFAULT_SETTINGS.items():
            if key not in data:
                continue
            try:
                value = bool(data[key]) if isinstance(default, bool) else float(data[key])
            except (TypeError, ValueError):
                return {"ok": False, "message": f"ungueltiger Wert fuer {key}"}
            self.settings[key] = value
        if self.settings["cal_t_min"] > self.settings["cal_t_max"]:
            self.settings["cal_t_min"], self.settings["cal_t_max"] = \
                self.settings["cal_t_max"], self.settings["cal_t_min"]
        try:
            with open(self.settings_path, "w", encoding="utf-8") as f:
                json.dump(self.settings, f, indent=2)
        except OSError as exc:
            self.log(f"Einstellungen nicht gespeichert: {exc}")
        return {"ok": True, "message": "gespeichert"}

    # -- the worker --------------------------------------------------------
    async def pause(self, seconds):
        self.wake.clear()
        try:
            await asyncio.wait_for(self.wake.wait(), seconds)
        except asyncio.TimeoutError:
            pass

    async def worker(self):
        while True:
            if not self.queue:
                if self.auto:
                    self.queue.append({"kind": "scan", "mode": "untested", "auto": True})
                else:
                    self.wake.clear()
                    await self.wake.wait()
                    continue
            job = self.queue.pop(0)
            self.current_job = job
            self.task = asyncio.ensure_future(
                self.run_scan(job) if job["kind"] == "scan" else self.run_board(job))
            try:
                await self.task
            except asyncio.CancelledError:
                self.log("abgebrochen")
            except Exception as exc:              # noqa: BLE001
                self.log(f"Fehler: {type(exc).__name__}: {exc}")
            finally:
                self.task = None
                self.current = None
                self.current_job = None
                self.version += 1

    async def run_scan(self, job):
        s = self.settings
        want = set(job.get("names") or []) or None
        seconds = float(s["scan_seconds"]) if not want else max(float(s["scan_seconds"]), 45.0)
        self.current = {"label": self.job_label(job), "phase": f"bis zu {seconds:.0f} s",
                        "started": time.time()}
        self.log(f"Suche bis zu {seconds:.0f} s nach {NAME_PREFIX} ...")
        found = await hwcheck.scan(seconds, NAME_PREFIX, want)
        now = time.time()
        for addr, board in found.items():
            self.seen[addr] = {**board, "seen": now}
        self.version += 1

        boards = sorted(found.values(), key=lambda b: b["name"])
        if want:
            missing = sorted(want - {b["name"] for b in boards})
            boards = [b for b in boards if b["name"] in want]
            if missing:
                self.log(f"nicht gefunden: {', '.join(missing)}")
        records = self.records()
        tested, calibrated = hwcheck.tested_ids(records), hwcheck.calibrated_ids(records)
        jobs = []
        for b in boards:
            addr = b["address"]
            if addr in self.skipped:
                continue
            if job["mode"] in ("all", "list") or addr not in tested:
                jobs.append({"kind": "board", "address": addr, "name": b["name"], "mode": "full"})
            elif (s["cal_enabled"] and addr not in calibrated
                  and now - self.cal_checked.get(addr, 0) > s["cal_retry_min"] * 60):
                jobs.append({"kind": "board", "address": addr, "name": b["name"], "mode": "cal"})
        n_test = sum(1 for j in jobs if j["mode"] == "full")
        self.log(f"{len(found)} Boards gesehen, {n_test} zu testen, "
                 f"{len(jobs) - n_test} Kalibrierung pruefen")
        for j in jobs:
            self.enqueue(j)
        if job.get("auto") and not jobs:
            self.current = {"label": "Dauerbetrieb", "phase": "warte auf neue Boards",
                            "started": time.time()}
            await self.pause(float(s["auto_pause_s"]))

    async def run_board(self, job):
        addr = job["address"]
        self.current = {"label": self.job_label(job), "phase": "Verbinden",
                        "started": time.time()}
        self.log(f"\n{'#' * 50}\n## {self.job_label(job)}")

        def progress(phase):
            if self.current:
                self.current["phase"] = phase
        t0 = time.time()
        res = await hwcheck.check_board({"address": addr, "name": job.get("name")},
                                        self.options(), self.log, progress, mode=job["mode"],
                                        force_cal=job.get("force", False),
                                        store_path=self.store_path)
        self.cal_checked[addr] = time.time()
        if res["status"] == "SKIP":
            self.skipped.add(addr)
        cal = res.get("calibration") or {}
        if res["problem"]:
            note = res["problem"]
        elif cal.get("done"):
            note = f"kalibriert: {cal.get('status')}"
        else:
            note = f"Kalibrierung nicht ausgefuehrt: {cal.get('reason', '-')}"
        self.notes[addr] = {"text": note, "ts": time.time()}
        self.log(f"== {res['label']}: {res['status'] or 'nichts getestet'} "
                 f"in {time.time() - t0:.0f} s - {note}")


class Handler(BaseHTTPRequestHandler):
    ctl = None
    report_lock = threading.Lock()

    def log_message(self, *args):
        pass

    def _send(self, code, body, ctype, extra=None):
        data = body.encode("utf-8") if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(data)

    def _json(self, obj, code=200):
        self._send(code, json.dumps(obj, ensure_ascii=False), "application/json; charset=utf-8")

    def _outputs(self):
        """Report and CSV, rebuilt only when the store changed."""
        store_path = self.ctl.store_path
        report = os.path.join(os.path.dirname(store_path), "hwcheck_report.html")
        with self.report_lock:
            stale = (not os.path.exists(report) or not os.path.exists(store_path)
                     or os.path.getmtime(report) < os.path.getmtime(store_path))
            if stale and os.path.exists(store_path):
                hwcheck.write_outputs(store_path)
        return report, os.path.join(os.path.dirname(store_path), "hwcheck_summary.csv")

    def do_GET(self):
        url = urlparse(self.path)
        q = parse_qs(url.query)
        try:
            if url.path in ("/", "/index.html"):
                with open(UI_FILE, encoding="utf-8") as f:
                    self._send(200, f.read(), "text/html; charset=utf-8")
            elif url.path == "/api/state":
                after = int((q.get("after") or ["0"])[0])
                boot = (q.get("boot") or [""])[0]
                self._json(self.ctl.call(self.ctl.state, after, boot))
            elif url.path == "/api/boards":
                self._json(self.ctl.call(self.ctl.boards))
            elif url.path == "/report":
                report, _ = self._outputs()
                if not os.path.exists(report):
                    self._send(404, "Noch keine Messwerte.", "text/plain; charset=utf-8")
                    return
                with open(report, encoding="utf-8") as f:
                    self._send(200, f.read(), "text/html; charset=utf-8")
            elif url.path == "/summary.csv":
                _, csv_path = self._outputs()
                if not os.path.exists(csv_path):
                    self._send(404, "Noch keine Messwerte.", "text/plain; charset=utf-8")
                    return
                with open(csv_path, "rb") as f:
                    self._send(200, f.read(), "text/csv; charset=utf-8",
                               {"Content-Disposition": "attachment; filename=hwcheck_summary.csv"})
            else:
                self._send(404, "nicht gefunden", "text/plain; charset=utf-8")
        except Exception as exc:                  # noqa: BLE001
            self._send(500, f"{type(exc).__name__}: {exc}", "text/plain; charset=utf-8")

    def do_POST(self):
        routes = {"/api/scan": "act_scan", "/api/board": "act_board", "/api/auto": "act_auto",
                  "/api/stop": "act_stop", "/api/settings": "act_settings"}
        name = routes.get(urlparse(self.path).path)
        if not name:
            self._send(404, "nicht gefunden", "text/plain; charset=utf-8")
            return
        try:
            length = int(self.headers.get("Content-Length") or 0)
            data = json.loads(self.rfile.read(length) or b"{}")
            self._json(self.ctl.call(getattr(self.ctl, name), data))
        except Exception as exc:                  # noqa: BLE001
            self._json({"ok": False, "message": f"{type(exc).__name__}: {exc}"}, 500)


async def amain(args):
    ctl = Controller(asyncio.get_running_loop(), args.store)
    Handler.ctl = ctl
    httpd = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{args.port}/"
    ctl.log(f"Steuerseite: {url}  (Beenden mit Strg+C)")
    if not args.no_browser:
        webbrowser.open(url)
    try:
        await ctl.worker()
    finally:
        httpd.shutdown()


def main():
    p = argparse.ArgumentParser(prog="hwcheck_server")
    p.add_argument("--port", type=int, default=8765)
    p.add_argument("--no-browser", action="store_true", help="Browser nicht selbst oeffnen")
    p.add_argument("--store", default=hwcheck.STORE)
    args = p.parse_args()
    try:
        asyncio.run(amain(args))
    except KeyboardInterrupt:
        print("beendet", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
