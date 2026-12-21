# RP2AT-UART

A 286 AT-class PC emulator on an RP2040-Zero – DOS in your serial terminal.

![KLOTZ, a falling-blocks game in GW-BASIC, running in PuTTY](docs/images/klotz.png)

RP2AT-UART turns a Waveshare RP2040-Zero, an 8 MB PSRAM chip and a USB-serial adapter into a small PC of the AT class.
It boots FreeDOS from a built-in floppy and shows its text screen in a terminal program on your computer (PuTTY,
picocom). Your computer's keyboard types into it.

Two machines take part, and these documents keep their names apart:

- **the emulated PC** - the 286 AT that runs on the RP2040-Zero (with DOS on it),
- **your computer** - the Windows or Linux computer with the terminal program.

## What it is

- An **80286 AT** with 640 KB of memory and 6 MB of extended memory (in the PSRAM).
- A **CGA card in text mode** (80 x 25 characters), shown in your terminal with the DOS frame characters.
- **Drive A:** a 720 KB boot floppy in the firmware: FreeDOS 1.4, the tools FORMAT, SYS, FDISK, EDIT, MEM and CHKDSK,
  GW-BASIC and two BASIC programs (HELLO and the game KLOTZ).
- **Drive B:** a writable 720 KB floppy in the Zero's flash for your own files.
- **Drive C:** optional, a hard disk of up to 15.75 MB in an extra NOR flash chip (W25Q32/64/128).
- **USB:** drive B: or C: can appear on your computer as a USB drive, to copy files in and out.
- **Clock:** optional DS3231 module that keeps date and time.
- A **BIOS setup** (boot order, hard disk, LED) and a status LED.

## What it is not

- **No graphics.** Programs that need a graphics mode do not run; text mode only.
- **No mouse.**
- **No sound.** PC speaker tones show as a white flash of the status LED.
- **Not fast:** about 0.74 million instructions per second - fine for DOS, its tools and text programs.

## Quick start

1. **Build the hardware:** RP2040-Zero + 8 MB PSRAM + CH340 USB-serial adapter on a breadboard -
   [docs/hardware.md](docs/hardware.md).
2. **Load the firmware:** download `rp2at-uart-<version>.uf2` from the [releases](../../releases) (not the
   `-hwcheck` file). Hold the Zero's BOOT button while you plug in its USB-C cable (or, with the cable plugged in: hold
   BOOT, press and release RESET, release BOOT), then copy the file onto the drive **RPI-RP2** that appears.
3. **Open the terminal:** PuTTY, connection type Serial, the CH340's COM port, **921600** baud, flow control None,
   window 80 x 25, UTF-8, font Consolas - [docs/terminal.md](docs/terminal.md).
4. **Play:** at the `A:\>` prompt type `GWBASIC`, then `LOAD "KLOTZ"` and `RUN`. `SYSTEM` takes you back to DOS.

![DOS prompt with DIR of A:](docs/images/dir-a.png)

More: the start, the BIOS setup, the drives and the LED in [docs/using.md](docs/using.md); help in
[docs/troubleshooting.md](docs/troubleshooting.md).

## Hardware

| Part | |
|---|---|
| Waveshare RP2040-Zero | required |
| APS6404L-3SQR, 8 MB PSRAM (SOP-8, on an adapter or module) + 3 pull-up resistors 10 kΩ + 100 nF | required |
| CH340 USB-serial adapter, set to 3.3 V | required |
| W25Q32 / W25Q64 / W25Q128 SPI NOR flash + 10 kΩ + 100 nF | optional: drive C: |
| DS3231 clock module | optional |

Step-by-step wiring with pictures and tables: [docs/hardware.md](docs/hardware.md).

## Building

