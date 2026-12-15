"""Machine readable description of the phyphox:mini BLE interface (firmware v2).

UUIDs, config byte layouts, value tables and frame layouts are read from
phyfob-interface.yaml in the repository root, which is the source of truth
for the protocol. That way there is nothing to keep in sync by hand: the
test scripts use the names defined here (spec.BMP_DATA, spec.LSM_RATES, ...)
and the values come from the YAML.

What the YAML only describes in prose stays in this file and is marked as
such below (frames per packet of the BMP581, layout of the device info, the
limits of the connection parameters). Helpers that build payloads
(lsm_config(), conn_params(), ...) are written by hand.

Needs PyYAML (pip install pyyaml). Set PHYFOB_INTERFACE_YAML to use another
copy of the interface file.
"""
import os
import struct

try:
    import yaml
except ImportError as exc:                        # pragma: no cover
    raise ImportError("PyYAML fehlt: pip install pyyaml (spec.py liest die UUIDs "
                      "aus phyfob-interface.yaml)") from exc


def _find_yaml():
    env = os.environ.get("PHYFOB_INTERFACE_YAML")
    if env:
        return env
    # tests/ble/minitest/spec.py -> repository root
    here = os.path.dirname(os.path.abspath(__file__))
    return os.path.join(here, "..", "..", "..", "phyfob-interface.yaml")


YAML_PATH = os.path.normpath(_find_yaml())
if not os.path.exists(YAML_PATH):
    raise FileNotFoundError(f"phyfob-interface.yaml nicht gefunden: {YAML_PATH} "
                            f"(Pfad per PHYFOB_INTERFACE_YAML ueberschreibbar)")
with open(YAML_PATH, encoding="utf-8") as _f:
    IFACE = yaml.safe_load(_f)

_SENSORS = IFACE["sensors"]
_CONTROL = IFACE["control"]


def _field(fields, name):
    """The entry with this name in a YAML list of fields."""
    for f in fields:
        if f.get("name") == name:
            return f
    raise KeyError(name)


def _values(field, key):
    """{value: field[key]} from a YAML `values:` list."""
    return {v["value"]: v[key] for v in field["values"]}


def sig_uuid(short):
    """Bluetooth SIG 16 bit UUID in its 128 bit form."""
    return f"0000{short:04x}-0000-1000-8000-00805f9b34fb"


# --- GATT: services and characteristics ------------------------------------
SENSOR_SERVICE = next(s["uuid"] for s in IFACE["services"] if s["id"] == "sensor_data")
RUN_SERVICE = next(s["uuid"] for s in IFACE["services"] if s["id"] == "run_control")
BATTERY_SERVICE = next(s["uuid"] for s in IFACE["services"] if s["id"] == "battery")
# MCUmgr SMP, only present in a build with bootloader
SMP_SERVICE = _CONTROL["firmware_update"]["service_uuid"]

RUN_CONTROL = _CONTROL["run"]["characteristic"]

BMP_DATA = _SENSORS["bmp581"]["data"]["characteristic"]
BMP_CFG = _SENSORS["bmp581"]["config"]["characteristic"]
ACC_DATA = _SENSORS["lsm6dsr_accelerometer"]["data"]["characteristic"]
GYR_DATA = _SENSORS["lsm6dsr_gyroscope"]["data"]["characteristic"]
LSM_CFG = _SENSORS["lsm6dsr_shared_config"]["config"]["characteristic"]
HDC_DATA = _SENSORS["hdc1080"]["data"]["characteristic"]
HDC_CFG = _SENSORS["hdc1080"]["config"]["characteristic"]
STCC4_DATA = _SENSORS["stcc4"]["data"]["characteristic"]
STCC4_CFG = _SENSORS["stcc4"]["config"]["characteristic"]
DATALOG_DATA = _CONTROL["datalog"]["data"]["characteristic"]
DATALOG_CFG = _CONTROL["datalog"]["config"]["characteristic"]
DEVICE_INFO = _CONTROL["device_info"]["characteristic"]
DEVICE_CFG = _CONTROL["device_settings"]["characteristic"]

