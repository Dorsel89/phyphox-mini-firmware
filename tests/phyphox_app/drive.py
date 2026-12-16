"""Drive phyphox on the phone via adb: load experiment, pick board, measure, collect values."""
import json, os, re, subprocess, sys, time
from PIL import Image
import io

ADB = os.path.expandvars(r"%LOCALAPPDATA%\Android\Sdk\platform-tools\adb.exe")
OUT = os.path.dirname(os.path.abspath(__file__))
PKG = "de.rwth_aachen.phyphox"
BOARD = "phyphox:mini A50"


def adb(*a, binary=False, timeout=30):
    r = subprocess.run([ADB, *a], capture_output=True, timeout=timeout)
    return r.stdout if binary else r.stdout.decode("utf-8", "replace")


def nodes():
    for _ in range(8):
        adb("shell", "rm", "-f", "/sdcard/ui.xml")
        adb("shell", "uiautomator", "dump", "/sdcard/ui.xml")
        x = adb("exec-out", "cat", "/sdcard/ui.xml")
        if "<hierarchy" in x:
            res = []
            for m in re.finditer(r"<node [^>]*>", x):
                n = m.group(0)
                g = lambda k: (re.search(k + r'="([^"]*)"', n) or [None, ""])[1]
                b = list(map(int, re.findall(r"\d+", g("bounds"))))
                res.append(dict(text=g("text"), desc=g("content-desc"),
                                rid=g("resource-id").split("/")[-1], b=b))
            return res
        time.sleep(0.5)
    return []


def tap(n):
    b = n["b"]
    adb("shell", "input", "tap", str((b[0] + b[2]) // 2), str((b[1] + b[3]) // 2))


def find(ns, text=None, desc=None, rid=None, contains=None):
    for n in ns:
        if text is not None and n["text"] != text: continue
        if desc is not None and n["desc"] != desc: continue
        if rid is not None and n["rid"] != rid: continue
        if contains is not None and contains not in n["text"]: continue
        return n
    return None


def shot(name):
    png = adb("exec-out", "screencap", "-p", binary=True)
    im = Image.open(io.BytesIO(png)).convert("RGB")
    im.resize((im.width // 2, im.height // 2)).save(os.path.join(OUT, name), quality=70)


def play(ns):
    return find(ns, rid="action_play") or find(ns, rid="playhint") or find(ns, desc="Start")


def texts(ns):
    return [n["text"] for n in ns if n["text"]]


def connect(timeout=90):
    """Handle dialogs until connected to BOARD. Returns (ok, log)."""
    log = []
    t0 = time.time()
    while time.time() - t0 < timeout:
        ns = nodes()
        if find(ns, text="In Sammlung speichern"):
            tap(find(ns, text="Abbrechen")); log.append("dismiss collection"); time.sleep(1); continue
        if find(ns, text="Datenschutz-Warnung") and find(ns, text="OK"):
            tap(find(ns, text="OK")); log.append("privacy ok"); time.sleep(1); continue
        if find(ns, text="nochmal versuchen"):
            tap(find(ns, text="nochmal versuchen")); log.append("retry"); time.sleep(2); continue
        dev = [n for n in ns if n["text"] == BOARD and n["rid"] != "bluetooth_device_name"]
        if dev and find(ns, contains="Bitte wähle ein Gerät"):
            tap(dev[0]); log.append("pick board"); time.sleep(3); continue
        if find(ns, contains="Bitte wähle ein Gerät"):
            scroll_dir = -scroll_dir if 'scroll_dir' in dir() else 1
            y1, y2 = (1450, 850) if scroll_dir > 0 else (850, 1450)
            adb("shell", "input", "swipe", "540", str(y1), "540", str(y2), "300")
            time.sleep(1.5); continue
        if find(ns, contains="verbinden"):
            time.sleep(1.5); continue
        if "pick board" in log and play(ns) and not find(ns, text="Abbrechen"):
            log.append(f"ready after {time.time()-t0:.0f}s")
            return True, log
        # unknown state: note texts
        log.append(f"{time.time()-t0:.0f}s state: " + " | ".join(texts(ns))[:200])
        time.sleep(2)
    return False, log


def run(path, seconds=12, tag=None):
    tag = tag or os.path.splitext(os.path.basename(path))[0]
    res = dict(experiment=path)
    adb("shell", "am", "force-stop", PKG)
    time.sleep(1)
    adb("shell", "am", "start", "-a", "android.intent.action.VIEW",
        "-d", f"phyphox://127.0.0.1:8765/{path}", "-p", PKG)
    time.sleep(4)
    ok, log = connect()
    res["connect_log"] = log
    if not ok:
        shot(f"{tag}_FAIL.jpg"); res["status"] = "no connection"
        return res
    ns = nodes()
    p = play(ns)
    tap(p)
    time.sleep(seconds)
    tap(p)  # pause: same place
    time.sleep(1.5)
    ns = nodes()
    tabs = [n for n in ns if n["desc"] and n["b"][1] >= 330 and n["b"][3] <= 480]
    res["tabs"] = {}
    for i, t in enumerate(tabs or [None]):
        if t:
            tap(t); time.sleep(1.2)
        ns = nodes()
        name = t["desc"] if t else "main"
        res["tabs"][name] = [x for x in texts(ns) if x != name]
        shot(f"{tag}_{i}.jpg")
    res["status"] = "ran"
    return res


if __name__ == "__main__":
    secs = int(sys.argv[1])
    out = []
    for p in sys.argv[2:]:
        r = run(p, secs)
        print(json.dumps(r, ensure_ascii=False), flush=True)
        out.append(r)
    adb("shell", "am", "force-stop", PKG)
