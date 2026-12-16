#!/usr/bin/env python3
"""Generate docs/ble-schnittstelle.md from phyfob-interface.yaml.

The YAML file is the single source of truth for the BLE interface. This
script turns it into German reference tables so that nobody has to keep the
same facts in two places.

    python tools/gen_ble_docs.py            # write docs/ble-schnittstelle.md
    python tools/gen_ble_docs.py --check    # exit 1 if the file on disk is stale (CI)

Only PyYAML is needed. All keys except the top level ones are optional; what
is missing is left out. Texts of the YAML (notes, descriptions) are copied
unchanged, they are English.
"""

import argparse
import difflib
import sys
from pathlib import Path

import yaml

REPO = Path(__file__).resolve().parent.parent
DEFAULT_YAML = REPO / "phyfob-interface.yaml"
DEFAULT_OUT = REPO / "docs" / "ble-schnittstelle.md"

# keys that are rendered explicitly; everything else of a value entry is
# shown as "key: value" in brackets
VALUE_SKIP = {"value", "label", "description"}


# --------------------------------------------------------------------------
# small helpers
# --------------------------------------------------------------------------

def get(d, *keys, default=None):
    """Nested dict lookup that never raises."""
    for key in keys:
        if not isinstance(d, dict) or key not in d:
            return default
        d = d[key]
    return default if d is None else d


def cell(text):
    """Make a value safe for a Markdown table cell."""
    if text is None or text == "":
        return "–"
    text = str(text).replace("\r", " ").replace("\n", " ").strip()
    return text.replace("|", "\\|")


def code(text):
    if text is None or text == "":
        return "–"
    return "`" + str(text).replace("`", "'") + "`"


def hexval(value, width=2):
    """Integers from the YAML are shown as hex, everything else as it is."""
    if isinstance(value, bool):
        return str(value).lower()
    if isinstance(value, int):
        return "0x%0*X" % (width, value)
    return str(value)


def table(header, rows):
    if not rows:
        return []
    out = ["| " + " | ".join(header) + " |",
           "|" + "|".join("---" for _ in header) + "|"]
    for row in rows:
        out.append("| " + " | ".join(cell(c) if not str(c).startswith("`") else str(c).replace("\n", " ")
                                      for c in row) + " |")
    out.append("")
    return out


def para(text):
    """A paragraph from a (folded) YAML text; keeps the text unchanged."""
    return " ".join(str(text).split())


def uuid_short(uuid):
    """cddf1001-30f7-... -> cddf1001 (the part that differs)."""
    return str(uuid).split("-")[0] if uuid else None


def props(p):
    return ", ".join(p) if isinstance(p, list) else (p or None)


class Doc:
    def __init__(self, types):
        self.lines = []
        self.types = types

    def add(self, *lines):
        self.lines.extend(lines)

    def blank(self):
        if self.lines and self.lines[-1] != "":
            self.lines.append("")

    def h(self, level, text, anchor=None):
        self.blank()
        self.lines.append("#" * level + " " + text + (" {#%s}" % anchor if anchor else ""))
        self.lines.append("")

    def p(self, text):
        self.blank()
        self.lines.append(para(text))
        self.lines.append("")

    def kv(self, label, text):
        """One line 'Label: text' as its own paragraph."""
        if text in (None, ""):
            return
        self.blank()
        self.lines.append("**%s:** %s" % (label, para(text)))
        self.lines.append("")

    def table(self, header, rows):
        self.blank()
        self.lines.extend(table(header, rows))

    def raw_table(self, header, rows):
        """Table whose cells may contain <br>; only pipes are escaped."""
        self.blank()
        self.lines.append("| " + " | ".join(header) + " |")
        self.lines.append("|" + "|".join("---" for _ in header) + "|")
        for row in rows:
            self.lines.append("| " + " | ".join(str(c).replace("|", "\\|") for c in row) + " |")
        self.lines.append("")

    def bullets(self, items):
        self.blank()
        for item in items:
            self.lines.append("- " + item)
        self.lines.append("")

    def numbered(self, items):
        self.blank()
        for i, item in enumerate(items, 1):
            self.lines.append("%d. %s" % (i, item))
        self.lines.append("")

    def admonition(self, kind, title, text):
        self.blank()
        self.lines.append('!!! %s "%s"' % (kind, title.replace('"', "'")))
        self.lines.append("    " + para(text))
        self.lines.append("")

    def text(self):
        while self.lines and self.lines[-1] == "":
            self.lines.pop()
        return "\n".join(self.lines) + "\n"


