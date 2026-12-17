# phyphox:mini firmware

Firmware for the **phyphox:mini**: a key-fob sized sensor module (31 mm, coin cell) that streams its
measurements via Bluetooth LE to the smartphone app [phyphox](https://phyphox.org). It is made for
teaching (STEM) in schools, universities and out-of-school labs. Built with Zephyr / nRF Connect SDK v3.4.2.

> [!IMPORTANT]
> **This is firmware v2 (from 2.0.0).** A board running firmware v1 cannot be updated to v2 over
> Bluetooth: flash layout, bootloader and signature differ. It needs **one wired flash** (SWD, J-Link),
> see [Flashing](#flashing-wired). After that, updates over Bluetooth work again.
> To keep updating v1 boards over Bluetooth, use release [v1.2.0](../../releases/tag/v1.2.0).

## Hardware

| part | measures |
|------|----------|
| nRF52832 | microcontroller + Bluetooth LE |
| LSM6DSR | acceleration, rotation rate |
| BMP581 | pressure, temperature |
| HDC1080 | temperature, relative humidity |
| STCC4 | CO₂ |
| AT25FF161A (2 MB) | data logger + update slot |

Advertised name: `phyphox:mini <1–2 letters><2 digits>`, e.g. `phyphox:mini A19` or `phyphox:mini AB19`.

## Documentation

- **Firmware documentation** (German): <https://dorsel89.github.io/phyphox-mini-firmware/>,
  source in [docs/](docs/). Architecture, modules, data logger, FOTA, power measurements.
- **BLE interface:** [phyfob-interface.yaml](phyfob-interface.yaml) is the machine-readable description,
  taken from the code. It is the reference for writing phyphox experiments.
- **phyphox experiments** for the phyphox:mini:
  [Dorsel89/phyphox-mini-experiments](https://github.com/Dorsel89/phyphox-mini-experiments/tree/rework)
  (branch `rework` for firmware v2, `main` for v1).

Quick start for own scripts: the device sends nothing until `0x01` is written to the run-control
characteristic `cddf0004-30f7-4671-8b43-5e40ba53514a`. The phyphox app does this when a measurement starts.

## Building

nRF Connect SDK v3.4.2 (pinned in [west.yml](west.yml)). In Git Bash, from the repository root:

```bash
source tools/env.sh                                          # uses the installed SDK under C:/ncs
west build -b phyfob/nrf52832 -d build_v2 --no-sysbuild app  # development build, no bootloader
west build -b phyfob/nrf52832 -d build_v2_fota --sysbuild app -- \
  -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"<absolute path>/phyphox-mini-signing.pem\"   # release with MCUboot
```

Without the key file the build signs with MCUboot's public development key; such images must not be
delivered. Details and the west-workspace variant: [docs/bauen-und-flashen.md](docs/bauen-und-flashen.md).

Version: [app/VERSION](app/VERSION). After changing it, delete the build folder and build from scratch,
otherwise the MCUboot image header keeps the old version.

## Flashing (wired)

```bash
python tools/flash_v2.py --dry-run        # check the hex files, show the commands
python tools/flash_v2.py                  # flash one board, its name is kept
python tools/flash_v2.py --serial A19     # new board: also write the serial number
```

The script erases page by page and never uses `--eraseall`, which would erase the device name.
Before switching a board from v1, read out its data logger: the v1 log is not readable afterwards.

## Updating over Bluetooth

Upload `build_v2_fota/dfu_application.zip` (in a release: `phyphox-mini-v<version>-dfu.zip`), for example
with the app nRF Connect for Mobile ([step-by-step guide with screenshots, German](docs/firmware-update-nrfconnect.md)),
the nRF Connect Device Manager app or `tools/fota_update.py`. Background: [docs/firmware-update.md](docs/firmware-update.md).

## Repository layout

| folder | content |
|--------|---------|
| [app/](app/) | the application (sensors, BLE, data logger, FOTA) |
| [boards/phyphox/phyfob/](boards/phyphox/phyfob/) | board definition (devicetree, flash partitions) |
| [drivers/](drivers/), [dts/](dts/), [include/](include/), [zephyr/](zephyr/) | own drivers; the repository is a Zephyr module |
| [tests/ble/](tests/ble/) | Python tests over BLE (bleak) and the hardware check |
| [tests/unit/](tests/unit/) | unit tests (Zephyr ztest, on the board) |
| [tools/](tools/) | flashing, FOTA, RTT log, power measurement, doc generator |
| [docs/](docs/) | documentation (MkDocs + Doxygen) |

## Firmware v1

The last v1 release is [v1.2.0](../../releases/tag/v1.2.0) (tag `v1.2.0`, source in `src/` there).
Its README describes the v1 BLE interface.

## Contact

tools@phyphox.org
