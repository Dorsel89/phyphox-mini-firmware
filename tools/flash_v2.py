#!/usr/bin/env python3
"""Flash firmware v2 (MCUboot + signed application) over SWD with a J-Link.

Meant for the one-time move of a board from firmware v1 to v2 (new flash
layout, new bootloader, new signature type) and for programming new boards.
All later updates go over Bluetooth.

    python tools/flash_v2.py --allow-dev-key          # one board, keeps its name
    python tools/flash_v2.py --serial A19             # new board: also write the serial
    python tools/flash_v2.py --loop                   # many boards, one after another
    python tools/flash_v2.py --dry-run                # check the hex files, print the commands

What it does per board:
  1. read the two UICR words that hold the name (0x10001080 serial, 0x10001084
     custom name of firmware v1),
  2. erase the code flash page by page (0x00000-0x80000) - NOT the UICR, so the
     name survives; --eraseall / --recover / --chiperase are never used,
  3. program the bootloader and the signed application, each with verify,
  4. write the serial if the board has none yet and --serial was given,
  5. read the UICR again and compare it with step 1,
  6. reset, so the board runs (nrfjprog halts the CPU for memory access).

The external flash cannot be reached over SWD. Whatever firmware v1 left
there (datalog, old update image) is still present when v2 starts for the
first time.

NOT TESTED ON HARDWARE YET: written from the nrfjprog documentation without a
board at hand. Try it on a single board first.
"""

import argparse
import csv
import datetime
import json
import re
import subprocess
import sys
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

# Flash layout of v2, see boards/phyphox/phyfob/phyfob.dts (boot_partition,
# slot0_partition). It must never change once boards are in the field.
CODE_FLASH_END = 0x80000
BOOT_START, BOOT_END = 0x00000, 0x0E000
SLOT0_START, SLOT0_END = 0x0E000, 0x80000

UICR_SERIAL = 0x10001080       # NRF_UICR->CUSTOMER[0]: letter << 16 | number
UICR_V1_NAME = 0x10001084      # NRF_UICR->CUSTOMER[1]: custom name of firmware v1
BLANK = 0xFFFFFFFF

MCUBOOT_HEX = Path("mcuboot/zephyr/zephyr.hex")
APP_HEX = Path("app/zephyr/zephyr.signed.hex")
DFU_ZIP = Path("dfu_application.zip")
SYSBUILD_CONFIG = Path("zephyr/.config")


class FlashError(Exception):
    pass


# --- hex files ---------------------------------------------------------------
def hex_range(path):
    """Lowest and highest (exclusive) address an Intel HEX file writes to."""
    base = 0
    low, high = None, None
    for number, line in enumerate(path.read_text().splitlines(), start=1):
        line = line.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise FlashError(f"{path}: Zeile {number} ist kein Intel-HEX-Record")
        record = bytes.fromhex(line[1:])
        if sum(record) & 0xFF:
            raise FlashError(f"{path}: Prüfsumme in Zeile {number} falsch")
        count, offset, kind = record[0], int.from_bytes(record[1:3], "big"), record[3]
        data = record[4:4 + count]
        if kind == 0x00 and count:
            start = base + offset
            low = start if low is None else min(low, start)
            high = start + count if high is None else max(high, start + count)
        elif kind == 0x02:
            base = int.from_bytes(data, "big") << 4
        elif kind == 0x04:
            base = int.from_bytes(data, "big") << 16
    if low is None:
        raise FlashError(f"{path}: enthält keine Daten")
    return low, high


def check_hex(path, start, end, what):
    """Refuse a hex file that would write outside its partition (or into the UICR)."""
    if not path.is_file():
        raise FlashError(f"{what} fehlt: {path}\n"
                         "Erst mit Bootloader bauen: west build -b phyfob/nrf52832 "
                         "-d build_v2_fota --sysbuild app")
    low, high = hex_range(path)
    if low < start or high > end:
        raise FlashError(f"{what} ({path.name}) belegt 0x{low:05X}-0x{high:05X}, "
                         f"erlaubt ist 0x{start:05X}-0x{end:05X}. Nicht geflasht.")
    return low, high


def uses_default_key(build_dir):
    """True if the build signed with the public key that ships with MCUboot."""
    config = build_dir / SYSBUILD_CONFIG
    if not config.is_file():
        return None
    match = re.search(r'^SB_CONFIG_BOOT_SIGNATURE_KEY_FILE="(.*)"$',
                      config.read_text(), re.MULTILINE)
    if not match:
        return None
    key = match.group(1).replace("\\", "/")
    return key == "" or "/bootloader/mcuboot/root-" in key


def image_version(build_dir):
    """Version in the MCUboot image header, from the manifest of the update package."""
    try:
        with zipfile.ZipFile(build_dir / DFU_ZIP) as package:
            manifest = json.loads(package.read("manifest.json"))
        return manifest["files"][0].get("version_MCUBOOT", "?")
    except (OSError, KeyError, IndexError, ValueError, zipfile.BadZipFile):
        return "?"


