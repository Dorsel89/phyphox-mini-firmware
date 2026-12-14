#!/usr/bin/env python3
"""Record the RTT log of the debug build, optionally from a reset on.

    python tools/rtt_log.py --reset --seconds 15            # boot log
    python tools/rtt_log.py --seconds 60 --out run.log      # attach only
    python tools/rtt_log.py --reset --grep "bmp|sensors"    # filter lines

Needs the SEGGER J-Link software and `pip install pylink-square`. RTT is read
through tools/jlink_rtt.py at 1000 kHz, not with JLinkRTTLogger - the reasons
are in that file. With --reset the chip is reset over the debug interface and
the log starts with the first line after boot. Colour codes are removed from
the output.

The address of the RTT control block is taken from the map file of the build
(--build, default build_v2_debug). Without it the J-Link software searches
the RAM and may find the left-over block of a firmware flashed earlier.
"""
import argparse
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from jlink_rtt import RttReader  # noqa: E402

ANSI = re.compile(r"\x1b\[[0-9;]*m")


REPO = Path(__file__).resolve().parents[1]


def rtt_address(build_dir):
    """Address of _SEGGER_RTT from the map file of a build, or None."""
    for mapfile in (build_dir / "zephyr" / "zephyr.map",
                    build_dir / "app" / "zephyr" / "zephyr.map"):
        if mapfile.exists():
            m = re.search(r"^\s+(0x[0-9a-fA-F]+)\s+_SEGGER_RTT\s*$",
                          mapfile.read_text(errors="replace"), re.M)
            if m:
                return m.group(1)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--seconds", type=float, default=15, help="recording time after attach/reset")
    ap.add_argument("--reset", action="store_true", help="reset the board before recording")
    ap.add_argument("--out", help="also save the cleaned log to this file")
    ap.add_argument("--grep", help="print only lines matching this regular expression")
    ap.add_argument("--device", default="NRF52832_XXAA")
    ap.add_argument("--build", default="build_v2_debug",
                    help="build folder of the firmware on the board (for the RTT address)")
    args = ap.parse_args()

    build = Path(args.build)
    addr = rtt_address(build if build.is_absolute() else REPO / build)
    if addr is None:
        print(f"no _SEGGER_RTT in {args.build} - J-Link searches the RAM", file=sys.stderr)

    with RttReader(device=args.device, address=addr) as rtt:
        if args.reset:
            rtt.reset()
        raw = rtt.read_for(args.seconds)
        refused = rtt.unsecure_requests
    if refused:
        sys.exit("stopped: J-Link takes the chip for read-protected (see above)")

    text = ANSI.sub("", raw)
    if args.out:
        Path(args.out).write_text(text, encoding="utf-8", newline="")
    pattern = re.compile(args.grep) if args.grep else None
    sys.stdout.reconfigure(errors="replace")
    for line in text.splitlines():
        if pattern is None or pattern.search(line):
            print(line)
    return 0 if text else 1


if __name__ == "__main__":
    sys.exit(main())