# Standard characteristics. The Battery Level UUID is in the YAML, the strings
# of the Device Information Service only in prose (2A24/2A26/2A29).
BATTERY_LEVEL = _SENSORS["battery"]["data"]["characteristic"]
DIS_MODEL = sig_uuid(0x2A24)
DIS_FIRMWARE = sig_uuid(0x2A26)
DIS_MANUFACTURER = sig_uuid(0x2A29)
GAP_DEVICE_NAME = sig_uuid(0x2A00)

ALL_PHYFOB_CHARS = [
    RUN_CONTROL, BMP_DATA, BMP_CFG, GYR_DATA, ACC_DATA, LSM_CFG,
    HDC_DATA, HDC_CFG, STCC4_DATA, STCC4_CFG, DATALOG_DATA, DATALOG_CFG,
    DEVICE_INFO, DEVICE_CFG,
]

# GATT properties as the YAML lists them. Data characteristics are notify only
# in v2 (reading them was meaningless in v1), config characteristics return the
# configuration in effect.
PROPERTIES = {
    BMP_DATA: set(_SENSORS["bmp581"]["data"]["properties"]),
    BMP_CFG: set(_SENSORS["bmp581"]["config"]["properties"]),
    ACC_DATA: set(_SENSORS["lsm6dsr_accelerometer"]["data"]["properties"]),
    GYR_DATA: set(_SENSORS["lsm6dsr_gyroscope"]["data"]["properties"]),
    LSM_CFG: set(_SENSORS["lsm6dsr_shared_config"]["config"]["properties"]),
    HDC_DATA: set(_SENSORS["hdc1080"]["data"]["properties"]),
    HDC_CFG: set(_SENSORS["hdc1080"]["config"]["properties"]),
    STCC4_DATA: set(_SENSORS["stcc4"]["data"]["properties"]),
    STCC4_CFG: set(_SENSORS["stcc4"]["config"]["properties"]),
    DATALOG_DATA: set(_CONTROL["datalog"]["data"]["properties"]),
    DATALOG_CFG: set(_CONTROL["datalog"]["config"]["properties"]),
    RUN_CONTROL: set(_CONTROL["run"]["properties"]),
    DEVICE_INFO: set(_CONTROL["device_info"]["properties"]),
    DEVICE_CFG: set(_CONTROL["device_settings"]["properties"]),
}

# --- ATT errors ------------------------------------------------------------
ATT_VALUE_NOT_ALLOWED = 0x13       # rejected config / command, v2
ATT_INVALID_LENGTH = 0x0D          # datalog command frame longer than 7 bytes

# --- device info (cddf1021) ------------------------------------------------
# YAML (prose): uint8 protocol version, uint8 firmware major/minor/patch,
# uint32le number of live notifications dropped on this connection.
DEVICE_INFO_FORMAT = "<BBBBI"
PROTOCOL_VERSION = 2
FIRMWARE_VERSION = tuple(int(x) for x in IFACE["firmware_version"].split("."))

# --- connection parameters (cddf1022, command 0x01) ------------------------
DEVICE_CMD_CONN_PARAMS = 0x01
DEVICE_CMD_NAME_REVERSED = 0x02
DEVICE_CMD_NAME = 0x03
# Limits the firmware enforces (YAML prose, device_settings.c): minimum
# interval 6 units (7.5 ms), min <= max, timeout at least 10 units (100 ms).
CONN_MIN_INTERVAL_UNITS = 6
CONN_MIN_TIMEOUT_UNITS = 10
NAME_MAX_CHARS = 8