# --------------------------------------------------------------------------
# building blocks
# --------------------------------------------------------------------------

def type_size(doc, t):
    size = get(doc.types, t, "size")
    return size


def render_frame(doc, frame, title=None):
    """Table of the fields of a frame/header/record."""
    if not isinstance(frame, dict):
        return
    fields = get(frame, "fields", default=[])
    if title:
        doc.p("**%s**" % title)
    size = get(frame, "size_bytes")
    if size is not None:
        doc.p("Größe: %s Byte." % size)
    rows = []
    for f in fields:
        meaning = []
        for key in ("quantity", "role"):
            if get(f, key):
                meaning.append("%s: %s" % (key, f[key]))
        if get(f, "present_if_mask_bit") is not None:
            meaning.append("nur wenn Maskenbit %s gesetzt" % hexval(f["present_if_mask_bit"]))
        if get(f, "order") is not None:
            meaning.append("Reihenfolge %s" % f["order"])
        if get(f, "description"):
            meaning.append(para(f["description"]))
        size = type_size(doc, get(f, "type"))
        if size and get(f, "max_count"):
            # variable length: none up to max_count elements
            size = "0–%d" % (size * f["max_count"])
        rows.append([code(get(f, "name")), get(f, "offset", default="–"), code(get(f, "type")),
                     get(f, "unit", default="–"), size or "–",
                     "; ".join(meaning) or "–"])
    doc.table(["Feld", "Offset", "Typ", "Einheit", "Bytes", "Bedeutung"], rows)


def value_line(v):
    """One allowed value as text: `0x01` = label (extras)."""
    extras = ["%s: %s" % (k, x)
              for k, x in v.items() if k not in VALUE_SKIP]
    text = "%s = %s" % (code(hexval(v.get("value"))), get(v, "label", default="–"))
    if extras:
        text += " (" + ", ".join(extras) + ")"
    return text


def render_config_fields(doc, fields):
    """Config characteristic: overview table plus details per field."""
    rows = []
    for f in fields:
        values = get(f, "values", default=[])
        bits = get(f, "bits", default=[])
        allowed = []
        for v in values:
            allowed.append(value_line(v))
        for b in bits:
            allowed.append("Bit %s (%s) = %s" % (b.get("bit"), code(hexval(b.get("mask"))),
                                               get(b, "label", default="–")))
        if not allowed:
            allowed_text = "siehe unten" if (get(f, "minimum") is not None or
                                             get(f, "minimum_ms") is not None) else "–"
        else:
            allowed_text = "<br>".join(allowed)
        default = get(f, "default")
        rows.append([
            get(f, "offset", default="–"),
            code(get(f, "name")),
            code(get(f, "type")),
            code(hexval(default)) if default is not None else "–",
            allowed_text,
        ])
    doc.raw_table(["Offset", "Feld", "Typ", "Standard", "Erlaubte Werte"], rows)

    # details: label, unit, limits, encodings, notes
    for f in fields:
        details = []
        if get(f, "label"):
            details.append("Bedeutung: %s" % f["label"])
        if get(f, "kind"):
            details.append("Art: %s" % f["kind"])
        if get(f, "unit"):
            details.append("Einheit: %s" % f["unit"])
        for key, text in (("minimum", "Minimum"), ("maximum", "Maximum"),
                          ("minimum_ms", "Minimum [ms]"), ("maximum_ms", "Maximum [ms]")):
            if get(f, key) is not None:
                details.append("%s: %s" % (text, f[key]))
        enc = get(f, "encoding")
        if isinstance(enc, dict):
            details.append("Kodierung: " + ", ".join("%s = %s" % (k, x) for k, x in enc.items()))
        mbf = get(f, "maximum_by_format")
        if isinstance(mbf, dict):
            details.append("Maximum je Format: " + ", ".join(
                "format %s: %s" % (k, x) for k, x in mbf.items()))
        for v in get(f, "values", default=[]):
            if get(v, "description"):
                details.append("Wert %s: %s" % (hexval(v.get("value")), para(v["description"])))
        if get(f, "notes"):
            details.append("Hinweis: %s" % para(f["notes"]))
        alt = get(f, "alternate_meaning")
        if isinstance(alt, dict):
            when = get(alt, "when", default={})
            text = "Andere Bedeutung, wenn %s = %s: %s" % (
                get(when, "field", default="?"), hexval(get(when, "value", default="?")),
                get(alt, "label", default="–"))
            aenc = get(alt, "encoding")
            if isinstance(aenc, dict):
                text += " (" + ", ".join("%s = %s" % (k, x) for k, x in aenc.items()) + ")"
            if get(alt, "notes"):
                text += ". " + para(alt["notes"])
            details.append(text)
        if details:
            doc.p("**Feld %s**" % code(get(f, "name")))
            doc.bullets(details)