You need the Raspberry Pi Pico SDK 2.x (tested with 2.3.1), the Arm GNU Toolchain, CMake 3.25 or newer, Ninja and
Python 3. The build also uses picotool and pioasm: installed ones, or the SDK builds them itself (see
[docs/building.md](docs/building.md#picotool-and-pioasm)):

```bash
python3 tools/fetch_third_party.py      # once: FreeDOS 1.4 and GW-BASIC for the boot floppy
cmake --preset default
cmake --build build --target rp2atu     # -> build/rp2atu.uf2
```

Details, build options and the unit tests: [docs/building.md](docs/building.md). Developer notes (the emulator on your
computer, tests, internals): [docs/development.md](docs/development.md).

## Reporting problems

Please open an issue at <https://github.com/mlatzig/rp2at-uart/issues> and attach:

- what the terminal showed at the start: the box "System Configuration" (a screenshot or the copied text),
- the firmware version (the line `RP2AT-UART BIOS <version>` at the start, or the release file name),
- if it happened: the line **WATCHDOG RESET - ...** from the last row of the terminal, or the line
  `RP2ATU: last watchdog reset - ...` from the Zero's USB serial port (see
  [docs/troubleshooting.md](docs/troubleshooting.md#watchdog-reset)).

## Licences

| Part | Licence |
|---|---|
| RP2AT-UART: firmware, tools, documents, the DOS test programs and the own files of the boot floppy (incl. HELLO and KLOTZ) | MIT ([`LICENSE`](LICENSE); scope and exceptions in [`NOTICE`](NOTICE)) |
| FreeDOS 1.4 on the boot floppy (kernel, FreeCOM, FORMAT, SYS, FDISK, MEM, EDIT, CHKDSK) - in the firmware, not in this repository | GNU GPL version 2; the source code is in the release archive `rp2at-uart-<version>-sources-and-licences.zip` |
| GW-BASIC on the boot floppy (Microsoft, build by TK Chia) - in the firmware, not in this repository | MIT |
| The 8x8 font of the BIOS (`tools/data/font_cp437_8x8.c`, from The Ultimate Oldschool PC Font Pack by VileR) | CC BY-SA 4.0 |
| Raspberry Pi Pico SDK (in the firmware; `pico_sdk_import.cmake` in this repository) | BSD 3-Clause |
| TinyUSB (part of the SDK, in the firmware) | MIT |
| printf of the SDK (Marco Paland, in the firmware) | MIT |
| C library newlib of the Arm GNU Toolchain (in the firmware; [`tools/licences/COPYING.NEWLIB`](tools/licences/COPYING.NEWLIB)) | BSD-style, several |
| Design files of the author's board (`hardware/`) | MIT; the embedded SparkFun library parts U$1/U$2: CC BY-SA 4.0; the embedded `ch340g` library (U$3) is third-party, not MIT |
| Unity test framework (`lib/unity/`, host tests only) | MIT |
| `src/hw/usb_desc.c` (based on the Pico SDK's USB descriptors, in the firmware) | MIT (Raspberry Pi, Damien P. George) |

The details are in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md). A firmware with the boot floppy contains FreeDOS:
if you pass it on, pass on the licence texts and the source code with it.

## Credits

RP2AT-UART: Mario Latzig. It builds on the work of others: [FreeDOS](https://www.freedos.org/), Microsoft's
[GW-BASIC](https://github.com/microsoft/GW-BASIC) source release and TK Chia's
[build](https://codeberg.org/tkchia/GW-BASIC), VileR's
[Ultimate Oldschool PC Font Pack](https://int10h.org/oldschool-pc-fonts/), the
[Raspberry Pi Pico SDK](https://github.com/raspberrypi/pico-sdk) with [TinyUSB](https://github.com/hathach/tinyusb),
and [Unity](https://github.com/ThrowTheSwitch/Unity). The CPU's behaviour follows the
[SingleStepTests 80286](https://github.com/SingleStepTests/80286) corpus; [MartyPC](https://github.com/dbalsom/martypc)
(both by Daniel Balsom) was consulted for the 80186 instructions.