def conn_params(interval_min_ms=30.0, interval_max_ms=30.0, latency=0,
                timeout_ms=2500):
    """Payload asking the fob for new connection parameters.

    The firmware keeps every field in a single byte: intervals in 1.25 ms
    steps, the supervision timeout in 10 ms steps - so at most 2550 ms.
    The firmware rejects (ATT error 0x13) an interval below 7.5 ms, a minimum
    above the maximum and a timeout below 100 ms; this function raises
    ValueError for the same cases so a typo shows up before the write.
    Once accepted, the request stays in force until the connection ends and
    replaces the firmware's own choice.
    """
    fields = {
        "interval_min": round(interval_min_ms / 1.25),
        "interval_max": round(interval_max_ms / 1.25),
        "latency": int(latency),
        "timeout": round(timeout_ms / 10),
    }
    for name, value in fields.items():
        if not 0 <= value <= 255:
            raise ValueError(f"{name}={value} passt nicht in ein Byte")
    if fields["interval_min"] < CONN_MIN_INTERVAL_UNITS:
        raise ValueError("Intervall unter 7,5 ms lehnt die Firmware ab")
    if fields["interval_min"] > fields["interval_max"]:
        raise ValueError("interval_min ist groesser als interval_max")
    if fields["timeout"] < CONN_MIN_TIMEOUT_UNITS:
        raise ValueError("Timeout unter 100 ms lehnt die Firmware ab")
    return bytes([DEVICE_CMD_CONN_PARAMS, fields["interval_min"],
                  fields["interval_max"], fields["latency"], fields["timeout"]])


# --- run control -----------------------------------------------------------
_RUN_CMDS = {v["label"]: v["value"] for v in _CONTROL["run"]["fields"][0]["values"]}
RUN_START = _RUN_CMDS["start"]     # resets the time reference and opens the notification gate
RUN_CLEAR = _RUN_CMDS["clear"]     # closes it again and arms the next start

# --- LSM6DSR ---------------------------------------------------------------
_LSM_FIELDS = _SENSORS["lsm6dsr_shared_config"]["config"]["fields"]
_LSM_ENABLE = _field(_LSM_FIELDS, "enable")
LSM_ACC_BIT, LSM_GYR_BIT = (b["mask"] for b in _LSM_ENABLE["bits"])
LSM_FORMAT_FLOAT, LSM_FORMAT_INT16 = 0x00, 0x01

# rate byte -> nominal ODR in Hz
LSM_RATES = _values(_field(_LSM_FIELDS, "rate"), "hz")

# range byte -> full scale
LSM_ACC_RANGES = _values(_field(_LSM_FIELDS, "range_acc"), "g")             # g
LSM_GYR_RANGES = _values(_field(_LSM_FIELDS, "range_gyr"), "dps")           # deg/s

# Datasheet sensitivities, mg/LSB and mdps/LSB. Deliberately not taken from
# the YAML (which has rounded factors in m/s^2): the range test compares the
# firmware against the datasheet.
LSM_ACC_MG_PER_LSB = {0x00: 0.061, 0x02: 0.122, 0x03: 0.244, 0x01: 0.488}
LSM_GYR_MDPS_PER_LSB = {0x02: 4.375, 0x00: 8.75, 0x04: 17.5,
                        0x08: 35.0, 0x0C: 70.0, 0x01: 140.0}

_LSM_EVENT = _field(_LSM_FIELDS, "event_size")
LSM_FLOAT_MAX_EVENT_SIZE = _LSM_EVENT["maximum_by_format"][0]    # packet buffer holds 15 frames
LSM_INT16_MAX_EVENT_SIZE = _LSM_EVENT["maximum_by_format"][1]    # 4 + 6*40 = 244 bytes, the ATT limit
LSM_DEFAULT = bytes(f.get("default", 0) for f in _LSM_FIELDS) + b"\x00"   # incl. byte 6


def lsm_config(enable, rate, range_acc=0x01, range_gyr=0x02,
               fmt=LSM_FORMAT_FLOAT, event_size=15):
    """The seven config bytes of cddf1002 (byte 6 is accepted and ignored)."""
    return bytes([enable, rate, range_acc, range_gyr, fmt, event_size, 0x00])


