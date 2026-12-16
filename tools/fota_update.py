#!/usr/bin/env python3
"""Firmware-Update eines phyphox:mini mit Firmware v2 über Bluetooth (MCUmgr/SMP).

    python tools/fota_update.py build_v2_fota/dfu_application.zip --board A50
    python tools/fota_update.py app.signed.bin --address CC:FB:64:A2:98:53
    python tools/fota_update.py --board A50 --list            # nur Image-Liste zeigen
    python tools/fota_update.py --board A50 --reset           # Reset, dann Image-Liste

Ablauf: Image in den zweiten Slot laden, als "test" markieren, Reset, warten,
Image-Liste prüfen. Anders als ble_ota_flasher/batch_ota_update.py (Firmware v1)
bestätigt dieses Skript das neue Image **nie von außen**: Firmware v2 bestätigt
sich nach einem Selbsttest selbst. Bleibt die Bestätigung aus, kehrt der
Bootloader beim nächsten Reset zur alten Version zurück.

    --expect confirmed   (Standard) neues Image muss laufen und bestätigt sein
    --expect rollback    für den Rückfall-Test mit einem Image, das sich nicht
                         bestätigt (overlays/fota_no_confirm.conf): das neue
                         Image muss unbestätigt laufen; nach einem zweiten
                         Reset muss wieder die alte Version laufen

Braucht: pip install smpclient bleak
Exit-Code 0 = Erwartung erfüllt.
"""
from __future__ import annotations

import argparse
import asyncio
import json
import sys
import tempfile
import time
import zipfile
from pathlib import Path

from bleak import BleakScanner
from smpclient import SMPClient
from smpclient.generics import error
from smpclient.mcuboot import IMAGE_TLV, ImageInfo
from smpclient.requests.image_management import ImageStatesRead, ImageStatesWrite
from smpclient.requests.os_management import ResetWrite
from smpclient.transport.ble import SMPBLETransport

NAME_PREFIX = "phyphox:mini "
TIMEOUT = 30.0          # one SMP request
CONNECT_TIMEOUT = 60.0  # finding and connecting; slow advertising (2 s) takes Windows a while


def app_image(firmware: Path) -> Path:
    """The application image: the file itself or image 0 of dfu_application.zip."""
    if firmware.suffix.lower() != ".zip":
        return firmware
    out = Path(tempfile.mkdtemp(prefix="fota_"))
    with zipfile.ZipFile(firmware) as zf:
        zf.extractall(out)
    manifest = json.loads((out / "manifest.json").read_text())
    for entry in manifest["files"]:
        if int(entry.get("image_index", 0)) == 0:
            return out / entry["file"]
    raise SystemExit(f"kein Anwendungs-Image in {firmware}")


def image_hash(path: Path) -> bytes:
    return bytes(ImageInfo.load_file(str(path)).get_tlv(IMAGE_TLV.SHA256).value)


async def find_address(board: str, seconds: float) -> str:
    name = NAME_PREFIX + board
    print(f"suche '{name}' ...", flush=True)
    dev = await BleakScanner.find_device_by_name(name, timeout=seconds)
    if dev is None:
        raise SystemExit(f"'{name}' nicht gefunden")
    return dev.address


async def wait_for(address: str, seconds: float) -> None:
    """Wait until the board advertises again."""
    dev = await BleakScanner.find_device_by_address(address, timeout=seconds)
    if dev is None:
        raise SystemExit(f"{address} meldet sich nach {seconds:.0f} s nicht zurück")


async def read_states(client: SMPClient) -> list:
    r = await client.request(ImageStatesRead(), TIMEOUT)
    if error(r):
        raise SystemExit(f"Image-Liste nicht lesbar: {r}")
    return list(r.images)


def show(states: list, new_hash: bytes | None = None) -> None:
    for img in states:
        flags = [f for f in ("active", "confirmed", "pending", "permanent") if getattr(img, f, False)]
        mark = "  <- neues Image" if new_hash and bytes(img.hash) == new_hash else ""
        print(f"    Slot {img.slot}: {img.version:10s} {bytes(img.hash).hex()[:16]}  "
              f"{', '.join(flags) or '-'}{mark}")


async def states_of(address: str, new_hash: bytes | None = None) -> list:
    async with SMPClient(SMPBLETransport(), address, CONNECT_TIMEOUT) as client:
        states = await read_states(client)
    show(states, new_hash)
    return states


def active(states: list):
    return next((img for img in states if img.active), None)


async def reset(address: str) -> None:
    async with SMPClient(SMPBLETransport(), address, CONNECT_TIMEOUT) as client:
        r = await client.request(ResetWrite(), TIMEOUT)
        if error(r):
            raise SystemExit(f"Reset fehlgeschlagen: {r}")


