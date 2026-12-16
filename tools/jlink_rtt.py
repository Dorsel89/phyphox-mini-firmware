"""Read SEGGER RTT through the J-Link DLL (pylink) instead of JLinkRTTLogger.

Used by tools/rtt_log.py and tests/unit/run_on_board.py.

Why not JLinkRTTLogger: when the J-Link software takes the chip for
read-protected it asks whether to unsecure it, and that mass-erases the chip -
flash and UICR, so the device name too. A board was erased that way
(2026-11-11). The SEGGER programs ask in a dialog, or not at all if "do not
show again" was ticked once. Here the DLL asks a hook instead: the hook says
no, and the question is printed and kept in `unsecure_requests`.

Why 1000 kHz: measured on board A50 with a J-Link EDU Mini (2026-11-12), SWD
at 3000 and 4000 kHz gave failed and wrong reads (single bits flipped), and
in 1 of 150 connections the DLL took the chip for secured and asked to
unsecure it. At 1000 and 2000 kHz every read was stable.

Needs `pip install pylink-square` and the SEGGER J-Link software.
"""
import glob
import sys
import time

try:
    import pylink
except ImportError:
    sys.exit("pylink missing - run: pip install pylink-square")


def _find_dll():
    """Newest installed J-Link DLL, the one nrfjprog and the SEGGER programs
    use. pylink on its own may pick an older installation."""
    name = "JLink_x64.dll" if sys.maxsize > 2**32 else "JLinkARM.dll"
    hits = sorted(glob.glob(rf"C:\Program Files\SEGGER\JLink*\{name}"))
    return hits[-1] if hits else None


class RttReader:
    """Context manager: connects to the chip without halting it and reads RTT
    up channel 0.

    address: address of _SEGGER_RTT (int or hex string) from the map file.
    Without it the DLL searches the RAM and may find the left-over control
    block of a firmware flashed earlier.
    """

    def __init__(self, device="NRF52832_XXAA", address=None, speed=1000, serial_no=None):
        self.device = device
        self.address = int(address, 0) if isinstance(address, str) else address
        self.speed = speed
        self.serial_no = serial_no
        self.unsecure_requests = []
        self._jlink = None

    def _refuse_unsecure(self, title, msg, flags):
        text = " - ".join(
            part.decode(errors="replace") if isinstance(part, bytes) else str(part)
            for part in (title, msg))
        self.unsecure_requests.append(text)
        print("J-Link asked to unsecure (mass-erase) the chip - refused. Its message:\n  "
              + text.replace("\n", "\n  "), file=sys.stderr, flush=True)
        return pylink.enums.JLinkFlags.DLG_BUTTON_NO

    def __enter__(self):
        dll = _find_dll()
        lib = pylink.Library(dllpath=dll) if dll else None
        self._jlink = pylink.JLink(lib=lib, unsecure_hook=self._refuse_unsecure)
        self._jlink.open(serial_no=self.serial_no)
        try:
            self._jlink.set_tif(pylink.enums.JLinkInterfaces.SWD)
            self._jlink.connect(self.device, speed=self.speed)
            self._jlink.rtt_start(self.address)
        except Exception:
            self._jlink.close()
            raise
        return self

    def __exit__(self, *exc):
        try:
            self._jlink.rtt_stop()
        except pylink.errors.JLinkException:
            pass
        self._jlink.close()
        # Drop the object now: left to the interpreter's exit it is finalized
        # after the DLL is unloaded and ends in an access violation.
        self._jlink = None
        return False

    def reset(self):
        """Resets the chip and lets it run. RTT is restarted because the
        firmware sets up its control block again."""
        try:
            self._jlink.rtt_stop()
        except pylink.errors.JLinkException:
            pass
        self._jlink.reset(halt=False)
        self._jlink.rtt_start(self.address)

    def read(self):
        """Everything waiting in up channel 0 as bytes; b"" if there is
        nothing or the control block has not been found yet."""
        data = bytearray()
        while True:
            try:
                chunk = self._jlink.rtt_read(0, 4096)
            except pylink.errors.JLinkRTTException:
                break
            if not chunk:
                break
            data += bytes(chunk)
        return bytes(data)

    def read_for(self, seconds, stop=None):
        """Collects output for `seconds`, or until stop(text so far) is true.
        Returns the text."""
        data = bytearray()
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            chunk = self.read()
            if chunk:
                data += chunk
                if stop is not None and stop(data.decode(errors="replace")):
                    break
            else:
                time.sleep(0.05)
        return data.decode(errors="replace")