# --- BMP581 ----------------------------------------------------------------
_BMP_FIELDS = _SENSORS["bmp581"]["config"]["fields"]
BMP_OFF, BMP_ON = 0x00, 0x01
BMP_OVERSAMPLING = _values(_field(_BMP_FIELDS, "oversampling_p"), "factor")
BMP_IIR = _values(_field(_BMP_FIELDS, "iir"), "coefficient")
BMP_MAX_CODE = max(BMP_OVERSAMPLING)             # 7, also the highest IIR code
BMP_DEFAULT = bytes(f["default"] for f in _BMP_FIELDS)
# How many 12 byte frames the firmware packs per notification, by oversampling.
# The YAML gives this only as prose ("1x: 10 frames, 2x: 6, 4x: 4, 8x: 3,
# 16x: 2, 32x and above: 1"); the table in bmp581_apply_config() agrees.
BMP_FRAMES_PER_PACKET = {0x00: 10, 0x01: 6, 0x02: 4, 0x03: 3,
                         0x04: 2, 0x05: 1, 0x06: 1, 0x07: 1}


def bmp_config(enable, oversampling=0x00, iir=0x01):
    return bytes([enable, oversampling, iir])


# --- HDC1080 and STCC4 -----------------------------------------------------
_HDC_FIELDS = _SENSORS["hdc1080"]["config"]["fields"]
_STCC4_FIELDS = _SENSORS["stcc4"]["config"]["fields"]
HDC_MIN_INTERVAL_MS = _field(_HDC_FIELDS, "interval")["minimum_ms"]
STCC4_MIN_INTERVAL_MS = _field(_STCC4_FIELDS, "interval")["minimum_ms"]
HDC_DEFAULT = bytes(f["default"] for f in _HDC_FIELDS)
STCC4_DEFAULT = bytes(f["default"] for f in _STCC4_FIELDS)
STCC4_CALIBRATION = next(v["value"] for v in _field(_STCC4_FIELDS, "enable")["values"]
                         if "recalibration" in v["label"])


def interval_config(enable, interval_ms, minimum_ms):
    """Both sensors take the interval as a multiple of 100 ms in byte 1."""
    steps = max(1, round(interval_ms / 100))
    if steps > 255:
        raise ValueError(f"{interval_ms} ms exceeds the 25500 ms the byte can hold")
    effective = max(steps * 100, minimum_ms)
    return bytes([enable, steps]), effective


# --- datalog ---------------------------------------------------------------
_DL_WRITE = _CONTROL["datalog"]["config"]["write"]["fields"]
_DL_CMDS = {v["label"]: v["value"] for v in _field(_DL_WRITE, "command")["values"]}
DL_STOP, DL_START = _DL_CMDS["stop"], _DL_CMDS["start environment logging"]
DL_DUMP, DL_ERASE = _DL_CMDS["dump environment log"], _DL_CMDS["erase"]
DL_BTHOME = _DL_CMDS["BTHome advertising"]
DL_MOTION_START = _DL_CMDS["arm motion recording"]
DL_MOTION_DUMP = _DL_CMDS["dump motion recording"]
DL_CMD_MAX_LEN = 7                 # 0x05; every other command is 4 bytes
_DL_BITS = {b["label"]: b["mask"] for b in _field(_DL_WRITE, "mask")["bits"]}
DL_CO2, DL_TEMP = _DL_BITS["CO2"], _DL_BITS["temperature"]
DL_HUMIDITY, DL_PRESSURE = _DL_BITS["humidity"], _DL_BITS["pressure"]
DL_ALL = DL_CO2 | DL_TEMP | DL_HUMIDITY | DL_PRESSURE
# (mask bit, field name) in the order the fields follow the timestamp
DL_FIELDS = [(f["present_if_mask_bit"], f["name"])
             for f in sorted((f for f in _CONTROL["datalog"]["data"]["record"]["fields"]
                              if "present_if_mask_bit" in f), key=lambda f: f["order"])]