async def upload_and_test(address: str, image: Path, new_hash: bytes) -> bytes:
    """Upload, mark for a test boot, reset. Returns the hash that ran before."""
    data = image.read_bytes()
    async with SMPClient(SMPBLETransport(), address, CONNECT_TIMEOUT) as client:
        states = await read_states(client)
        print("vor dem Update:")
        show(states, new_hash)
        before = active(states)
        if before is None:
            raise SystemExit("kein aktives Image gemeldet")
        if bytes(before.hash) == new_hash:
            raise SystemExit("dieses Image läuft bereits - nichts zu tun")
        if not before.confirmed:
            raise SystemExit("das laufende Image ist nicht bestätigt (ein Reset stellt die "
                             "vorherige Version wieder her) - erst klären, dann updaten")

        start = time.monotonic()
        last = -10
        async for offset in client.upload(data, 0):
            pct = 100 * offset // len(data)
            if pct >= last + 10:
                last = pct
                print(f"    {pct:3d} %  ({offset} / {len(data)} Byte, "
                      f"{time.monotonic() - start:.0f} s)", flush=True)
        took = time.monotonic() - start
        print(f"hochgeladen in {took:.0f} s ({len(data) / took / 1000:.1f} kB/s)")

        r = await client.request(ImageStatesWrite(hash=new_hash, confirm=False), TIMEOUT)
        if error(r):
            raise SystemExit(f"Markieren für den Testboot fehlgeschlagen: {r}")
        r = await client.request(ResetWrite(), TIMEOUT)
        if error(r):
            raise SystemExit(f"Reset fehlgeschlagen: {r}")
    return bytes(before.hash)


async def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("firmware", nargs="?", type=Path, help="dfu_application.zip oder app.signed.bin")
    ap.add_argument("--board", help="Name ohne Präfix, z. B. A50")
    ap.add_argument("--address", help="BLE-Adresse statt --board")
    ap.add_argument("--list", action="store_true", help="nur die Image-Liste zeigen")
    ap.add_argument("--reset", action="store_true",
                    help="nur Reset senden und danach die Image-Liste zeigen")
    ap.add_argument("--expect", choices=("confirmed", "rollback"), default="confirmed")
    ap.add_argument("--wait", type=float, default=240.0,
                    help="so lange auf das Board warten (Tausch der Slots, Selbsttest) [s]")
    ap.add_argument("--scan", type=float, default=60.0, help="Suchdauer [s]")
    args = ap.parse_args()

    if not args.address and not args.board:
        ap.error("--board oder --address angeben")
    address = args.address or await find_address(args.board, args.scan)
    print(f"Adresse {address}")

    if args.list:
        await states_of(address)
        return 0
    if args.reset:
        await reset(address)
        print("Reset gesendet ...", flush=True)
        t_reset = time.monotonic()
        while True:  # a swap back to the previous image takes about a minute
            await asyncio.sleep(10)
            try:
                await states_of(address)
                return 0
            except SystemExit:
                raise
            except Exception as e:  # noqa: BLE001
                print(f"    noch nicht erreichbar ({e.__class__.__name__})", flush=True)
                if time.monotonic() - t_reset > args.wait:
                    return 1
    if args.firmware is None:
        ap.error("Firmware-Datei fehlt")

    image = app_image(args.firmware)
    new_hash = image_hash(image)
    print(f"Image {image.name}, {image.stat().st_size} Byte, Hash {new_hash.hex()[:16]}")

    old_hash = await upload_and_test(address, image, new_hash)
    print("Reset gesendet; der Bootloader tauscht jetzt die Slots ...", flush=True)
    t_reset = time.monotonic()

    # The swap takes a while; then the firmware needs a moment for its self test.
    deadline = t_reset + args.wait
    states = []
    while True:
        await asyncio.sleep(5)
        try:
            await wait_for(address, max(5.0, deadline - time.monotonic()))
            print(f"nach {time.monotonic() - t_reset:.0f} s:")
            states = await states_of(address, new_hash)
        except SystemExit:
            raise
        except Exception as e:  # noqa: BLE001 - connection hiccups: try again
            print(f"    Verbindung fehlgeschlagen ({e.__class__.__name__}: {e})")
            states = []
        act = active(states) if states else None
        if act is not None and bytes(act.hash) == new_hash and (
                act.confirmed or args.expect == "rollback"):
            break
        if act is not None and bytes(act.hash) != new_hash and not any(
                bytes(i.hash) == new_hash and i.pending for i in states):
            print("FEHLER: der Bootloader hat das neue Image nicht übernommen")
            return 1
        if time.monotonic() > deadline:
            print("FEHLER: das neue Image läuft nicht bzw. hat sich nicht bestätigt")
            return 1

    if args.expect == "confirmed":
        print(f"OK: Version {act.version} läuft und hat sich selbst bestätigt.")
        return 0

    # Rollback test: the new image must run unconfirmed, and the next reset
    # must bring the previous one back.
    if act.confirmed:
        print("FEHLER: das Image hat sich bestätigt - für den Rückfall-Test ein Image "
              "mit overlays/fota_no_confirm.conf bauen")
        return 1
    print(f"neues Image {act.version} läuft unbestätigt; zweiter Reset ...", flush=True)
    await asyncio.sleep(10)  # give the self test time to (not) confirm
    states = await states_of(address, new_hash)
    if active(states).confirmed:
        print("FEHLER: das Image hat sich inzwischen bestätigt")
        return 1
    await reset(address)
    t_reset = time.monotonic()
    deadline = t_reset + args.wait
    while True:
        await asyncio.sleep(5)
        try:
            await wait_for(address, max(5.0, deadline - time.monotonic()))
            print(f"nach {time.monotonic() - t_reset:.0f} s:")
            states = await states_of(address, new_hash)
            act = active(states)
            if act is not None and bytes(act.hash) == old_hash and act.confirmed:
                print(f"OK: Rückfall auf Version {act.version}.")
                return 0
        except SystemExit:
            raise
        except Exception as e:  # noqa: BLE001
            print(f"    Verbindung fehlgeschlagen ({e.__class__.__name__}: {e})")
        if time.monotonic() > deadline:
            print("FEHLER: die alte Version ist nicht zurückgekommen")
            return 1


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
