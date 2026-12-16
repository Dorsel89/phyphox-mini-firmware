import json, os, sys, time
import drive
from drive import adb, nodes, tap, find, play, shot, texts, connect, PKG

def run(path, secs):
    tag = "fv_" + os.path.splitext(os.path.basename(path))[0]
    adb("shell", "am", "force-stop", PKG); time.sleep(1)
    adb("shell", "am", "start", "-a", "android.intent.action.VIEW",
        "-d", f"phyphox://127.0.0.1:8765/{path}", "-p", PKG)
    time.sleep(4)
    ok, log = connect()
    if not ok:
        shot(tag + "_FAIL.jpg"); return dict(experiment=path, status="no connection", log=log)
    ns = nodes()
    tab = find(ns, desc="2 Experiment") or next((n for n in ns if n["desc"].startswith("2 ")), None)
    if tab: tap(tab); time.sleep(1)
    dd = find(nodes(), contains="bitte ausw")
    if dd:
        icon = find(nodes(), desc="Drop-down-Menü anzeigen")
        tap(icon); time.sleep(1.2)
        adb("shell", "input", "tap", "540", str(dd["b"][3] + 168)); time.sleep(1.5)
        log.append("picked prediction")
    p = play(nodes()); tap(p); time.sleep(secs); tap(p); time.sleep(1.5)
    seen = []
    for i in range(6):
        ns = nodes()
        for t in texts(ns):
            if t not in seen: seen.append(t)
        shot(f"{tag}_s{i}.jpg")
        adb("shell", "input", "swipe", "540", "1900", "540", "700", "400"); time.sleep(1)
    return dict(experiment=path, status="ran", log=log, texts=seen)

for p in sys.argv[2:]:
    print(json.dumps(run(p, int(sys.argv[1])), ensure_ascii=False), flush=True)
adb("shell", "am", "force-stop", PKG)