DL_CAPACITY_RECORDS = _CONTROL["datalog"]["storage"]["capacity_records"]


def datalog_command(cmd, mask=0, param=0):
    return bytes([cmd, mask, param & 0xFF, (param >> 8) & 0xFF])


def datalog_record_size(mask):
    return 4 + 4 * bin(mask & 0x0F).count("1")


# --- motion datalog ----------------------------------------------------------
_DL_READ = _CONTROL["datalog"]["config"]["read"]["fields"]
_MOTION_START = _CONTROL["datalog"]["config"]["write"]["motion_start"]["fields"]
_MOTION_BITS = {b["label"]: b["mask"] for b in _field(_MOTION_START, "sensors")["bits"]}
MOTION_ACC, MOTION_GYR = _MOTION_BITS["acceleration"], _MOTION_BITS["angular rate"]
MOTION_RATES = {v["value"]: v["label"] for v in _field(_MOTION_START, "rate")["values"]}
_MODES = _field(_DL_READ, "mode")["values"]
DL_MODE_ENV = next(k for k, v in _MODES.items() if v == "environment")
DL_MODE_MOTION = next(k for k, v in _MODES.items() if v == "motion")
# motion_state / end_reason in the state read
MOTION_IDLE, MOTION_ARMED, MOTION_WAITING, MOTION_RECORDING = 0, 1, 2, 3
END_NONE, END_CONNECT, END_AUTOSTOP, END_RESET, END_STOP = 0, 1, 2, 3, 4
assert set(_field(_DL_READ, "motion_state")["values"]) == {0, 1, 2, 3}
assert set(_field(_DL_READ, "end_reason")["values"]) == {0, 1, 2, 3, 4}
_MCAP = _CONTROL["datalog"]["storage"]["capacity_motion_samples"]
MOTION_SAMPLES_BOTH, MOTION_SAMPLES_ONE = _MCAP["both_sensors"], _MCAP["one_sensor"]
DATALOG_STATE_SIZE = max(f["offset"] + (4 if "32" in f["type"] else 2 if "16" in f["type"] else 1)
                         for f in _DL_READ)                         # 37
DATALOG_STATE_SIZE_V1 = 5          # firmware 1.1.x
DATALOG_STATE_SIZE_120 = 33        # firmware 1.2.0


def motion_start_command(sensors, delay_s=0, rate=0x05, range_acc=0x02, range_gyr=0x04):
    """0x05: arm one recording, begins at the next disconnect (7 bytes)."""
    return bytes([DL_MOTION_START, sensors, delay_s & 0xFF, (delay_s >> 8) & 0xFF,
                  rate, range_acc, range_gyr])


def motion_dump_command(recording=0):
    """0x06: send recording n (0 = newest)."""
    return datalog_command(DL_MOTION_DUMP, 0, recording)


def motion_record_size(sensors):
    """float32 t, then x, y, z per sensor (acceleration first)."""
    return 4 + 12 * bin(sensors & 0x03).count("1")


def motion_record_fields(sensors):
    names = ["t"]
    if sensors & MOTION_ACC:
        names += ["ax", "ay", "az"]
    if sensors & MOTION_GYR:
        names += ["gx", "gy", "gz"]
    return names