def render_characteristic_head(doc, ch, name):
    rows = [["UUID", code(get(ch, "characteristic"))],
            ["Eigenschaften", props(get(ch, "properties")) or "–"]]
    if get(ch, "service"):
        rows.append(["Service", code(ch["service"])])
    doc.table([name, "Wert"], rows)
    if get(ch, "description"):
        doc.p(ch["description"])


def render_known_issues(doc, issues):
    for issue in issues or []:
        title = "Bekanntes Problem %s (Schwere: %s, Status: %s)" % (
            get(issue, "id", default="?"), get(issue, "severity", default="?"),
            get(issue, "status", default="?"))
        doc.admonition("warning", title, get(issue, "description", default=""))


def render_scale_factors(doc, node):
    for key, val in node.items():
        if not str(key).startswith("scale_factors") or not isinstance(val, dict):
            continue
        doc.p("**Skalierungsfaktoren** (%s)" % code(key))
        rows = [[code(hexval(k)), v] for k, v in val.items()]
        doc.table(["Wert im Config-Feld", "Faktor"], rows)


def render_data(doc, sensor_key, data):
    anchor = "sensor-%s-data" % sensor_key
    doc.h(4, "Daten-Characteristic", anchor)
    render_characteristic_head(doc, data, "Daten")
    if isinstance(get(data, "frame"), dict):
        render_frame(doc, data["frame"], "Frame")
    if isinstance(get(data, "header"), dict):
        render_frame(doc, data["header"], "Header")
    rep = get(data, "repetition")
    if isinstance(rep, dict):
        text = []
        if get(rep, "rule"):
            text.append("Regel: `%s`" % rep["rule"])
        if get(rep, "max_frames") is not None:
            text.append("maximal %s Frames je Notification" % rep["max_frames"])
        if text:
            doc.p("Wiederholung: " + ", ".join(text) + ".")
        if get(rep, "notes"):
            doc.kv("Hinweis", rep["notes"])
    formats = get(data, "formats")
    if isinstance(formats, dict):
        for fname, fmt in formats.items():
            sel = get(fmt, "selector", default={})
            doc.h(5, "Format %s" % fname, "%s-%s" % (anchor, fname))
            if sel:
                doc.p("Gilt, wenn Config-Feld %s den Wert %s hat." % (
                    code(get(sel, "field")), code(hexval(get(sel, "value")))))
            if isinstance(get(fmt, "header"), dict):
                render_frame(doc, fmt["header"], "Header")
            if isinstance(get(fmt, "frame"), dict):
                render_frame(doc, fmt["frame"], "Frame")
            if get(fmt, "notification_length_bytes"):
                doc.p("Länge einer Notification: %s Byte." % code(fmt["notification_length_bytes"]))
            if get(fmt, "notes"):
                doc.kv("Hinweis", fmt["notes"])
            render_known_issues(doc, get(fmt, "known_issues"))
            render_scale_factors(doc, fmt)
    render_scale_factors(doc, data)
    render_known_issues(doc, get(data, "known_issues"))
    if get(data, "notes"):
        doc.kv("Hinweis", data["notes"])


