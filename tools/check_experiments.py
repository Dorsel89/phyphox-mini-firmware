#!/usr/bin/env python3
"""Check phyphox experiment files (*.phyphox) against phyfob-interface.yaml.

Reads the machine-readable BLE interface description of the phyphox:mini
firmware and verifies every Bluetooth declaration in every experiment:

  a. all characteristic UUIDs exist in the YAML,
  b. <config> hex strings decode against the config fields (allowed values,
     bit masks, ranges, trailing bytes), device settings (cddf1022) included,
  c. <output>/<input> byte offsets, sizes, types and "repeating" fit the data
     frame of the configured format,
  d. reports whether the experiment itself writes the run control.

Usage:
  check_experiments.py [--interface phyfob-interface.yaml] [--experiments DIR]
                       [--json report.json] [--strict]

Exit code 1 if an error was found (with --strict also for warnings),
2 if the interface file or the experiments folder cannot be read.
Dependencies: Python 3.10+, PyYAML.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

try:
    import yaml
except ImportError:  # pragma: no cover
    sys.exit("PyYAML is required: pip install pyyaml")

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent
SKIP_DIRS = {"Claude outputs"}

ERROR, WARN, INFO = "error", "warning", "info"

# BMP581 packing (frames per notification by pressure oversampling value).
# Informational table from the YAML (sensors.bmp581.data.frame.repetition.notes),
# which only has it as prose.
BMP_FRAMES_BY_OSR = {0: 10, 1: 6, 2: 4, 3: 3, 4: 2}  # >= 5: 1 frame


# ---------------------------------------------------------------------------
# small helpers
# ---------------------------------------------------------------------------
def hx(b: bytes) -> str:
    return b.hex().upper()


def short(uuid: str) -> str:
    """cddf1001-30f7-... -> cddf1001; standard 128 bit -> 0x2a19."""
    u = uuid.lower()
    if u.endswith("-0000-1000-8000-00805f9b34fb"):
        return "0x" + u[4:8]
    return u.split("-")[0]


def parse_type(t: str):
    """'float32le' -> (kind, size, signed, endian)."""
    m = re.fullmatch(r"(u?int|float)(\d+)(le|be)?", t)
    if not m:
        return None
    kind = "float" if m.group(1) == "float" else "int"
    return kind, int(m.group(2)) // 8, m.group(1) == "int", m.group(3) or "le"


def parse_conversion(name: str, length: int | None):
    """phyphox conversion name -> (kind, size, signed, endian) or None."""
    if name is None:
        return None
    if name == "singleByte":
        return "int", 1, False, "le"
    m = re.fullmatch(r"(u?int|float)(8|16|32|64)(Little|Big)?(Endian)?", name, re.I)
    if m:
        k = m.group(1).lower()
        endian = "be" if (m.group(3) or "").lower() == "big" else "le"
        return ("float" if k == "float" else "int"), int(m.group(2)) // 8, k == "int", endian
    return None


def num(s):
    try:
        return float(s)
    except (TypeError, ValueError):
        return None


class Findings:
    def __init__(self):
        self.items: list[dict] = []

    def add(self, level, msg, where=None):
        self.items.append({"level": level, "message": msg, "where": where})

    def count(self, level):
        return sum(1 for i in self.items if i["level"] == level)


# ---------------------------------------------------------------------------
# interface registry
# ---------------------------------------------------------------------------
class Interface:
    def __init__(self, y: dict):
        self.y = y
        self.types = {k: v["size"] for k, v in y["conventions"]["types"].items()}
        self.max_notif = y["device"]["connection"]["max_notification_payload_bytes"]
        self.chars: dict[str, dict] = {}
        self._build()

    def _add(self, uuid, **kw):
        self.chars[uuid.lower()] = kw

    def _build(self):
        for key, s in self.y["sensors"].items():
            label = s.get("label", key)
            part = s.get("part_number") or label
            if "data" in s:
                d = s["data"]
                self._add(d["characteristic"], role="data", sensor=key, title=f"{part} data",
                          props=d.get("properties", []), node=d)
            if "config" in s:
                c = s["config"]
                self._add(c["characteristic"], role="config", sensor=key,
                          title=f"{part if key != 'lsm6dsr_shared_config' else 'LSM6DSR'} config",
                          part="LSM6DSR" if key == "lsm6dsr_shared_config" else part,
                          props=c.get("properties", []), node=c)
        # LSM: nicer titles for the two data characteristics
        for key, t in (("lsm6dsr_accelerometer", "LSM6DSR acc data"), ("lsm6dsr_gyroscope", "LSM6DSR gyr data")):
            self.chars[self.y["sensors"][key]["data"]["characteristic"].lower()]["title"] = t
        ctl = self.y["control"]
        r = ctl["run"]
        self._add(r["characteristic"], role="run", sensor="run", title="run control",
                  props=r.get("properties", []), node=r)
        dl = ctl["datalog"]
        self._add(dl["data"]["characteristic"], role="datalog_data", sensor="datalog", title="datalog data",
                  props=dl["data"].get("properties", []), node=dl["data"])
        self._add(dl["config"]["characteristic"], role="datalog_config", sensor="datalog", title="datalog config",
                  props=dl["config"].get("properties", []), node=dl["config"])
        ds = ctl["device_settings"]
        self._add(ds["characteristic"], role="device_settings", sensor="device_settings",
                  title="device settings", props=ds.get("properties", []), node=ds)

    def lookup(self, uuid):
        return self.chars.get((uuid or "").strip().lower())

    # -- sizes ---------------------------------------------------------------
    def fsize(self, f):
        """Size of a field in bytes; with max_count the longest it can get."""
        return self.types[f["type"]] * f.get("max_count", 1)

    def fields_extent(self, fields):
        return max(f["offset"] + self.fsize(f) for f in fields)

    # -- data layouts -----------------------------------------------------------
    def data_layouts(self, entry, fmt=None):
        """List of layouts {name, header_size, header, frame_size, frame, variable}."""
        node = entry["node"]
        role = entry["role"]
        out = []

        def mk(name, hdr_node, frame_node):
            hdr = hdr_node["fields"] if hdr_node else []
            fr = frame_node["fields"]
            return {"name": name, "header_size": hdr_node["size_bytes"] if hdr_node else 0,
                    "header": hdr, "frame_size": frame_node["size_bytes"], "frame": fr, "variable": False}

        if role == "data" and "formats" in node:
            for fname, fn in node["formats"].items():
                if fmt is not None and fn["selector"]["value"] != fmt:
                    continue
                out.append(mk(fname, fn.get("header"), fn["frame"]))
        elif role == "data":
            out.append(mk("frame", None, node["frame"]))
        elif role == "datalog_data":
            rec = node["record"]
            fields = [{"name": "t", "offset": 0, "type": "int32le"}]
            for i, f in enumerate(sorted((f for f in rec["fields"] if "present_if_mask_bit" in f),
                                         key=lambda f: f["order"])):
                fields.append({"name": f["name"], "offset": 4 + 4 * i, "type": f["type"]})
            out.append({"name": "record (all mask bits set)", "header_size": 0, "header": [],
                        "frame_size": 4 + 4 * (len(fields) - 1), "frame": fields, "variable": True})
            mrec = node.get("motion_record")
            if mrec:
                mf = [{"name": "t", "offset": 0, "type": "float32le"}]
                for i, f in enumerate(sorted((f for f in mrec["fields"] if "present_if_sensor_bit" in f),
                                             key=lambda f: f["order"])):
                    mf.append({"name": f["name"], "offset": 4 + 4 * i, "type": f["type"]})
                out.append({"name": "motion record (both sensors)", "header_size": 0, "header": [],
                            "frame_size": 4 + 4 * (len(mf) - 1), "frame": mf, "variable": True})
        return out

    def read_layout(self, entry):
        """Layout of a readable config characteristic (datalog config read)."""
        f = entry["node"]["read"]["fields"]
        return {"name": "read", "header_size": 0, "header": [], "frame_size": self.fields_extent(f),
                "frame": f, "variable": False}

    # -- write layouts ----------------------------------------------------------------
    def write_fields(self, entry, cmd=None):
        role = entry["role"]
        node = entry["node"]
        if role == "config" or role == "run":
            return node["fields"]
        if role == "datalog_config":
            ms = node["write"].get("motion_start")
            if cmd == 0x05 and ms:
                # 0x05: byte 0 is the command, the rest is motion_start
                return node["write"]["fields"][:1] + ms["fields"]
            return node["write"]["fields"]
        if role == "device_settings":
            fl = [{"name": "command", "offset": 0, "type": "uint8"}]
            for c in node["commands"]:
                if cmd is not None and c["selector"]["value"] != cmd:
                    continue
                for f in c["fields"]:
                    fl.append(f)
            return fl
        return None


# ---------------------------------------------------------------------------
# value checks and config decoding
# ---------------------------------------------------------------------------
def fmt_val(v, size=1):
    return f"0x{v:0{2 * size}X}"


def check_field_value(iface: Interface, f: dict, v: int, ctx: dict, finds: list, name_prefix=""):
    """Validate one decoded field value. Returns text. finds: list of (level,msg)."""
    name = f["name"]
    size = iface.fsize(f)
    label = f.get("label", name)
    if "values" in f:
        for e in f["values"]:
            if e["value"] == v:
                if e.get("status") == "legacy":
                    finds.append((WARN, f"{name_prefix}{name}={fmt_val(v, size)} ({e['label']}) is a legacy value"))
                if e.get("implemented") is False:
                    finds.append((WARN, f"{name_prefix}{name}={fmt_val(v, size)} ({e['label']}) is not implemented in the firmware"))
                return e["label"]
        allowed = ", ".join(f"{fmt_val(e['value'], size)}={e['label']}" for e in f["values"])
        finds.append((ERROR, f"{name_prefix}{name}={fmt_val(v, size)} not allowed (allowed: {allowed})"))
        return f"invalid ({fmt_val(v, size)})"
    if "bits" in f:
        allmask = 0
        names = []
        for b in f["bits"]:
            allmask |= b["mask"]
            if v & b["mask"]:
                names.append(b["label"])
        if v & ~allmask:
            finds.append((ERROR, f"{name_prefix}{name}={fmt_val(v, size)} has undefined bits "
                                 f"{fmt_val(v & ~allmask, size)} (defined: {fmt_val(allmask, size)})"))
        return "+".join(names) if names else "none"
    if "minimum" in f:
        fmt = ctx.get("format")
        mx = f.get("maximum_by_format", {}).get(fmt) if fmt is not None else None
        if v < f["minimum"]:
            finds.append((ERROR, f"{name_prefix}{name}={v} below minimum {f['minimum']}"))
        elif mx is not None and v > mx:
            finds.append((ERROR, f"{name_prefix}{name}={v} above maximum {mx} for format {fmt}"))
        elif mx is None and fmt is None and "maximum_by_format" in f:
            mx_all = max(f["maximum_by_format"].values())
            if v > mx_all:
                finds.append((ERROR, f"{name_prefix}{name}={v} above maximum {mx_all}"))
        return str(v)
    if "encoding" in f:
        ms = v * f["encoding"]["multiply_by"]
        mn, mxx = f.get("minimum_ms"), f.get("maximum_ms")
        if mn is not None and ms < mn:
            finds.append((WARN, f"{name_prefix}{name}={v} -> {ms} ms is below the minimum {mn} ms (firmware clamps to {mn} ms)"))
        if mxx is not None and ms > mxx:
            finds.append((ERROR, f"{name_prefix}{name}={v} -> {ms} ms above maximum {mxx} ms"))
        return f"{ms} ms"
    return str(v)


def decode_fields(iface, fields, data: bytes, finds, ctx_extra=None):
    """Decode data against fields; return (parts dict name->text, vals dict)."""
    vals: dict = {}
    parts: dict = {}
    covered = 0
    for f in fields:
        size = iface.fsize(f)
        off = f["offset"]
        covered = max(covered, off + size)
        if off + size > len(data):
            finds.append((WARN, f"field {f['name']} (byte {off}) is missing: only {len(data)} byte(s) written"))
            continue
        v = int.from_bytes(data[off:off + size], "little", signed=f["type"].startswith("int"))
        vals[f["name"]] = v
        alt = f.get("alternate_meaning")
        if alt and vals.get(alt["when"]["field"]) == alt["when"]["value"]:
            mult = alt["encoding"]["multiply_by"]
            parts[f["name"]] = f"{alt['label']} {v * mult} {alt['encoding']['unit']}"
            continue
        parts[f["name"]] = check_field_value(iface, f, v, vals, finds)
    if len(data) > covered:
        tail = data[covered:]
        finds.append((WARN, f"trailing byte(s) beyond the described fields: offset {covered}: {hx(tail)}"))
    return parts, vals


def summarize_config(entry, fields, parts, vals):
    if entry["sensor"] == "lsm6dsr_shared_config":
        seg = [parts.get("enable", "?")]
        seg.append(parts.get("rate", "?"))
        seg.append(parts.get("range_acc", "?"))
        seg.append(parts.get("range_gyr", "?"))
        fm = vals.get("format")
        seg.append({0: "float32", 1: "int16"}.get(fm, "?"))
        seg.append(f"{vals.get('event_size', '?')} samples/packet")
        text = ", ".join(seg)
        return text.replace("accelerometer", "acc").replace("gyroscope", "gyr")
    seg = []
    labels = {f["name"]: f.get("label", f["name"]) for f in fields}
    for f in fields:
        n = f["name"]
        if n not in parts:
            continue
        seg.append(parts[n] if n == "enable" else f"{labels[n]} {parts[n]}")
    return ", ".join(seg)


def decode_datalog_write(iface, entry, data: bytes, finds):
    fields = {f["name"]: f for f in entry["node"]["write"]["fields"]}
    want = 7 if data and data[0] == 0x05 else 4
    if len(data) != want:
        finds.append((WARN, f"datalog command is {len(data)} bytes, the YAML describes a single {want}-byte write"))
    if not data:
        return "empty"
    cmd = data[0]
    cf = fields["command"]
    ctext = check_field_value(iface, cf, cmd, {}, finds)
    txt = f"command {ctext}"
    if len(data) >= 2 and cmd in fields["mask"].get("used_by", []):
        txt += ", log " + check_field_value(iface, fields["mask"], data[1], {}, finds)
    if len(data) >= 4:
        p = int.from_bytes(data[2:4], "little")
        m = fields["param"]["meaning_by_command"].get(cmd)
        if m:
            txt += f", {m['label']} {p}" + (f" {m['unit']}" if "unit" in m else "")
    return txt


def decode_device_settings(iface, entry, data: bytes, finds):
    if not data:
        return "empty"
    sel = data[0]
    cmds = {c["selector"]["value"]: c for c in entry["node"]["commands"]}
    if sel not in cmds:
        finds.append((ERROR, f"device settings selector {fmt_val(sel)} unknown (known: "
                             + ", ".join(f"{fmt_val(k)}={c['name']}" for k, c in cmds.items()) + ")"))
        return f"unknown selector {fmt_val(sel)}"
    c = cmds[sel]
    covered = max(f["offset"] + iface.fsize(f) for f in c["fields"])
    # a field with max_count may be shorter, down to no element at all
    needed = max(f["offset"] + (0 if "max_count" in f else iface.fsize(f)) for f in c["fields"])
    if len(data) < needed:
        finds.append((WARN, f"{c['name']}: needs {needed} bytes, {len(data)} written"))
    elif len(data) > covered:
        finds.append((WARN, f"trailing byte(s) beyond the described fields: offset {covered}: {hx(data[covered:])}"))
    if sel == 0x01 and len(data) >= 5:
        mn, mx, lat, to = data[1], data[2], data[3], data[4]
        mn_ms, mx_ms, to_ms = mn * 1.25, mx * 1.25, to * 10
        if mn > mx:
            finds.append((ERROR, f"connection parameters: interval_min {mn_ms:g} ms > interval_max {mx_ms:g} ms"))
        if mn_ms < 7.5:
            finds.append((WARN, f"connection parameters: interval_min {mn_ms:g} ms is below the BLE minimum of 7.5 ms"))
        if to_ms < 100:
            finds.append((WARN, f"connection parameters: supervision timeout {to_ms} ms is below the BLE minimum of 100 ms"))
        elif to_ms <= (1 + lat) * mx_ms * 2:
            finds.append((WARN, f"connection parameters: supervision timeout {to_ms} ms must exceed "
                                f"(1+latency)*2*interval_max = {(1 + lat) * mx_ms * 2:g} ms"))
        return (f"connection parameters: interval {mn_ms:g}..{mx_ms:g} ms, latency {lat}, "
                f"supervision timeout {to_ms} ms")
    if sel == 0x02 and len(data) >= 5:
        raw = data[1:5]
        # the YAML says "least significant byte shown last": offset 1 is the last character
        name = raw[::-1].decode("latin-1")
        if not all(32 <= b < 127 for b in raw):
            finds.append((WARN, f"custom name bytes {hx(raw)} are not all printable ASCII"))
        return f"custom name '{name}' (bytes {hx(raw)})"
    return c["name"]


def decode_static_config(iface, entry, data: bytes, finds):
    """Returns (text, vals)."""
    role = entry["role"]
    if role == "config":
        fields = entry["node"]["fields"]
        parts, vals = decode_fields(iface, fields, data, finds)
        txt = summarize_config(entry, fields, parts, vals)
        return f"{entry.get('part', entry['title'])}: {txt}", vals
    if role == "run":
        parts, vals = decode_fields(iface, entry["node"]["fields"], data, finds)
        return f"run control: {parts.get('command', '?')}", vals
    if role == "datalog_config":
        return "datalog: " + decode_datalog_write(iface, entry, data, finds), {}
    if role == "device_settings":
        return "device: " + decode_device_settings(iface, entry, data, finds), {}
    return "?", {}


# ---------------------------------------------------------------------------
# experiment parsing
# ---------------------------------------------------------------------------
class Block:
    def __init__(self, el, section, index):
        self.el = el
        self.section = section
        self.index = index
        self.ident = el.get("id")
        self.name = el.get("name")
        self.mode = el.get("mode")
        self.mtu = el.get("mtu")
        self.key = self.ident if self.ident else f"#{section}{index}"


def containers_of(root):
    res = {}
    dc = root.find("data-containers")
    if dc is None:
        return res
    for c in dc.findall("container"):
        nm = (c.text or "").strip()
        init = c.get("init")
        iv = None
        if init is not None:
            first = init.split(",")[0]
            iv = num(first)
        res[nm] = {"static": c.get("static") == "true", "init": iv, "size": c.get("size")}
    return res


def check_experiment(iface: Interface, path: Path, rel: str) -> dict:
    F = Findings()
    report = {"file": rel, "devices": [], "findings": F.items,
              "run_control": None}

    def add(level, msg, where=None):
        F.add(level, msg, where)

    try:
        root = ET.parse(path).getroot()
    except ET.ParseError as e:
        add(ERROR, f"XML parse error: {e}")
        return report
    containers = containers_of(root)

    blocks: list[Block] = []
    for sec in ("input", "output"):
        for s in root.findall(sec):
            for i, b in enumerate(s.findall("bluetooth")):
                blocks.append(Block(b, sec, i))
    if not blocks:
        report["run_control"] = {"uses_sensor_data": False, "written_by_experiment": False,
                                 "note": "no Bluetooth declarations"}
        return report

    # group by device key (id), sections merged
    devices: dict[str, dict] = {}
    for b in blocks:
        d = devices.setdefault(b.key, {"key": b.key, "ident": b.ident, "name": b.name, "blocks": [],
                                       "configs": {}, "dynamic": set(), "rows": []})
        d["blocks"].append(b)
        if d["name"] is None:
            d["name"] = b.name

    run_by_experiment = False
    uses_sensor_data = False

    # ---- pass 1: configs and dynamic writes -------------------------------
    for b in blocks:
        d = devices[b.key]
        where = f"{b.key}"
        for ch in b.el:
            tag = ch.tag
            if tag not in ("config", "output", "input"):
                add(WARN, f"unknown element <{tag}> inside <bluetooth> (not checked)", where)
                continue
            uuid = (ch.get("char") or "").strip().lower()
            if not uuid:
                add(ERROR, f"<{tag}> without char attribute", where)
                continue
            if iface.lookup(uuid) is None:
                add(ERROR, f"unknown characteristic {uuid} in <{tag}> (not in the interface description)", where)
                continue
            entry = iface.lookup(uuid)
            if tag == "config":
                if entry["role"] == "run":
                    run_by_experiment = True
                if "write" not in entry["props"]:
                    add(ERROR, f"<config> writes {short(uuid)} ({entry['title']}), which has no write property", where)
                    continue
                if ch.get("conversion") not in (None, "hexadecimal"):
                    add(WARN, f"<config {short(uuid)}> conversion '{ch.get('conversion')}' not understood (only hexadecimal is decoded)", where)
                    continue
                txt = (ch.text or "").strip()
                if not re.fullmatch(r"([0-9A-Fa-f]{2})*", txt) or not txt:
                    add(ERROR, f"<config {short(uuid)}> is not valid hex: '{txt}'", where)
                    continue
                data = bytes.fromhex(txt)
                finds = []
                text, vals = decode_static_config(iface, entry, data, finds)
                for lvl, m in finds:
                    add(lvl, f"{short(uuid)} config {hx(data)}: {m}", where)
                d["configs"].setdefault(uuid, []).append({"hex": hx(data), "text": text, "vals": vals,
                                                          "block": b})
                d["rows"].append({"char": short(uuid), "what": entry["title"], "kind": "config write",
                                  "hex": hx(data), "decoded": text})
            elif tag == "input" and b.section == "output":
                if entry["role"] == "run":
                    run_by_experiment = True
                if "write" not in entry["props"]:
                    add(ERROR, f"<input> writes {short(uuid)} ({entry['title']}), which has no write property", where)
                    continue
                d["dynamic"].add(uuid)
            elif tag in ("input",) and b.section == "input":
                add(WARN, f"<input> inside an <input> block is not understood (char {short(uuid)})", where)
            elif tag == "output" and b.section == "output":
                add(WARN, f"<output> inside an <output> block is not understood (char {short(uuid)})", where)

    # ---- pass 2: data outputs, write groups ---------------------------------
    for b in blocks:
        d = devices[b.key]
        where = f"{b.key}"
        if b.section == "input" and b.mode not in (None, "notification", "poll"):
            add(WARN, f"unknown mode '{b.mode}' on <bluetooth> (not checked)", where)

        # outputs (notification / poll)
        per_char: dict[str, list] = {}
        for ch in b.el.findall("output"):
            if b.section != "input":
                continue
            uuid = (ch.get("char") or "").strip().lower()
            entry = iface.lookup(uuid)
            if entry is None:
                continue
            per_char.setdefault(uuid, []).append(ch)

        for uuid, els in per_char.items():
            entry = iface.lookup(uuid)
            role = entry["role"]
            props = entry["props"]
            mode_need = {"notification": "notify", "poll": "read"}.get(b.mode)
            if mode_need and mode_need not in props:
                add(ERROR, f"{short(uuid)} ({entry['title']}) is read in mode '{b.mode}' but has no {mode_need} property", where)
            if role in ("data", "datalog_data") and role != "battery":
                if entry["sensor"] != "battery":
                    uses_sensor_data = True
            # configuration state for this characteristic's sensor
            cfg_uuid = None
            fmt = None
            enabled_ok = None
            frames = None
            cfg_known = False
            cfg_note = None
            if role == "data":
                sensor = entry["sensor"]
                cfg_uuid = {"lsm6dsr_accelerometer": "cddf1002", "lsm6dsr_gyroscope": "cddf1002",
                            "bmp581": "cddf1008", "hdc1080": "cddf1006", "stcc4": "cddf100c"}.get(sensor)
                if cfg_uuid:
                    cfg_full = next(u for u in iface.chars if u.startswith(cfg_uuid))
                    cfgs = d["configs"].get(cfg_full, [])
                    dyn = cfg_full in d["dynamic"]
                    if len(cfgs) > 1:
                        add(WARN, f"{short(cfg_full)} is configured {len(cfgs)} times for device '{b.key}' "
                                  f"({', '.join(c['hex'] for c in cfgs)}); the check uses the last one", where)
                    if cfgs and not dyn:
                        cfg_known = True
                        vals = cfgs[-1]["vals"]
                        if sensor.startswith("lsm"):
                            fmt = vals.get("format")
                            if fmt not in (0, 1):
                                fmt = None  # missing/invalid: already reported by the config check
                            es = vals.get("event_size")
                            frames = es
                            en = vals.get("enable")
                            bit = 1 if sensor.endswith("accelerometer") else 2
                            if en is not None and not (en & bit):
                                add(ERROR, f"{short(uuid)} ({entry['title']}) is used but the config "
                                           f"{cfgs[-1]['hex']} does not enable it (enable={fmt_val(en)})", where)
                        else:
                            en = vals.get("enable")
                            if en is not None and en != 1:
                                add(ERROR, f"{short(uuid)} ({entry['title']}) is used but the config "
                                           f"{cfgs[-1]['hex']} has enable={fmt_val(en)}", where)
                            if sensor == "bmp581":
                                osr = vals.get("oversampling_p")
                                if osr is not None:
                                    frames = BMP_FRAMES_BY_OSR.get(osr, 1)
                            else:
                                frames = 1
                    elif not cfgs and not dyn:
                        part = entry["title"].replace(" data", "")
                        if sensor.startswith("lsm"):
                            add(WARN, f"{short(uuid)} ({entry['title']}) is used but no config is written "
                                      f"(LSM6DSR default is off)", where)
                        elif sensor == "bmp581":
                            add(INFO, f"{short(uuid)} ({entry['title']}) is used without a config write "
                                      f"(relies on the firmware default enable=1)", where)
                        else:
                            add(WARN, f"{short(uuid)} ({entry['title']}) is used but no config is written "
                                      f"(relies on the firmware default)", where)
                    else:
                        cfg_note = "config set at runtime by the experiment" if dyn else None
                        if sensor == "bmp581" or sensor.startswith("lsm"):
                            frames = None
                if sensor == "hdc1080" or sensor == "stcc4":
                    frames = 1
                if sensor == "battery":
                    frames = 1

            # layout selection
            if role in ("data", "datalog_data"):
                layouts = iface.data_layouts(entry, fmt)
                if fmt is not None and not layouts:
                    add(ERROR, f"format {fmt} unknown for {short(uuid)}", where)
                    continue
            elif role == "datalog_config":
                layouts = [iface.read_layout(entry)]
            else:
                add(WARN, f"<output> reads {short(uuid)} ({entry['title']}), for which the interface "
                          f"description defines no data frame (not checked)", where)
                for ch in els:
                    d["rows"].append({"char": short(uuid), "what": entry["title"], "kind": "read",
                                      "hex": None, "decoded": f"offset {ch.get('offset')} -> {(ch.text or '').strip()}"})
                continue

            # required notification size vs mtu
            req = None
            lname = layouts[0]["name"]
            if role == "data":
                if entry["sensor"].startswith("lsm") and frames:
                    req = {"float": 16 * frames, "int16": 4 + 6 * frames}.get(lname) if fmt is not None else None
                elif frames and entry["sensor"] != "battery":
                    req = layouts[0]["frame_size"] * frames
                elif entry["sensor"] == "battery":
                    req = 1
            elif role == "datalog_data":
                req = iface.max_notif
            if req is not None and b.mode == "notification":
                mtu = num(b.mtu)
                if mtu is not None and mtu - 3 < req:
                    add(WARN, f"{short(uuid)}: notifications of up to {req} bytes but mtu={b.mtu} allows only "
                              f"{int(mtu) - 3} bytes of payload", where)
                elif mtu is None and req > 20:
                    add(INFO, f"{short(uuid)}: notifications of up to {req} bytes, no mtu attribute on <bluetooth>", where)

            for ch in els:
                var = (ch.text or "").strip()
                off = ch.get("offset")
                conv = ch.get("conversion")
                rep = ch.get("repeating")
                ln = ch.get("length")
                if off is None or num(off) is None:
                    add(WARN, f"<output {short(uuid)} -> {var}> has no usable offset (not checked)", where)
                    continue
                off = int(num(off))
                ci = parse_conversion(conv, None)
                if ci is None:
                    add(WARN, f"<output {short(uuid)} -> {var}> conversion '{conv}' not understood (not checked)", where)
                    continue
                kind, size, signed, endian = ci
                if ln is not None and num(ln) is not None and int(num(ln)) != size:
                    add(WARN, f"<output {short(uuid)} -> {var}> length={ln} differs from the {size} bytes of conversion {conv}", where)
                r = int(num(rep)) if rep is not None and num(rep) is not None else None
                # evaluate every candidate layout, keep the best
                best = None
                for lay in layouts:
                    res = check_output(iface, lay, off, size, kind, signed, endian, r, frames, role)
                    nerr = sum(1 for lv, _ in res["finds"] if lv == ERROR)
                    # a layout whose record size matches "repeating" wins a tie
                    score = (nerr, 0 if r is None or r == lay["frame_size"] else 1)
                    if best is None or score < best[0]:
                        best = (score, res, lay)
                    if score == (0, 0):
                        break
                (nerr, _), res, lay = best
                prefix = f"{short(uuid)} -> {var} (offset {off}, {conv}" + (f", repeating {r}" if r is not None else "") + ")"
                for lv, m in res["finds"]:
                    if len(layouts) > 1 and lv == ERROR:
                        m += f" [checked against format '{lay['name']}'; format not statically known]" if fmt is None else ""
                    add(lv, f"{prefix}: {m}", where)
                d["rows"].append({"char": short(uuid), "what": entry["title"], "kind": "output",
                                  "hex": None,
                                  "decoded": f"{res['field'] or '?'} @{off} {conv}"
                                             + (f" rep {r}" if r is not None else "") + f" -> {var}"})

        # input elements in output blocks: writes
        if b.section == "output":
            groups: dict[tuple, list] = {}
            for ch in b.el.findall("input"):
                uuid = (ch.get("char") or "").strip().lower()
                entry = iface.lookup(uuid)
                if entry is None or "write" not in entry["props"]:
                    continue
                groups.setdefault((uuid, ch.get("triggerId")), []).append(ch)
            for (uuid, trig), els in groups.items():
                entry = iface.lookup(uuid)
                cmd = None
                if entry["role"] in ("device_settings", "datalog_config"):
                    for ch in els:
                        if num(ch.get("offset")) == 0:
                            c0 = containers.get((ch.text or "").strip())
                            if c0 and c0["init"] is not None:
                                cmd = int(c0["init"])
                wf = iface.write_fields(entry, cmd)
                extent = iface.fields_extent(wf)
                if entry["role"] == "datalog_config":
                    # 7 bytes for 0x05 or a command that is not static
                    extent = 4 if cmd is not None and cmd != 0x05 else 7
                covered = set()
                info_rows = []
                bytevals: dict[int, float | None] = {}
                for ch in els:
                    var = (ch.text or "").strip()
                    off = num(ch.get("offset"))
                    ci = parse_conversion(ch.get("conversion"), None)
                    if off is None or ci is None:
                        add(WARN, f"<input {short(uuid)} -> {var}> offset/conversion not understood (not checked)", where)
                        continue
                    off = int(off)
                    kind, size, signed, endian = ci
                    ln = ch.get("length")
                    if ln is not None and num(ln) is not None and int(num(ln)) != size:
                        add(WARN, f"<input {short(uuid)} <- {var}> length={ln} differs from the {size} bytes of conversion {ch.get('conversion')}", where)
                    prefix = f"{short(uuid)} <- {var} (offset {off}, {ch.get('conversion')})"
                    if endian != "le":
                        add(ERROR, f"{prefix}: big endian conversion, the interface is little endian", where)
                    if off + size > extent:
                        add(ERROR, f"{prefix}: bytes {off}..{off + size - 1} exceed the {extent}-byte write frame", where)
                    covered.update(range(off, off + size))
                    fld = next((f for f in wf if f["offset"] <= off < f["offset"] + iface.fsize(f)), None)
                    fdesc = "?"
                    if fld is not None:
                        fs = iface.fsize(fld)
                        fdesc = fld["name"] + (f" byte {off - fld['offset']}" if fs > 1 else "")
                        if size > 1 and (fld["offset"] != off or fs != size):
                            add(WARN, f"{prefix}: does not line up with field {fld['name']} (offset {fld['offset']}, {fs} byte(s))", where)
                        if size > 1 and kind == "float" and not fld["type"].startswith("float"):
                            add(ERROR, f"{prefix}: float written to integer field {fld['name']}", where)
                    elif off + size <= extent:
                        add(WARN, f"{prefix}: no field described at this offset", where)
                    # value from container init
                    c = containers.get(var)
                    if c is not None and c["init"] is not None and size == 1:
                        bytevals[off] = c["init"]
                        lvl = ERROR if c["static"] else WARN
                        tag = "static value" if c["static"] else "default value"
                        validate_written_byte(iface, entry, wf, off, int(c["init"]), bytevals, lvl, tag, prefix, add, where)
                    elif c is None and var not in containers:
                        add(WARN, f"{prefix}: buffer '{var}' is not declared in <data-containers>", where)
                    info_rows.append(f"{var}->{fdesc}")
                gaps = sorted(set(range(min(covered), max(covered) + 1)) - covered) if covered else []
                if min(covered, default=0) > 0 or gaps:
                    miss = sorted(set(range(0, max(covered) + 1)) - covered)
                    add(INFO, f"{short(uuid)} write group '{trig}': byte(s) {miss} of the frame are not written by this trigger", where)
                d["rows"].append({"char": short(uuid), "what": entry["title"], "kind": "write",
                                  "hex": None,
                                  "decoded": f"trigger '{trig}': " + ", ".join(info_rows)})

    # ---- report ---------------------------------------------------------------
    for key, d in devices.items():
        secs = sorted({b.section for b in d["blocks"]})
        modes = sorted({b.mode for b in d["blocks"] if b.mode})
        mtus = sorted({b.mtu for b in d["blocks"] if b.mtu})
        report["devices"].append({
            "id": d["ident"], "key": key, "name": d["name"], "sections": secs, "modes": modes, "mtu": mtus,
            "rows": d["rows"],
        })
    report["run_control"] = {
        "uses_sensor_data": uses_sensor_data,
        "written_by_experiment": run_by_experiment,
        "note": ("experiment writes cddf0004 itself" if run_by_experiment else
                 ("sensor data used, run control (cddf0004) not declared: left to phyphox" if uses_sensor_data
                  else "no sensor data used")),
    }
    return report


def validate_written_byte(iface, entry, wf, off, v, bytevals, lvl, tag, prefix, add, where):
    role = entry["role"]
    if role == "device_settings" and off >= 1:
        # name commands: the firmware drops a name with other characters
        if bytevals.get(0) in (2, 3) and not (32 <= v < 127):
            add(WARN, f"{prefix}: {tag} {v} is not printable ASCII", where)
        return
    fld = next((f for f in wf if f["offset"] == off and iface.fsize(f) == 1), None)
    if fld is None:
        return
    if role == "datalog_config" and fld["name"] == "mask":
        cmd = bytevals.get(0)
        if cmd is None or int(cmd) not in fld.get("used_by", []):
            return
    finds: list = []
    check_field_value(iface, fld, v, {}, finds)
    for lv, m in finds:
        add(lvl if lv == ERROR else lv, f"{prefix}: {tag} {m}", where)


def check_output(iface, lay, off, size, kind, signed, endian, rep, frames, role):
    """Check one output element against one layout. Returns {finds, field}."""
    finds = []
    hdr, fsz = lay["header_size"], lay["frame_size"]
    in_hdr = off < hdr
    if in_hdr:
        base, fields, limit = 0, lay["header"], hdr
        rel = off
    else:
        base, fields, limit = hdr, lay["frame"], fsz
        rel = off - hdr
    if rel + size > limit:
        where = "header" if in_hdr else "frame"
        total = hdr + fsz
        finds.append((ERROR, f"bytes {off}..{off + size - 1} do not fit into the {where} of format '{lay['name']}' "
                             f"({total} bytes: {hdr} header + {fsz} frame)" if hdr else
                      f"bytes {off}..{off + size - 1} do not fit into the {fsz}-byte frame of format '{lay['name']}'"))
        return {"finds": finds, "field": None}
    if endian != "le":
        finds.append((ERROR, "big endian conversion, the interface is little endian"))
    # repeating
    if not in_hdr:
        if rep is not None:
            if lay["variable"]:
                if rep < 4 or (rep - 4) % 4:
                    finds.append((ERROR, f"repeating={rep} is not a valid record size (4 + 4*n)"))
                elif rep != fsz:
                    finds.append((INFO, f"repeating={rep}: record layout depends on the logging mask; the offsets "
                                        f"assume all mask bits set ({fsz} bytes)"))
            elif rep != fsz:
                finds.append((ERROR, f"repeating={rep} but the frame is {fsz} bytes"))
        else:
            if lay["variable"]:
                finds.append((WARN, "no repeating on a datalog record stream"))
            elif frames is not None and frames > 1:
                finds.append((WARN, f"no repeating, but the firmware packs {frames} frames per notification "
                                    f"(only the first is read)"))
    # type at offset
    fld = next((f for f in fields if f["offset"] <= rel < f["offset"] + iface.fsize(f)), None)
    name = None
    if fld is not None:
        fs = iface.fsize(fld)
        pt = parse_type(fld["type"])
        name = fld["name"]
        if fld["offset"] == rel and fs == size:
            if pt and pt[0] != kind:
                finds.append((ERROR, f"field {fld['name']} is {fld['type']} but conversion is {kind}"))
            elif pt and kind == "int" and pt[2] != signed:
                finds.append((WARN, f"field {fld['name']} is {fld['type']} but the conversion has the other signedness"))
        elif fld["offset"] == rel and size < fs and kind == "int":
            finds.append((INFO, f"reads {size} byte(s) of {fs}-byte field {fld['name']}"))
        else:
            finds.append((ERROR if size > 1 else WARN,
                          f"does not line up with field {fld['name']} (offset {base + fld['offset']}, {fld['type']})"))
    else:
        finds.append((WARN, "no field described at this offset"))
    return {"finds": finds, "field": name}


# ---------------------------------------------------------------------------
# output
# ---------------------------------------------------------------------------
def print_report(reports, summary):
    for r in reports:
        print(f"\n== {r['file']}")
        rc = r.get("run_control")
        if rc:
            print(f"   run control: {rc['note']}")
        for dv in r["devices"]:
            hdr = f"   device '{dv['key']}'" + (f" name={dv['name']}" if dv['name'] else "")
            hdr += f"  [{'/'.join(dv['sections'])}" + (f", {','.join(dv['modes'])}" if dv['modes'] else "") \
                   + (f", mtu {','.join(dv['mtu'])}" if dv['mtu'] else "") + "]"
            print(hdr)
            rows = dv["rows"]
            if rows:
                w1 = max(len(x["char"]) for x in rows)
                w2 = max(len(x["what"]) for x in rows)
                w3 = max(len(x["kind"]) for x in rows)
                for x in rows:
                    dec = x["decoded"] if not x["hex"] else f"{x['hex']}  {x['decoded']}"
                    print(f"     {x['char']:<{w1}}  {x['what']:<{w2}}  {x['kind']:<{w3}}  {dec}")
        for f in r["findings"]:
            tag = {"error": "ERROR", "warning": "WARN ", "info": "info "}[f["level"]]
            wh = f"[{f['where']}] " if f.get("where") else ""
            print(f"   {tag} {wh}{f['message']}")
    print(f"\nSummary: {summary['experiments']} experiment(s), {summary['errors']} error(s), "
          f"{summary['warnings']} warning(s), {summary['infos']} info")


def main(argv=None):
    ap = argparse.ArgumentParser(description="Check phyphox experiments against phyfob-interface.yaml")
    ap.add_argument("--interface", default=None, help="path to phyfob-interface.yaml (default: repo root)")
    ap.add_argument("--experiments", default=None,
                    help="experiments folder (default: ../phyphox_phyfob_experiments next to the repo)")
    ap.add_argument("--json", default=None, help="write the report as JSON to this file")
    ap.add_argument("--strict", action="store_true", help="warnings count as errors for the exit code")
    a = ap.parse_args(argv)

    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")

    ipath = Path(a.interface) if a.interface else REPO_ROOT / "phyfob-interface.yaml"
    if a.interface and not ipath.exists() and (REPO_ROOT / a.interface).exists():
        ipath = REPO_ROOT / a.interface
    epath = Path(a.experiments) if a.experiments else REPO_ROOT.parent / "phyphox_phyfob_experiments"
    try:
        y = yaml.safe_load(ipath.read_text(encoding="utf-8"))
        iface = Interface(y)
    except Exception as e:
        print(f"cannot read interface description {ipath}: {e}", file=sys.stderr)
        return 2
    if not epath.is_dir():
        print(f"experiments folder not found: {epath}", file=sys.stderr)
        return 2

    files = []
    for dp, dn, fn in os.walk(epath):
        dn[:] = sorted(d for d in dn if d not in SKIP_DIRS)
        for f in sorted(fn):
            if f.endswith(".phyphox"):
                files.append(Path(dp) / f)
    reports = []
    for p in files:
        rel = p.relative_to(epath).as_posix()
        try:
            reports.append(check_experiment(iface, p, rel))
        except Exception as e:  # never crash on one odd file
            reports.append({"file": rel, "devices": [], "run_control": None,
                            "findings": [{"level": ERROR, "message": f"internal checker error: {e!r}", "where": None}]})

    def cnt(level):
        return sum(1 for r in reports for f in r["findings"] if f["level"] == level)

    summary = {"experiments": len(reports), "errors": cnt(ERROR), "warnings": cnt(WARN), "infos": cnt(INFO),
               "interface": str(ipath), "firmware_version": y.get("firmware_version"),
               "strict": a.strict}
    print_report(reports, summary)
    if a.json:
        Path(a.json).write_text(json.dumps({"summary": summary, "experiments": reports}, indent=2,
                                           ensure_ascii=False), encoding="utf-8")
    bad = summary["errors"] + (summary["warnings"] if a.strict else 0)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