def parse_datalog_state(raw):
    """Read of cddf1011. "motion" is None for firmware 1.1.x (5 bytes),
    "capacity" None up to 1.2.0 (33 bytes)."""
    if len(raw) < DATALOG_STATE_SIZE_V1:
        return None
    s = {"running": raw[0], "mask": raw[1],
         "interval_s": struct.unpack_from("<H", raw, 2)[0], "bthome": raw[4],
         "motion": None}
    if len(raw) >= DATALOG_STATE_SIZE_120:
        s["motion"] = {
            "mode": raw[5], "state": raw[6], "end_reason": raw[7],
            "sensors": raw[8], "rate": raw[9], "range_acc": raw[10], "range_gyr": raw[11],
            "delay_s": struct.unpack_from("<H", raw, 12)[0],
            "samples": struct.unpack_from("<I", raw, 14)[0],
            "recordings": struct.unpack_from("<H", raw, 18)[0],
            "utc_start": struct.unpack_from("<I", raw, 20)[0],
            "duration_ms": struct.unpack_from("<I", raw, 24)[0],
            "flags": raw[28],
            "period_ns": struct.unpack_from("<I", raw, 29)[0],
            "capacity": (struct.unpack_from("<I", raw, 33)[0]
                         if len(raw) >= DATALOG_STATE_SIZE else None),
        }
    return s


# --- run control event with wall-clock time (cddf0004) -----------------------
# The phyphox app writes 17 bytes: event type (uint8), experiment time (int64,
# ms), system time (int64, ms since 1970-01-01 UTC), both int64 BIG endian.
# The layout is in the YAML (control.run.event_frame) once it has that entry;
# the accepted range of the system time (2020-01-01 .. 2100-01-01) is only
# prose there. NOT YET VERIFIED with the real phyphox app.
EVENT_FRAME_FORMAT = ">Bqq"
EVENT_FRAME_SIZE = struct.calcsize(EVENT_FRAME_FORMAT)             # 17
_EVENT_FRAME = _CONTROL["run"].get("event_frame")
if _EVENT_FRAME:
    assert _EVENT_FRAME["size_bytes"] == EVENT_FRAME_SIZE, "YAML event frame size does not add up"
EVENT_UTC_MIN_S = 1577836800        # 2020-01-01T00:00:00Z
EVENT_UTC_MAX_S = 4102444800        # 2100-01-01T00:00:00Z


def phyphox_event(event, utc_ms=None, experiment_ms=0):
    """The bytes the phyphox app writes to cddf0004. Without utc_ms only the
    event type is sent, as a script does: that carries no wall-clock time."""
    if utc_ms is None:
        return bytes([event])
    if not EVENT_UTC_MIN_S * 1000 <= utc_ms < EVENT_UTC_MAX_S * 1000:
        raise ValueError("the firmware ignores a time outside 2020..2100")
    return struct.pack(EVENT_FRAME_FORMAT, event, experiment_ms, utc_ms)


# --- live stream frame layouts ---------------------------------------------
_STRUCT = {"float32le": "f", "int16le": "h", "uint8": "B", "uint16le": "H",
           "uint32le": "I", "int32le": "i"}


def _frame(frame):
    """(struct format, field names, frame size) from a YAML frame description."""
    fields = sorted(frame["fields"], key=lambda f: f["offset"])
    fmt = "<" + "".join(_STRUCT[f["type"]] for f in fields)
    assert struct.calcsize(fmt) == frame["size_bytes"], "YAML frame size does not add up"
    return fmt, [f["name"] for f in fields], frame["size_bytes"]


FRAMES = {
    "bmp581": _frame(_SENSORS["bmp581"]["data"]["frame"]),
    "hdc1080": _frame(_SENSORS["hdc1080"]["data"]["frame"]),
    "stcc4": _frame(_SENSORS["stcc4"]["data"]["frame"]),
    "lsm_float": _frame(_SENSORS["lsm6dsr_accelerometer"]["data"]["formats"]["float"]["frame"]),
}

# plausible ranges for a device sitting on a desk, used for sanity checks
PLAUSIBLE = {
    "pressure": (800.0, 1100.0),        # hPa
    "temperature": (-10.0, 60.0),       # degC
    "humidity": (0.0, 100.0),           # %RH
    "co2": (250.0, 10000.0),            # ppm
    "battery": (0.0, 100.0),            # %
}