def render_config(doc, sensor_key, config):
    doc.h(4, "Config-Characteristic", "sensor-%s-config" % sensor_key)
    render_characteristic_head(doc, config, "Config")
    render_config_fields(doc, get(config, "fields", default=[]))
    if get(config, "notes"):
        doc.kv("Hinweis", config["notes"])


# --------------------------------------------------------------------------
# sections
# --------------------------------------------------------------------------

def section_header(doc, spec):
    doc.add("<!-- Diese Seite wird aus phyfob-interface.yaml erzeugt - nicht von Hand bearbeiten. -->")
    doc.add("<!-- Erzeugt von tools/gen_ble_docs.py -->", "")
    doc.add("# BLE-Schnittstelle", "")
    doc.add('!!! warning "Diese Seite wird aus phyfob-interface.yaml erzeugt - nicht von Hand bearbeiten"')
    doc.add("    Änderungen gehören in `phyfob-interface.yaml`. Danach `python tools/gen_ble_docs.py` "
            "ausführen. Die Beschreibungstexte (Hinweise, Beschreibungen) stehen im Original (englisch).")
    doc.add("")
    doc.table(["", ""], [
        ["Spezifikation (`spec_version`)", get(spec, "spec_version", default="–")],
        ["Firmware-Stand der Beschreibung (`firmware_version`)", get(spec, "firmware_version", default="–")],
    ])


def section_device(doc, spec):
    dev = get(spec, "device")
    conv = get(spec, "conventions")
    if not dev and not conv:
        return
    doc.h(2, "Gerät und Konventionen", "allgemein")
    if dev:
        rows = [["Produktname", get(dev, "product_name")],
                ["Projektname", code(get(dev, "project_name"))],
                ["SoC", get(dev, "soc")]]
        doc.table(["Eigenschaft", "Wert"], rows)
        name = get(dev, "name")
        if isinstance(name, dict):
            doc.h(3, "Gerätename", "allgemein-name")
            doc.table(["Fall", "Muster"], [
                ["Präfix", code(get(name, "prefix"))],
                ["Standard", code(get(name, "default_pattern"))],
                ["Eigener Name", code(get(name, "custom_pattern"))]])
        adv = get(dev, "advertising")
        if isinstance(adv, dict):
            doc.h(3, "Advertising", "allgemein-advertising")
            rows = []
            if get(adv, "service_uuids_16"):
                rows.append(["Service-UUIDs (16 Bit) im Advertising", ", ".join(code(u) for u in adv["service_uuids_16"])])
            for u in get(adv, "scan_response_uuids_128", default=[]):
                rows.append(["Service-UUID (128 Bit) in der Scan Response", code(u)])
            for kind, iv in (get(adv, "intervals_ms", default={}) or {}).items():
                rows.append(["Intervall %s [ms]" % kind, "%s bis %s" % (get(iv, "min", default="?"), get(iv, "max", default="?"))])
            doc.table(["Eigenschaft", "Wert"], rows)
        con = get(dev, "connection")
        if isinstance(con, dict):
            doc.h(3, "Verbindung", "allgemein-verbindung")
            doc.table(["Eigenschaft", "Wert"], [
                ["Bevorzugte PHY", get(con, "preferred_phy")],
                ["ATT-MTU", get(con, "att_mtu")],
                ["Maximale Notification-Nutzlast [Byte]", get(con, "max_notification_payload_bytes")]])
    if conv:
        doc.h(3, "Konventionen", "allgemein-konventionen")
        doc.p("Byte-Reihenfolge: %s." % get(conv, "byte_order", default="–"))
        types = get(conv, "types")
        if isinstance(types, dict):
            doc.table(["Typ", "Größe [Byte]"], [[code(k), get(v, "size", default="–")] for k, v in types.items()])
        ts = get(conv, "timestamp")
        if isinstance(ts, dict):
            doc.p("Zeitstempel: Bezug %s, Einheit %s." % (code(get(ts, "reference")), code(get(ts, "unit"))))
        fr = get(conv, "framing")
        if isinstance(fr, dict):
            doc.p("Framing-Regel: %s" % code(get(fr, "rule")))
            doc.kv("Hinweis", get(fr, "notes"))


