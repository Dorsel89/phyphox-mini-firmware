#!/usr/bin/env python3
"""Flash the unit test apps from build_ut_hex/ one after another and collect
their output over SEGGER RTT.

    source tools/env.sh && tests/unit/build_for_board.sh   # build first
    python tests/unit/run_on_board.py                      # all tests
    python tests/unit/run_on_board.py bthome app_sm        # only these

Needs nrfjprog, the J-Link software and `pip install pylink-square` (RTT is
read through tools/jlink_rtt.py, not with JLinkRTTLogger - see there). The
output of every test is saved as build_ut_hex/<name>.rtt.log. A test app
replaces the firmware on the board (the UICR with the name stays; the script
compares it before and after); flash the firmware again afterwards.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
from jlink_rtt import RttReader, pylink  # noqa: E402

HEX_DIR = REPO / "build_ut_hex"
DONE_MARKER = "PROJECT EXECUTION"
BOOT_MARKER = "*** Booting"


def finished(text):
    """True once the end marker is the last thing the test printed. Output of
    a test flashed earlier in front of the new test's start does not count."""
    pos = text.rfind(DONE_MARKER)
    return pos >= 0 and "Running TESTSUITE" not in text[pos:]


def read_rtt(out, timeout, addr=None):
    """Reads RTT until the test reports its end or the time is up."""
    with RttReader(address=addr) as rtt:
        text = rtt.read_for(timeout, stop=finished)
        refused = rtt.unsecure_requests
    out.write_text(text, encoding="utf-8", newline="")
    if refused:
        sys.exit("stopped: J-Link takes the chip for read-protected (see above)")
    # The RTT buffer keeps its unread content over a reset and a new test app
    # (seen on the board), so the log can start with the rest of an earlier
    # test's output. The file keeps everything, the result counts from the
    # last boot banner on.
    return text[max(text.rfind(BOOT_MARKER), 0):]


def uicr_serial():
    """The UICR word with the board's serial number (0x10001080) as hex text,
    or None if it cannot be read. Reading halts the CPU, so it is started
    again."""
    res = subprocess.run(
        ["nrfjprog", "--family", "NRF52", "--memrd", "0x10001080", "--n", "4"],
        capture_output=True, text=True)
    subprocess.run(["nrfjprog", "--family", "NRF52", "--run"], capture_output=True)
    m = re.search(r"0x10001080:\s*([0-9A-Fa-f]{8})", res.stdout)
    return m.group(1).upper() if m else None


def run_test(name, timeout):
    hexfile = HEX_DIR / f"{name}.hex"
    out = HEX_DIR / f"{name}.rtt.log"
    if out.exists():
        out.unlink()
    flash = subprocess.run(
        ["nrfjprog", "--family", "NRF52", "--program", str(hexfile),
         "--sectorerase", "--verify", "--reset"],
        capture_output=True, text=True)
    if flash.returncode != 0:
        return "FLASH FAILED", flash.stdout + flash.stderr
    # Without the address the J-Link DLL searches the RAM for the RTT control
    # block and may find a left-over one that the running test does not use.
    addr_file = HEX_DIR / f"{name}.rtt_addr"
    addr = addr_file.read_text().strip() if addr_file.exists() else None
    if not addr:
        print("    no RTT address (rebuild with build_for_board.sh) - J-Link searches the RAM")
    try:
        text = read_rtt(out, timeout, addr or None)
    except pylink.errors.JLinkException as exc:
        return "RTT FAILED", f"J-Link: {exc}"
    if not finished(text):
        return "NO RESULT (timeout)", text
    if text[text.rfind(DONE_MARKER):].startswith("PROJECT EXECUTION SUCCESSFUL"):
        return "PASS", text
    return "FAIL", text


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("tests", nargs="*", help="test names (default: all hex files)")
    ap.add_argument("--timeout", type=float, default=60, help="seconds per test")
    args = ap.parse_args()
    sys.stdout.reconfigure(errors="replace")  # test output may hold any byte

    names = args.tests or sorted(p.stem for p in HEX_DIR.glob("*.hex"))
    if not names:
        sys.exit(f"no hex files in {HEX_DIR} - run tests/unit/build_for_board.sh")
    serial_before = uicr_serial()
    print(f"UICR serial word before: {serial_before}", flush=True)

    results = {}
    for name in names:
        print(f"=== {name}", flush=True)
        status, text = run_test(name, args.timeout)
        results[name] = status
        for line in text.splitlines():
            if any(k in line for k in ("FAIL", "Assertion", "SUITE", "PROJECT", " at ")):
                print("   ", line)
        print(f"    -> {status}", flush=True)

    print()
    for name, status in results.items():
        print(f"{name:20s} {status}")
    serial_after = uicr_serial()
    print(f"UICR serial word after:  {serial_after}")
    if serial_after != serial_before:
        print("THE UICR CHANGED - the device name is gone. Write it again with "
              "tools/flash_v2.py --serial <letter><number>.")
        return 2
    return 0 if all(s == "PASS" for s in results.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
