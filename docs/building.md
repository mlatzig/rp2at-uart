# Building the firmware

You do not have to build the firmware yourself: every release has a ready `.uf2` file (see
[using.md](using.md#loading-the-firmware)). Build it when you want to change something or try a build option.

## What you need

| Tool | Notes |
|---|---|
| Raspberry Pi Pico SDK 2.x | Tested with 2.3.1. Set the environment variable `PICO_SDK_PATH` to the SDK folder. |
| Arm GNU Toolchain (`arm-none-eabi-gcc`) | In the `PATH`, or its folder in `PICO_TOOLCHAIN_PATH`. |
| CMake 3.25 or newer | The build uses CMake presets. |
| Ninja | The presets use the Ninja generator. |
| Python 3 | Standard library only. On Windows the build calls `py`; on other systems `python3`. |
| picotool and pioasm | Needed by the build; installing them is optional (otherwise the SDK builds them), see [picotool and pioasm](#picotool-and-pioasm). |
| Git | To get the sources. |

**Windows:** the easiest way to get the SDK, the toolchain, CMake, Ninja and picotool is the official Raspberry Pi Pico
installation (the Raspberry Pi Pico extension for VS Code). Then point `PICO_SDK_PATH` to its SDK 2.x folder and put the
toolchain, CMake and Ninja into the `PATH`.

### picotool and pioasm

The build needs two tools of the Pico SDK that run on your computer: `picotool` (makes the `.uf2` files) and `pioasm`
(translates the PIO programs). There are two ways to get them:

- **Use installed tools.** Tell CMake where their CMake package files (`picotoolConfig.cmake`, `pioasmConfig.cmake`)
  are, either as environment variables or with `-D` when you configure:

  ```bash
  export picotool_DIR=/path/to/picotool       # the folder with picotoolConfig.cmake
  export pioasm_DIR=/path/to/pioasm           # the folder with pioasmConfig.cmake
  cmake --preset default
  # or: cmake --preset default -Dpicotool_DIR=/path/to/picotool -Dpioasm_DIR=/path/to/pioasm
  ```

  The Raspberry Pi Pico extension for VS Code installs both below `.pico-sdk` in your home folder, for example
  `.pico-sdk/picotool/<version>/picotool` and `.pico-sdk/tools/<version>/pioasm`.
- **Let the SDK build them.** Without `picotool_DIR`/`pioasm_DIR` the SDK builds pioasm from its own sources and
  downloads and builds picotool during the first build. This needs a C/C++ compiler for your computer in the `PATH`
  (on Windows for example w64devkit or MinGW-w64) and, for picotool, a network connection.

## Step 1: get the sources and the DOS files

```bash
git clone https://github.com/mlatzig/rp2at-uart.git
cd rp2at-uart
python3 tools/fetch_third_party.py      # Windows: py tools/fetch_third_party.py
```

The boot floppy A: is built from FreeDOS 1.4 and GW-BASIC. They are not part of this repository.
`fetch_third_party.py` downloads them into `third_party/` and checks every file with its SHA-256 value. You need to run
it only once. More options: `python3 tools/fetch_third_party.py --help` (for example `--from <dir>` for archives you
downloaded yourself).

## Step 2: build

```bash
cmake --preset default
cmake --build build --target rp2atu
```

The result is `build/rp2atu.uf2`. Load it as described in [using.md](using.md#loading-the-firmware). With
`cmake --build build` (no `--target`) you also get `build/bench.uf2`, the hardware check (see
[troubleshooting.md](troubleshooting.md#hardware-check-firmware)). The developer firmware `rp2atu_test` is not part
of this build until its test floppy exists: CMake then prints a status line `rp2atu_test: ... not found`, which you
can ignore (see [development.md](development.md)).

If you forgot step 1, CMake prints a warning and the `rp2atu` target stops with the command to run. Run
`fetch_third_party.py`, then `cmake --preset default` again. The hardware check builds without the DOS files:
`cmake --build build --target bench`.

If you have picotool, `cmake --build build --target flash_usb_rp2atu` builds the firmware and loads it into a Zero that
runs an RP2AT-UART firmware (no BOOT button needed).

## Build options

Set them with `-D` when you configure, for example `cmake --preset default -DRP2ATU_QSPI_SPEED=safe`. After a change,
build again.

| Option | Values | Meaning |
|---|---|---|
| `RP2ATU_QSPI_SPEED` | `auto` (default), `normal`, `safe` | Speed of the PSRAM and NOR bus. `auto` starts at normal speed and falls back to safe (about half the speed) if the PSRAM check fails. `safe` can help on long breadboard wires. |
| `RP2ATU_EMU_SYS_KHZ` | `252000` (default), `200000` | System clock of the Zero in kHz. 200 MHz was not measured on the board. |
| `RP2ATU_FLOPPY` | path of an image | Another floppy image as drive A: (720 KB; a larger image does not fit next to drive B: and the build stops). Empty = the boot floppy from step 1. |
| `RP2ATU_PYTHON` | `py`, `python3`, ... | The Python command the build uses. |

The settings in the BIOS setup and the contents of drive B: are not touched when you load a new firmware.

## Unit tests on your computer

The emulator also runs on your computer. This is how it is tested:

```bash
cmake --preset host
cmake --build build-host
ctest --test-dir build-host
```

This needs a C compiler for your computer: on Windows w64devkit or MinGW-w64 (`gcc` in the `PATH`), on Linux gcc and
binutils with i386 support. More about the tests and the emulator on your computer: [development.md](development.md).

## Licence note for your own builds

A firmware with the boot floppy contains FreeDOS (GNU GPL version 2) and GW-BASIC (MIT). If you pass on such a `.uf2`
file, you must pass on the licence texts and the FreeDOS source code with it (or a written offer). The source code of
the FreeDOS programs on the floppy is in the release archive `rp2at-uart-<version>-sources-and-licences.zip`; with
`python3 tools/fetch_third_party.py --sources` you get the same package archives, and
`cmake --build build --target dist` puts your `.uf2` files together with such an archive (licence texts included) into
`build/dist/` ([development.md](development.md#making-a-release)). Details:
[`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md).