def section_services(doc, spec):
    services = get(spec, "services", default=[])
    if not services:
        return
    doc.h(2, "GATT-Services", "gatt-services")
    doc.table(["Id", "UUID", "Beschreibung"],
              [[code(get(s, "id")), code(get(s, "uuid")), para(get(s, "description", default="–"))]
               for s in services])


def section_sensors(doc, spec):
    sensors = get(spec, "sensors")
    if not isinstance(sensors, dict):
        return
    doc.h(2, "Sensoren", "sensoren")
    for key, s in sensors.items():
        doc.h(3, get(s, "label", default=key), "sensor-%s" % key)
        rows = []
        if get(s, "part_number"):
            rows.append(["Bauteil", s["part_number"]])
        if get(s, "datasheet"):
            rows.append(["Datenblatt", "<%s>" % s["datasheet"]])
        if get(s, "config_ref"):
            rows.append(["Konfiguration", "siehe [%s](#sensor-%s-config)" % (s["config_ref"], s["config_ref"])])
        if get(s, "applies_to"):
            rows.append(["Gilt für", ", ".join(code(a) for a in s["applies_to"])])
        if rows:
            doc.table(["Eigenschaft", "Wert"], rows)
        if get(s, "data"):
            render_data(doc, key, s["data"])
        if get(s, "config"):
            render_config(doc, key, s["config"])
        if get(s, "notes"):
            doc.kv("Hinweis", s["notes"])


def render_commands(doc, node, anchor_prefix):
    for cmd in get(node, "commands", default=[]):
        sel = get(cmd, "selector", default={})
        title = "Befehl %s" % code(get(cmd, "name"))
        doc.p("**%s** (Byte %s = %s)" % (title, get(sel, "offset", default="?"),
                                         code(hexval(get(sel, "value", default="?")))))
        render_frame(doc, {"fields": get(cmd, "fields", default=[])})
        if get(cmd, "notes"):
            doc.kv("Hinweis", cmd["notes"])