# --- nrfjprog ----------------------------------------------------------------
class Probe:
    def __init__(self, snr=None, dry_run=False):
        self.base = ["nrfjprog", "--family", "NRF52"]
        if snr:
            self.base += ["--snr", str(snr)]
        self.dry_run = dry_run

    def run(self, *args, step):
        command = self.base + [str(a) for a in args]
        if self.dry_run:
            print("   [dry-run]", " ".join(command))
            return ""
        try:
            result = subprocess.run(command, capture_output=True, text=True, timeout=180)
        except FileNotFoundError:
            raise FlashError("nrfjprog nicht gefunden (nRF Command Line Tools installieren)")
        except subprocess.TimeoutExpired:
            raise FlashError(f"{step}: nrfjprog antwortet nicht (Zeitüberschreitung)")
        if result.returncode != 0:
            detail = (result.stderr or result.stdout).strip()
            raise FlashError(f"{step} fehlgeschlagen (nrfjprog Exit-Code "
                             f"{result.returncode}):\n{detail}")
        return result.stdout

    def read_words(self, address, count, step):
        """Read 32 bit words; nrfjprog prints '0x10001080: 0044002A FFFFFFFF |..|'."""
        if self.dry_run:
            self.run("--memrd", hex(address), "--w", 32, "--n", 4 * count, step=step)
            return [BLANK] * count
        out = self.run("--memrd", hex(address), "--w", 32, "--n", 4 * count, step=step)
        words = []
        for line in out.splitlines():
            if ":" not in line:
                continue
            payload = line.split(":", 1)[1].split("|", 1)[0]
            words += [int(w, 16) for w in re.findall(r"\b[0-9A-Fa-f]{8}\b", payload)]
        if len(words) != count:
            raise FlashError(f"{step}: unerwartete Ausgabe von nrfjprog:\n{out}")
        return words


# --- name --------------------------------------------------------------------
def serial_word(text):
    """'A19' -> 0x00410013, the format flash.bat of firmware v1 wrote."""
    match = re.fullmatch(r"([A-Za-z])(\d{1,2})", text)
    if not match or int(match.group(2)) == 0:
        raise argparse.ArgumentTypeError(
            "Seriennummer als Buchstabe + Nummer 1-99, z. B. A19")
    return (ord(match.group(1)) << 16) | int(match.group(2))


def serial_text(word):
    """Name suffix the firmware derives from the word (ble/device_name.c)."""
    number, letter = word & 0xFFFF, (word >> 16) & 0xFF
    if number in (0, 0xFFFF) or not 0x20 <= letter < 0x7F:
        return "#00 (keine Seriennummer)"
    return f"{chr(letter)}{number % 100:02d}"


def v1_name_text(word):
    chars = [(word >> shift) & 0xFF for shift in (24, 16, 8, 0)]
    if word == BLANK or not all(0x20 <= c < 0x7F for c in chars):
        return ""
    return "".join(chr(c) for c in chars)


# --- one board ---------------------------------------------------------------
def flash_board(probe, build_dir, new_serial):
    """Returns a dict for the history file. Raises FlashError with the failed step."""
    info = {"serial": "", "v1_name": "", "uicr_before": "", "uicr_after": ""}

    print("1/6 Namen aus dem UICR lesen ...")
    serial, v1_name = probe.read_words(UICR_SERIAL, 2, "UICR lesen")
    info["uicr_before"] = f"{serial:08X} {v1_name:08X}"
    info["serial"] = serial_text(serial)
    info["v1_name"] = v1_name_text(v1_name)
    print(f"    Seriennummer: {info['serial']}"
          + (f", eigener Name aus v1: {info['v1_name']}" if info["v1_name"] else ""))

    write_serial = None
    if new_serial is not None and not probe.dry_run:
        if serial == BLANK:
            write_serial = new_serial
        elif serial != new_serial:
            raise FlashError(
                f"Das Board hat schon die Seriennummer {serial_text(serial)}. Sie lässt sich "
                "nur nach dem Löschen des UICR ändern - das macht dieses Skript nicht. "
                "Ohne --serial aufrufen, um den Namen zu behalten.")
    elif new_serial is not None:
        write_serial = new_serial
    elif serial == BLANK and not probe.dry_run:
        print("    Hinweis: Das Board hat keine Seriennummer und meldet sich als "
              "'phyphox:mini #00'. Mit --serial <Buchstabe><Nr> vergeben.")

    print("2/6 Programmspeicher löschen (UICR bleibt) ...")
    probe.run("--erasepage", f"0x0-{CODE_FLASH_END:#x}", step="Löschen")

    print("3/6 Bootloader schreiben ...")
    probe.run("--program", build_dir / MCUBOOT_HEX, "--verify", step="Bootloader schreiben")
    print("4/6 Anwendung schreiben ...")
    probe.run("--program", build_dir / APP_HEX, "--verify", step="Anwendung schreiben")

    expected = serial
    if write_serial is not None:
        print(f"    Seriennummer {serial_text(write_serial)} schreiben ...")
        probe.run("--memwr", hex(UICR_SERIAL), "--val", f"{write_serial:#010x}",
                  step="Seriennummer schreiben")
        expected = write_serial

    print("5/6 UICR prüfen ...")
    serial_after, v1_name_after = probe.read_words(UICR_SERIAL, 2, "UICR prüfen")
    info["uicr_after"] = f"{serial_after:08X} {v1_name_after:08X}"
    if not probe.dry_run and (serial_after != expected or v1_name_after != v1_name):
        raise FlashError(
            f"UICR hat sich unerwartet geändert: vorher {info['uicr_before']}, "
            f"jetzt {info['uicr_after']}, erwartet {expected:08X} {v1_name:08X}.")
    info["serial"] = serial_text(serial_after if not probe.dry_run else expected)

    print("6/6 Reset ...")
    probe.run("--reset", step="Reset")
    return info


