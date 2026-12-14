import asyncio, struct, sys, time
from bleak import BleakClient, BleakScanner

U = lambda s: f"cddf{s}-30f7-4671-8b43-5e40ba53514a"
NAME = "phyphox:mini A50"


async def phase(c, label, stcc, secs=25):
    rows = {"hdc": [], "bmp": [], "co2": []}
    await c.write_gatt_char(U("0004"), b"\x02", response=True)  # clear
    await c.write_gatt_char(U("1006"), bytes([1, 10]), response=True)
    await c.write_gatt_char(U("1008"), bytes([1, 6, 0]), response=True)
    await c.write_gatt_char(U("100c"), bytes([1 if stcc else 0, 10]), response=True)
    await c.write_gatt_char(U("0004"), b"\x01", response=True)  # start
    await asyncio.sleep(secs)
    await c.write_gatt_char(U("0004"), b"\x00", response=True)
    print(f"--- {label}")
    for k, v in rows_ref.items():
        if v:
            print(f"{k}: n={len(v)} first={v[0]} last={v[-1]}")
    for v in rows_ref.values():
        v.clear()


rows_ref = {"hdc": [], "bmp_T": [], "co2": []}


def on_hdc(_, d):
    T, rh, t = struct.unpack("<3f", d[:12]); rows_ref["hdc"].append((round(t, 1), round(T, 3), round(rh, 3)))


def on_bmp(_, d):
    for i in range(0, len(d) - 11, 12):
        p, T, t = struct.unpack("<3f", d[i:i + 12])
    rows_ref["bmp_T"].append((round(t, 1), round(T, 3)))


def on_co2(_, d):
    co2, t = struct.unpack("<2f", d[:8]); rows_ref["co2"].append((round(t, 1), co2))


async def main():
    dev = await BleakScanner.find_device_by_name(NAME, timeout=40)
    if not dev:
        sys.exit("A50 not found")
    async with BleakClient(dev) as c:
        await c.start_notify(U("1005"), on_hdc)
        await c.start_notify(U("1007"), on_bmp)
        await c.start_notify(U("100b"), on_co2)
        await phase(c, "HDC+BMP", False)
        await phase(c, "HDC+BMP+STCC4", True)
        await phase(c, "HDC+BMP again", False)
        for k in ("1006", "1008", "100c"):
            await c.write_gatt_char(U(k), b"\x00", response=True)

asyncio.run(main())