def section_control(doc, spec):
    control = get(spec, "control")
    if not isinstance(control, dict):
        return
    doc.h(2, "Steuerung", "steuerung")
    done = set()

    run = get(control, "run")
    if run:
        done.add("run")
        doc.h(3, get(run, "label", default="Run-Control"), "control-run")
        render_characteristic_head(doc, run, "Run-Control")
        if get(run, "critical"):
            doc.admonition("danger", "Kritisch", "Ohne Startbefehl sendet die Firmware keine Sensordaten.")
        render_config_fields(doc, get(run, "fields", default=[]))

    dl = get(control, "datalog")
    if dl:
        done.add("datalog")
        doc.h(3, get(dl, "label", default="Datalogger"), "control-datalog")
        if get(dl, "description"):
            doc.p(dl["description"])
        if get(dl, "data"):
            doc.h(4, "Daten (Auslesen)", "control-datalog-data")
            render_characteristic_head(doc, dl["data"], "Datalog-Daten")
            rec = get(dl["data"], "record")
            if isinstance(rec, dict):
                render_frame(doc, rec, "Datensatz")
                if get(rec, "notes"):
                    doc.kv("Hinweis", rec["notes"])
        cfg = get(dl, "config")
        if cfg:
            doc.h(4, "Befehle (Config)", "control-datalog-config")
            render_characteristic_head(doc, cfg, "Datalog-Config")
            wr = get(cfg, "write")
            if isinstance(wr, dict):
                doc.p("**Schreiben**")
                if get(wr, "description"):
                    doc.p(wr["description"])
                render_datalog_write(doc, get(wr, "fields", default=[]))
            rd = get(cfg, "read")
            if isinstance(rd, dict):
                doc.p("**Lesen**")
                if get(rd, "description"):
                    doc.p(rd["description"])
                render_frame(doc, {"fields": get(rd, "fields", default=[])})
        st = get(dl, "storage")
        if isinstance(st, dict):
            doc.h(4, "Speicher", "control-datalog-storage")
            doc.table(["Eigenschaft", "Wert"], [[k, v] for k, v in st.items() if k != "notes"])
            if get(st, "notes"):
                doc.kv("Hinweis", st["notes"])

    ds = get(control, "device_settings")
    if ds:
        done.add("device_settings")
        doc.h(3, get(ds, "label", default="Geräteeinstellungen"), "control-device_settings")
        render_characteristic_head(doc, ds, "Geräteeinstellungen")
        render_commands(doc, ds, "control-device_settings")

    bt = get(control, "bthome")
    if bt:
        done.add("bthome")
    # BTHome and firmware update are top-level keys in the YAML
    return done


def section_top_level_blocks(doc, spec):
    """bthome and firmware_update sit under control: in the YAML (and may move)."""
    control = get(spec, "control", default={}) or {}
    bt = get(control, "bthome")
    if isinstance(bt, dict):
        doc.h(3, get(bt, "label", default="BTHome"), "control-bthome")
        if get(bt, "description"):
            doc.p(bt["description"])
        rows = [["Format", "<%s>" % bt["format"] if get(bt, "format") else "–"],
                ["Service-Data-UUID (16 Bit)", code(get(bt, "service_data_uuid16"))],
                ["Device-Info-Byte", code(hexval(get(bt, "device_info_byte")))
                 if get(bt, "device_info_byte") is not None else "–"]]
        doc.table(["Eigenschaft", "Wert"], rows)
        objs = get(bt, "objects", default=[])
        doc.table(["Objekt-Id", "Name", "Typ", "Faktor", "Einheit"],
                  [[code(hexval(get(o, "id"))), code(get(o, "name")), code(get(o, "type")),
                    get(o, "factor", default="–"), get(o, "unit", default="–")] for o in objs])
        if get(bt, "notes"):
            doc.kv("Hinweis", bt["notes"])

    fu = get(control, "firmware_update")
    if isinstance(fu, dict):
        doc.h(3, get(fu, "label", default="Firmware-Update"), "control-firmware_update")
        doc.table(["Eigenschaft", "Wert"], [["Transport", get(fu, "transport")],
                                             ["Service-UUID", code(get(fu, "service_uuid"))]])
        if get(fu, "notes"):
            doc.kv("Hinweis", fu["notes"])

    known = {"run", "datalog", "device_settings", "bthome", "firmware_update"}
    for key, node in control.items():
        if key in known or not isinstance(node, dict):
            continue
        doc.h(3, get(node, "label", default=key), "control-%s" % key)
        if get(node, "characteristic"):
            render_characteristic_head(doc, node, key)
        for tkey in ("description", "notes"):
            if get(node, tkey):
                doc.p(node[tkey])