def append_history(path, row):
    fields = ["time", "result", "serial", "v1_name", "version", "dev_key",
              "uicr_before", "uicr_after", "error"]
    new_file = not path.exists()
    with path.open("a", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=fields)
        if new_file:
            writer.writeheader()
        writer.writerow({key: row.get(key, "") for key in fields})


def main():
    parser = argparse.ArgumentParser(
        description="Firmware v2 (Bootloader + Anwendung) per J-Link flashen; "
                    "der Gerätename im UICR bleibt erhalten.")
    parser.add_argument("--build-dir", type=Path, default=REPO / "build_v2_fota",
                        help="Build-Ordner eines Builds mit --sysbuild (Standard: build_v2_fota)")
    parser.add_argument("--serial", type=serial_word, metavar="A19",
                        help="Seriennummer für ein neues Board ohne Namen")
    parser.add_argument("--snr", help="Seriennummer des J-Link, falls mehrere angeschlossen sind")
    parser.add_argument("--loop", action="store_true",
                        help="mehrere Boards nacheinander (Enter = nächstes, q = Ende)")
    parser.add_argument("--allow-dev-key", action="store_true",
                        help="auch flashen, wenn mit dem öffentlichen MCUboot-Schlüssel signiert wurde")
    parser.add_argument("--dry-run", action="store_true",
                        help="Hex-Dateien prüfen und Befehle nur anzeigen")
    parser.add_argument("--history", type=Path, default=REPO / "tools" / "flash_v2_history.csv",
                        help="Protokolldatei (CSV, wird nur ergänzt)")
    args = parser.parse_args()

    if args.loop and args.serial is not None:
        parser.error("--serial gilt für genau ein Board und passt nicht zu --loop")

    build_dir = args.build_dir.resolve()
    try:
        boot = check_hex(build_dir / MCUBOOT_HEX, BOOT_START, BOOT_END, "Bootloader")
        app = check_hex(build_dir / APP_HEX, SLOT0_START, SLOT0_END, "Anwendung")
    except FlashError as error:
        sys.exit(f"FEHLER: {error}")

    version = image_version(build_dir)
    dev_key = uses_default_key(build_dir)
    print(f"Build:      {build_dir}")
    print(f"Version:    {version}")
    print(f"Bootloader: 0x{boot[0]:05X}-0x{boot[1]:05X}   Anwendung: 0x{app[0]:05X}-0x{app[1]:05X}")
    if dev_key is None:
        print("Schlüssel:  unbekannt (zephyr/.config im Build-Ordner nicht lesbar)")
    elif dev_key:
        print("Schlüssel:  ÖFFENTLICHER ENTWICKLUNGSSCHLÜSSEL von MCUboot.\n"
              "            Der Schlüssel steckt im Bootloader und lässt sich später nur per Kabel\n"
              "            tauschen. So geflashte Boards nicht ausliefern.")
        if not (args.allow_dev_key or args.dry_run):
            sys.exit("Abbruch. Für Testgeräte mit --allow-dev-key wiederholen.")
    else:
        print("Schlüssel:  eigener Schlüssel")

    probe = Probe(args.snr, args.dry_run)
    failures = 0
    while True:
        if args.loop:
            answer = input("\nBoard anschließen, dann Enter (q = Ende): ").strip().lower()
            if answer == "q":
                break
        row = {"time": datetime.datetime.now().isoformat(timespec="seconds"),
               "version": version, "dev_key": {True: "yes", False: "no", None: "?"}[dev_key]}
        try:
            row.update(flash_board(probe, build_dir, args.serial))
            row["result"] = "ok"
            if args.dry_run:
                print("Dry-run beendet: nichts gelesen, nichts geflasht.")
            else:
                print(f"FERTIG: phyphox:mini {row['serial']} geflasht mit Version {version}.")
        except FlashError as error:
            failures += 1
            row["result"] = "error"
            row["error"] = str(error).replace("\n", " | ")
            print(f"FEHLER: {error}\n"
                  "Das Board hat jetzt möglicherweise keine lauffähige Firmware. Der Name im UICR "
                  "wurde nicht gelöscht; das Skript kann einfach erneut laufen.")
        if not args.dry_run:
            append_history(args.history, row)
        if not args.loop:
            break
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