def render_datalog_write(doc, fields):
    rows = []
    for f in fields:
        values = get(f, "values", default=[])
        bits = get(f, "bits", default=[])
        meaning = get(f, "meaning_by_command", default={})
        parts = [value_line(v) for v in values]
        parts += ["Bit %s (%s) = %s%s" % (b.get("bit"), code(hexval(b.get("mask"))),
                                          get(b, "label", default="–"),
                                          " [Sensor: %s]" % b["sensor"] if get(b, "sensor") else "")
                  for b in bits]
        for cmd, m in (meaning or {}).items():
            text = "Befehl %s: %s" % (code(hexval(cmd)), get(m, "label", default="–"))
            if get(m, "unit"):
                text += " [%s]" % m["unit"]
            if get(m, "default_if_zero") is not None:
                text += ", Standard bei 0: %s" % m["default_if_zero"]
            if get(m, "notes"):
                text += " (%s)" % para(m["notes"])
            parts.append(text)
        rows.append([get(f, "offset", default="–"), code(get(f, "name")), code(get(f, "type")),
                     "<br>".join(parts) if parts else "–"])
    doc.raw_table(["Offset", "Feld", "Typ", "Werte"], rows)
    for f in fields:
        details = []
        if get(f, "label"):
            details.append("Bedeutung: %s" % f["label"])
        if get(f, "used_by"):
            details.append("Verwendet von Befehl: " + ", ".join(code(hexval(x)) for x in f["used_by"]))
        for v in get(f, "values", default=[]):
            if get(v, "description"):
                details.append("Wert %s: %s" % (hexval(v.get("value")), para(v["description"])))
        if get(f, "notes"):
            details.append("Hinweis: %s" % para(f["notes"]))
        if details:
            doc.p("**Feld %s**" % code(get(f, "name")))
            doc.bullets(details)


def step_text(step):
    parts = []
    if get(step, "action"):
        parts.append(code(step["action"]))
    if get(step, "target"):
        parts.append(code(step["target"]))
    if get(step, "value") is not None:
        parts.append("= " + code(hexval(step["value"])))
    text = " ".join(parts)
    if get(step, "note"):
        text += " – " + para(step["note"])
    return text or "–"


def section_workflows(doc, spec):
    wf = get(spec, "workflows")
    if not isinstance(wf, dict):
        return
    doc.h(2, "Abläufe", "workflows")
    for key, w in wf.items():
        doc.h(3, key.replace("_", " "), "workflow-%s" % key)
        if get(w, "description"):
            doc.p(w["description"])
        steps = get(w, "steps", default=[])
        if steps:
            doc.numbered([step_text(s) for s in steps])
        pit = get(w, "pitfalls", default=[])
        if pit:
            doc.p("**Fallstricke**")
            doc.bullets([para(x) for x in pit])


def generate(spec):
    types = get(spec, "conventions", "types", default={}) or {}
    doc = Doc(types)
    section_header(doc, spec)
    section_device(doc, spec)
    section_services(doc, spec)
    section_sensors(doc, spec)
    section_control(doc, spec)
    section_top_level_blocks(doc, spec)
    section_workflows(doc, spec)
    return doc.text()


# --------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--yaml", type=Path, default=DEFAULT_YAML, help="phyfob-interface.yaml")
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT, help="Markdown file to write")
    ap.add_argument("--check", action="store_true",
                    help="write nothing; exit 1 if the file on disk differs")
    args = ap.parse_args()

    try:
        spec = yaml.safe_load(args.yaml.read_text(encoding="utf-8"))
    except (OSError, yaml.YAMLError) as exc:
        print("cannot read %s: %s" % (args.yaml, exc), file=sys.stderr)
        return 2
    if not isinstance(spec, dict):
        print("%s: top level is not a mapping" % args.yaml, file=sys.stderr)
        return 2

    new = generate(spec)

    if args.check:
        try:
            old = args.out.read_text(encoding="utf-8").replace("\r\n", "\n")
        except OSError:
            print("%s is missing - run python tools/gen_ble_docs.py" % args.out, file=sys.stderr)
            return 1
        if old != new:
            diff = difflib.unified_diff(old.splitlines(), new.splitlines(), "on disk", "generated",
                                        lineterm="", n=1)
            print("\n".join(list(diff)[:40]), file=sys.stderr)
            print("\n%s is out of date - run python tools/gen_ble_docs.py" % args.out, file=sys.stderr)
            return 1
        print("%s is up to date" % args.out)
        return 0

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(new)
    print("wrote %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
