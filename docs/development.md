# Development notes

Developer reference of RP2AT-UART, an 80286 AT emulator for the RP2040-Zero (developed on the author's RP2040-Zero
board): bench firmware, host runner, ctests, board firmware internals and measurements. The sections follow the
development stages (U0, H1, U1 ... T, see "History" at the end). The guide for builders and users is in
[`README.md`](../README.md), [hardware.md](hardware.md), [building.md](building.md), [terminal.md](terminal.md),
[using.md](using.md) and [troubleshooting.md](troubleshooting.md); this file is the developer reference. Stage U0: hardware set-up and measurements (PSRAM, NOR,
CH340 line, system clock, terminal rendering). Stage H1: the AT machine (80286, CGA text) on the host with its screen as a
VT/ANSI stream, see "Host runner (H1)" below. Stage U1: the machine on the board, see "Board firmware (U1)". Stage U3:
hard disk C: in the NOR flash, see "Hard disk C: (U3)". Paths are relative to the repository root.

## Board

`PICO_BOARD waveshare_rp2040_zero`. Bench console = USB-CDC of the Zero. UART0 TX GP12 / RX GP13 = CH340 (measurement
line, no stdio there). QSPI bus: CS1 GP1 (PSRAM), SCK GP2, SIO0-3 GP3-6, CS2 GP7 (NOR). Optional DS3231 module (U6a)
on I2C1: SDA GP10, SCL GP11 (JP8, pull-ups R5/R4 4.7 kOhm on the board; the pads' pull-ups are on as well). The module is
detected at start-up only (plug it in before powering the board). A LIR2032 cell is not charged at 3.3 V: after a power
loss the box shows "DS3231 invalid" - set the clock with DOS DATE and TIME (or use a CR2032 with the charging circuit removed).

## Build and flash

Tools: Pico SDK (tested with 2.3.1) with its Arm toolchain, picotool and pioasm as the SDK finds them, CMake >= 3.25,
Ninja, Python 3; for the host build a host gcc (Windows: w64devkit / MinGW-w64; Linux: gcc and binutils with i386
support). The boot floppy of `rp2atu` is built from FreeDOS 1.4 and GW-BASIC, which are not in the repository:

```bash
python3 tools/fetch_third_party.py     # Windows: py; once - downloads into third_party/ (SHA-256 checked)
cmake --preset default && cmake --build build                                 # firmware, build/
cmake --preset host && cmake --build build-host && ctest --test-dir build-host   # host unit tests, build-host/
picotool load -x -f build/bench.uf2      # flash; -f: no BOOT button once a USB-stdio firmware runs
```

`fetch_third_party.py --from <dir>` takes already downloaded archives (`FD14-FloppyEdition.zip`, `GWB26A05.ZIP`,
searched below `<dir>`) instead of the network, `--url-base <url>` a mirror, `--sources` adds the FreeDOS package
archives with the source code (for a release), `--list` prints the URLs and SHA-256 values. Without the files CMake
warns, the `rp2atu` target fails with the command to run, and the host ctests that boot FreeDOS are skipped; re-run
cmake after fetching. Other locations: cache variables `RP2ATU_THIRD_PARTY_DIR`, `RP2ATU_IMAGE_DIR` (the directory
holding `144m/`) and `RP2ATU_GWBASIC_EXE`. Without `third_party/` the default build (`cmake --build build`) fails
on purpose (the `rp2atu` error target); `cmake --build build --target bench` still builds the bench firmware.

picotool: install it where the SDK finds it (`picotool_DIR` or the system's package). Otherwise SDK 2.x downloads and
builds picotool during the first configure/build, which needs network access and a native (host) compiler.

Presets (`CMakePresets.json`): `default` (firmware, `build/`), `host` (`build-host/`, `gcc` from PATH), `release`
(firmware, `build-release/`). All use `CMAKE_BUILD_TYPE` Debug, the tested configuration (SDK code `-Og`; the emulator
core is built with `-O3`, the QPI paths with `-O2`). The firmware presets take the SDK from `PICO_SDK_PATH`
(environment or cache; `-DPICO_SDK_FETCH_FROM_GIT=ON` lets `pico_sdk_import.cmake` clone it). The `flash_usb_<fw>`
targets (`picotool load -x -f`) exist when the SDK found picotool. Firmware images contain no build-machine paths
(`-ffile-prefix-map`: the SDK appears as `pico-sdk/`, this tree as `rp2at-uart/`, the build directory as `build/`).
A debugger therefore needs path substitutions to find the sources, e.g. in GDB `set substitute-path pico-sdk <sdk>` and
`set substitute-path rp2at-uart <this tree>` (only relevant on a board with SWD; the RP2040-Zero has none).

Version: one source, `set(RP2ATU_PROJECT_VERSION x.y.z)` in `CMakeLists.txt` (the VERSION of `project()`).
`cmake/version.cmake` turns it into `generated/rp2atu/version.h` (`RP2ATU_VERSION`: BIOS banner `RP2AT-UART BIOS
x.y.z`, CDC start line `rp2at-uart x.y.z (build YYMMDD) core 0`) and into the binary info that `picotool info` shows
(version, and the cache variable `RP2ATU_PROJECT_URL`; empty = no URL). The build ID (build date) stays separate. The
boot floppy's README.TXT has to name the same version in its line `Firmware version x.y.z` (only the first word
after `Firmware version` counts): `cmake/version.cmake` checks it at every configure, also without `third_party/`, and
`tools/mkbootdisk.py --version` again when it writes the floppy. A version bump therefore changes both files.

Machine-specific paths go into a local `CMakeUserPresets.json` next to `CMakePresets.json` (git-ignored), for example:

```json
{
  "version": 6,
  "configurePresets": [
    {
      "name": "local-tools", "hidden": true,
      "cmakeExecutable": "<tools>/cmake/bin/cmake.exe",
      "cacheVariables": { "CMAKE_MAKE_PROGRAM": "<tools>/ninja/ninja.exe" }
    },
    {
      "name": "local-pico", "hidden": true, "inherits": "local-tools",
      "cacheVariables": {
        "PICO_SDK_PATH": "<tools>/pico-sdk",
        "PICO_TOOLCHAIN_PATH": "<tools>/arm-gnu-toolchain",
        "picotool_DIR": "<tools>/picotool",
        "pioasm_DIR": "<tools>/pioasm"
      }
    },
    { "name": "local", "displayName": "Pico (local)", "inherits": [ "local-pico", "default" ] },
    { "name": "local-release", "displayName": "Release files (local)", "inherits": [ "local-pico", "release" ] },
    {
      "name": "local-host", "displayName": "Host (local)", "inherits": [ "local-tools", "host" ],
      "cacheVariables": { "CMAKE_C_COMPILER": "<tools>/w64devkit/bin/gcc.exe" }
    }
  ]
}
```

Then `cmake --preset local`, `cmake --preset local-host` (same build directories as `default` / `host`); CLion lists the
presets as profiles. The test firmware `rp2atu_test` embeds `build-host/testdisk.img`: build the host preset first.

Console output: any serial terminal on the Zero's USB-CDC port.

After adding or removing a `test/unit/test_*.c` file run `tools/gen_test_main.sh`.

## Making a release

The release files are built locally from the tagged, clean working tree with the tested toolchain, in the preset
`release` (`build-release/`), and uploaded as they are (the same `.uf2` that was checked on the board):

```bash
python3 tools/fetch_third_party.py --sources     # Windows: py; adds third_party/freedos-sources/ (package archives)
# set the version: RP2ATU_PROJECT_VERSION in CMakeLists.txt and "Firmware version" in test/dos/bootdisk/README.TXT
git tag -a v1.0.0 -m "RP2AT-UART 1.0.0"           # on the release commit; the working tree must be clean
cmake --preset release                            # or your local-release preset
cmake --build build-release --target release      # builds rp2atu + bench, then build-release/dist/
```

`build-release/dist/` then holds:

| File | Content |
|---|---|
| `rp2at-uart-<ver>.uf2` | the firmware `rp2atu` with the boot floppy A: |
| `rp2at-uart-<ver>-hwcheck.uf2` | the bench firmware as hardware check (PSRAM test, NOR ID, LED test) |
| `rp2at-uart-<ver>-sources-and-licences.zip` | the FreeDOS 1.4 package archives with the source code of every FreeDOS program on A: (unchanged) and `dfp100s.zip` (D-Flat+ 1.0.0, the library source EDIT's package lacks; see the README in the archive), a README with the file-to-package table and the description of the kernel change, the floppy scripts (`tools/mkbootdisk.py`, `tools/mktestdisk.py` and the modules they use), the licence texts of every part of the firmware (GPL-2, GW-BASIC MIT, Pico SDK BSD-3, TinyUSB MIT, the SDK's printf MIT, the USB descriptors of `src/hw/usb_desc.c` MIT, newlib's `COPYING.NEWLIB` from `tools/licences/`, font CC BY-SA 4.0, RP2AT-UART MIT + NOTICE), `SOURCES.TXT`, `THIRD_PARTY_NOTICES.md` and `SHA256SUMS.txt` of its content |
| `SHA256SUMS.txt` | SHA-256 of the three files above |

The target `release` (`cmake/release.cmake`) stops if the working tree has changes or untracked files or if HEAD
does not carry the tag `v<version>`. The target `dist` builds the same files without that check, to try the
procedure; its files are not for publishing. Both need the boot floppy built in the build directory (`RP2ATU_FLOPPY`
empty) and the package archives from `--sources`. The work is done by `tools/mkrelease.py`; before it writes anything
it checks: every package archive has the SHA-256 that `fetch_third_party.py` pins; every FreeDOS file on the floppy is
byte for byte the file of its package (`KERNEL.SYS` after the CONFIG patch); every other file on the floppy is one of
the project's own files or the pinned GW-BASIC; the boot floppy is inside `rp2atu.uf2`; both `.uf2` files are RP2040
UF2 files. The archive is reproducible (entries sorted, one fixed time stamp, fixed attributes): the same inputs give
the same bytes with the same Python (another zlib version compresses differently: same content, other bytes). Its unit
test is the ctest `mkrelease_py` (fake inputs, no download). The firmware images carry the version and the build ID
(build date, no time of day) but no build-machine paths, so the same tree built on the same day with the same
toolchain gives byte-identical `.uf2` files.

Upload the four files to a release draft (e.g. `gh release create v1.0.0 --draft build-release/dist/*`) and keep the
source archive attached as long as the `.uf2` files are offered.

### GitHub Actions

`.github/workflows/build.yml` runs on every push to `main`, on pull requests and by hand: on `ubuntu-24.04` it fetches
the Arm GNU Toolchain 15.2.Rel1 (SHA-256 checked), Pico SDK 2.3.1 and the third-party files (`fetch_third_party.py`,
also `--sources`), runs the host build with all ctests and builds the target `dist`; the files are kept as the
workflow artifact `rp2at-uart-dist` (for testing, not for publishing). A pushed version tag `v*` builds the target
`release` instead and attaches the files to a draft release of that tag (created if missing); check the draft - ideally
flash its `.uf2` on a board - and publish it by hand. v1.0.0 itself was built locally as described above.

## Wiring diagrams

`tools/diagrams/mkdiagrams.py` (Python standard library only) holds one model per wiring diagram and writes from it
`docs/images/wiring-*.svg` (the pictures) and `docs/images/wiring-*.md` (the pin tables), and copies the same tables
into [hardware.md](hardware.md) between the marker lines `<!-- wiring-<name>: begin ... -->` / `<!-- wiring-<name>:
end -->` (the text around them is written by hand). After a change of the model run `python3
tools/diagrams/mkdiagrams.py` and commit the regenerated files together with `docs/hardware.md`. ctest
`diagrams_up_to_date` regenerates everything into a temporary directory and fails when a file or the tables in
`hardware.md` are out of date; `mkdiagrams_py` runs the generator's unit tests (pins read from the firmware headers,
pull-ups, geometry). The GPIO numbers in the model must follow `include/rp2atu/port/*.h`.

## Console commands

Every answer ends with exactly one `ok: ...` or `FAIL: ...` line.

| Command | Meaning |
|---|---|
| `h` | help of all command groups |
| `i` | system clock, board, flash size, unique id |
| `reset` | watchdog reset (the USB console reconnects) |
| `boot` | reboot into the BOOTSEL loader |

## Bench (U0)

Flash and talk to the bench (console = USB-CDC of the Zero):

```bash
picotool load -x -f build/bench.uf2
py tools/uartctl.py cmd "i"
```

Start clock: `-DRP2ATU_SYS_KHZ=252000` (cmake cache variable, default 200000; rebuild). A clock switch (`c 200|252`)
resets the PSRAM (QPI exit + 66h/99h reset), its contents are lost. The firmware sets the clock once at start-up, before the PSRAM is used; `c 200|252` at run time is a bench tool only.

Further command groups (`h` lists them, `p` alone lists the PSRAM commands; each answer ends with `ok:` or `FAIL:`):

| Command | Meaning |
|---|---|
| `led` | status LED: (no arg) state \| `test [ms]` (each colour ms, 100..5000, default 500) \| `fatal <n>` \| `alert <n>` (0 = off) |
| `c` | clock: (state) \| `200\|252` (switch) \| `temp [s]` (chip temperature, 1/s) |
| `p` | PSRAM commands (`p` = list), e.g. `p id [MHz]`, `p spi [MHz]`, `p qpi`, `p selftest`, `p test [MB]`, `p info`, `p pads`, `p use N d on\|bypass`, `p margin [KB] [REPS] [N...]`, `p margin write [KB] [N...]`, `p speed`, `p soak MIN`, `p mtest [KB] [ro]`, `p pincheck`, `p pins`, `p qpidiag`, `p qpitest`, `p raw ...`, `p layout cs\|soft`, `p safe\|normal` (U2: PSRAM timing level) |
| `n` | NOR: `id`, `read`, `speed`, `bus` (read only), `safe\|normal` (U2: timing level), `use N d [on\|bypass]\|default`; `wtest yes <sector>` destroys (`n` = list); U3: `sfdp` (decode the SFDP tables, read only), `etest yes <sector> [count]` (erase 20h/D8h and page-program timing), `async yes <sector> [64]` (start an erase and run a PSRAM pattern test while the NOR is busy), `reprog yes <sector>` (program one page repeatedly, 1->0 only); the `yes` commands erase and write the given sector (only the last 1 MB of the detected size: sectors 3840..4095 on 16 MB, 1792..2047 on 8 MB, 768..1023 on 4 MB) - **that area is still part of drive C: (data area of `hdd_nor.c`, `GEOMS`) on every chip size: the `yes` commands destroy data on C:**; run them only on an empty or expendable NOR, then erase C: in the BIOS setup ("Erase C:") or run `FORMAT C:`. The start check and `n id` accept exactly the chips the firmware supports (`ru_nor_id_reason`, `nor_policy.h`): no NOR is the note "no NOR flash (optional)", an unsupported ID is red 2x |
| `f` | program flash (U5, drive B: preparation): `id` (JEDEC ID, read only); `etest yes [n]` (4 KB erase timing over n sectors, default 32), `prog yes [n]` (page program timing), `reprog yes` (32-byte records + done bytes re-programmed into one page), `clean yes` (erase the test area and the B: header sector: B: is blank afterwards and the next start prepares it again); writes only the test area 1C0000h-1FEFFFh (above every firmware image, below the settings sector) - **this lies inside the drive B: area (13F000h-1FEFFFh, U5): the writing `f` commands destroy drive B:** (DOS must `FORMAT B:` again, or run `f clean yes` so that the next start re-prepares B:); each through `flash_safe_execute`; reports the ROM call (`inner`), the whole call (`outer`), its overhead (`lock`) and how long core 1 stood still (`c1`, a core-1 loop started by the first `f` command) |
| `r` | DS3231 on I2C1 GP10/GP11 (U6a): (no arg) pin levels (idle `1 1`), bus scan (`68h`, a module EEPROM at `57h`), probe, time + status, control/status bits, temperature, the time of every transfer and the I2C counters (read only) \| `regs` (the 19 registers 00h-12h in hex = the host runner's `--rtc` text form, decoded) \| `set yes YYYY-MM-DD HH:MM:SS` (writes the time, 24 h, clears OSF/EOSC, reads it back). The I2C divider follows `c 200\|252` |
| `u` | UART0 (CH340): `baud <N>` \| `tx <bytes> <seed>` \| `rx <bytes> <seed> <ms>` \| `echo <s>` |
| `v` | terminal test on UART0: `demo` \| `clear` \| `keys <s>` |

`tools/uartctl.py` (run with `py`, needs pyserial; ports are found by USB VID/PID, `--cdc COMx` / `--uart COMx`
override and go **before** the subcommand):

```bash
py tools/uartctl.py cmd "<bench command>" [--timeout S]      # one line to the bench, prints the answer
py tools/uartctl.py bench --baud 921600,1500000 [--kb 256] [--seed 1] [--no-rxbuf]   # CH340 throughput + errors
py tools/uartctl.py bench --sweep                            # 921600, 1500000, 2000000
py tools/uartctl.py keys [--s 30]                            # log the key sequences PuTTY sends
py tools/uartctl.py cdc "<command>" [--timeout S]            # rp2atu: CDC command console (see "Remote work")
py tools/uartctl.py selftest                                 # no board needed
```

### Measured results (2026-12-19, RP2040-Zero)

- Clock 200 and 252 MHz, both at 1.15 V (`c 200|252` switches at run time); chip 33-37 C, 37.2 C after a 30 min
  PSRAM soak at 252 MHz (no heat sink).
- PSRAM APS6404L (ID 0D 5D), QPI: 200 MHz N 7 = 28.57 MHz, 10.88 MB/s write / 9.91 MB/s read; 252 MHz N 8 = 31.5 MHz,
  12.44 / 11.26 MB/s. `p test` 8 MB 0 errors at both clocks, `p soak 30` at 252 MHz: 300 x 8 MB, 0 errors.
- NOR W25Q128FV (EF 40 18), QPI 4-4-4: 33.3 MHz (200) / 31.5 MHz (252), read 10.12 / 10.47 MB/s; `n bus 100` 0 errors;
  erase 4 KB 88-90 ms, page program 626 us.
- CH340C line: 921600 baud 90.0 / 81.3 / 69.9 KB/s (Pico->PC / PC->Pico / echo) and 1500000 baud 146.5 / 120.2 / 100.0 KB/s,
  10 MB each, 0 errors; 2 Mbaud and above lose bytes inside the CH340C. The terminal runs at a fixed **921600** baud (1.5 Mbaud was measured only).
- USB mounts ~200 ms after start; no USB drop after reset/flash (10/10 watchdog resets).

## Terminal

The board talks to a terminal program on the PC (VT/ANSI, 80 x 25, UTF-8) over the CH340 line at a fixed **921600** baud.
The terminal sends characters, the firmware turns them into US scancodes: **do not load KEYB in the guest** (no `KEYB GR`).
Any PC keyboard layout works directly; umlauts and other CP437 characters are typed automatically as Alt+keypad entry. The
euro sign is not available (CP437 has none).

### Windows: PuTTY (recommended)

- Connection type Serial (the CH340 COM port), 921600 baud, 8 data bits, no parity, 1 stop bit, flow control **None**.
- Window 80 x 25; Window -> Translation: **UTF-8**; font **Consolas** (Courier New mangles the box-drawing glyphs, Cascadia
  Mono also works). Blinking text is off by default, PuTTY shows SGR 5 as bright background (matches CGA attribute bit 7).
- Terminal: Local echo and Local line editing **Force off**.
- Terminal -> Keyboard (PuTTY 0.76 or newer): **"Function keys and keypad" = Xterm R6 / "Xterm 216+"** and **"Shift/Ctrl/Alt
  with the arrow keys" = xterm-style bitmap**. With these settings every key works, including Shift+arrow selection in
  EDIT. With PuTTY's defaults everything works **except Shift+arrow** (the default sends no Shift with arrows; Ctrl+arrow,
  Home/End, F-keys and Alt+key are fine).
- Windows Terminal with `plink -serial` is **not supported**: UTF-8 is shown in the OEM code page, plink passes no function
  or Alt keys, and Ctrl+/- is the terminal's zoom. Use PuTTY.

### Linux (tested 2026-12-21: Ubuntu, Xfce terminal + picocom)

`picocom -b 921600 /dev/ttyUSB0` (no character mapping) or `screen /dev/ttyUSB0 921600`; the user must be in the group
`dialout`; stop `brltty` if it grabs the CH340. For xterm set `metaSendsEscape: true` (Alt = ESC prefix). Terminal emulators
keep some keys for themselves (F1, F10, F11, Ctrl+Shift+...), these never reach the board.
Xfce terminal: in *Edit → Preferences → Advanced* tick "Disable all menu access keys" (else Alt+letter opens the
terminal menu), "Disable menu shortcut key (F10)" and "Disable help window shortcut key (F1)". Shortcuts of the desktop
itself (e.g. Alt+F1 = applications menu in Xfce) never reach the terminal - change them in the desktop's keyboard
settings if a DOS program needs them. Tested: F keys, Ctrl+arrows, Shift+arrow selection, Home/End, Alt+F in EDIT and
other DOS programs; exit picocom with Ctrl+A Ctrl+X.

### Keys

Both the PuTTY forms and the xterm forms are decoded:

| Key | Bytes |
|---|---|
| F1-F12 | `ESC[11~ 12~ 13~ 14~ 15~ 17~ 18~ 19~ 20~ 21~ 23~ 24~` (F1-F4 also `ESC O P-S`) |
| Up / Down / Right / Left | `ESC[A` / `ESC[B` / `ESC[C` / `ESC[D` (plain arrows only in these forms; `ESC O A-D` is Ctrl+arrow, see below) |
| Home / End | `ESC[1~` / `ESC[4~` (also `ESC[H` / `ESC[F`, `ESC O H/F`) |
| PgUp / PgDn | `ESC[5~` / `ESC[6~` |
| Ins / Del | `ESC[2~` / `ESC[3~` |
| Shift/Alt/Ctrl + arrows, Home/End | xterm: `ESC[1;m A-D H F` with m = 1 + Shift 1 + Alt 2 + Ctrl 4 |
| Shift/Alt/Ctrl + Ins/Del/PgUp/PgDn/F5-F12 | xterm: `ESC[n;m~` |
| Shift/Alt/Ctrl + F1-F4 | xterm: `ESC[1;m P-S` |
| Ctrl+Right / Ctrl+Left (PuTTY default) | `ESC O C` / `ESC O D` (`ESC O A/B` = Ctrl+Up/Down) |
| Alt+x | `ESC x` |
| Backspace / Tab / Shift+Tab / Esc | `7F` / `09` / `ESC[Z` / `1B` |
| keypad 5 without Num Lock (xterm "Begin") | `ESC[E` = keypad 5 (scan code 4Ch); the guest's Num Lock is fixed on, so it types the digit 5 |

The terminal output (vt_out) resets cursor/keypad application modes (`ESC[?1l` `ESC>`) on every full redraw, so terminals send
normal-mode arrows (`ESC[A-D`), never `ESC O A-D`, for plain arrows.

`ESC O` followed by parameters (`ESC O 1 ; 5 A`) is not decoded (`ESC O 1` is dropped, the rest arrives as typed characters).
Modifiers become real modifier key presses around the key; they stay down while further keys with the same modifier set
follow (autorepeat) and are let go 150 ms after the last byte. A Shift release waits (at most 500 ms) only while the BIOS
keyboard buffer is non-empty and its newest key is a navigation key, so a slow program such as EDIT still sees Shift on every autorepeated
Shift+arrow. Alt and Ctrl are held for 100 ms around the key (programs like FreeDOS EDIT must see Alt down). Alt/Ctrl
combinations and umlauts take about 0.2 s; a backlog (autorepeat, paste) is not held.

Test program (host runner only, not on the boot floppy A:): `KEYTEST.COM` (`test/dos/keytest.S`, floppy `build-host/keytest.img`, `KEYTEST /E9 /Q /X`) prints the BIOS
code (INT 16h AH=10h/12h) and shift state of every key; Esc Esc ends it. Without `/Q` it writes to the screen.

### Keyboard notes

- Reserved key: **Ctrl+]** (1Dh), then `r` = redraw, `b` = reset, `s` = reset into the BIOS setup, `q` = quit; Ctrl+]
  twice = a real Ctrl+]. On a German keyboard Ctrl+] is **Ctrl++** (PuTTY sends 1Dh); Ctrl+AltGr+9 sends only a plain `]`.
  Measured on a German keyboard: Ctrl+# and Ctrl+Shift+- send 1Fh, Ctrl+Shift+6 sends 1Eh, Ctrl+ss sends nothing.
- Pasting: keys wait while the guest's BIOS keyboard buffer is full (at most 1 s), so a paste into a slow program loses
  nothing - up to about 1 KB per paste (UART receive ring; the CH340 has no hardware flow control).
- Remote keys: the host runner `--keys-at` and the CDC `keys` command share the key names of `term_keys` (`{DEL} {F2} {F10}
  {ESC} {ENTER} {UP} ...`; prefixes `SHIFT+ CTRL+ ALT+` in any order give the xterm forms, e.g. `{SHIFT+UP}`, `{CTRL+F5}`,
  `{SHIFT+TAB}`, `{CTRL+ALT+DEL}`, `{ALT+x}`). Differences: `{RESET}`/`{SETUP}` and the backslash escapes `\e \r \xNN` exist
  only in the host runner (CDC has the commands `reset`/`setup` and types a backslash literally). `{ESC}` in CDC `keys` is
  followed by a flush, so `{ESC}x` = Esc, then x; in `--keys-at` it is Alt+x. Use `{ALT+x}` for Alt in both.
- No mouse support.

### Over TCP (host runner)

- Connection type **Telnet**, host 127.0.0.1, the port given to `--tcp`. The runner answers the client's first IAC with
  WILL ECHO + WILL SGA, so PuTTY switches off local echo and line editing by itself.
- With connection type **Raw** set Terminal -> Local echo and Local line editing to **Force off** (the Raw default sends
  whole lines only; Esc and Alt keys did not arrive).
- Window 80 x 25, Translation UTF-8, font Consolas.

## Host runner (H1)

```bash
cmake --preset host && cmake --build build-host && ctest --test-dir build-host   # host build + unit tests + ctest
build-host/rp2atu_host.exe --floppy <img> [options]
```

| Option | Meaning |
|---|---|
| `--floppy <img>` | floppy image as drive A: |
| `--tcp <port>` | terminal on 127.0.0.1:<port>, one client; reconnecting forces a full redraw |
| `--headless` | cycle mode, port E9h text on stdout, `[exit N]` becomes the exit code, `[timeout]` gives 124 |
| `--realtime` / `--cycles` | wall-clock pacing / pacing by cycles |
| `--cpu-mhz <n>` | CPU clock for pacing (default 8.0) |
| `--max-seconds <n>` | run time limit |
| `--dump-text-at <ms>` | dump the text page at that time |
| `--report-boot` | report the boot time |
| `--settings <file>` | BIOS settings block (14 bytes) read at the start, written by the setup page's F10 (U2) |
| `--post-window on\|off` | POST window "Press DEL or F2 for Setup" (default on interactive, off headless) |
| `--rtc <file>` | (U6a) battery clock: a simulated DS3231 (text form, 19 hex registers 00h-12h; a missing file = a new chip with OSF set). The CMOS clock takes its valid time at the start and at every POST, `DATE`/`TIME` in DOS go back to it (file written when a write reached the chip); the simulated clock stands. Prints `RP2ATU: RTC ...` on the E9h stream and at the end `RP2ATU: rtc stats writes=.. unchanged=.. suppressed=.. rejected=.. dropped=.. errors=..` (the `rtc_*` ctests check it; stdout when headless, else stderr); box row `RTC` = `DS3231` / `DS3231 invalid` (+ note) / `None` (without `--rtc`) |
| `--rtc-read-only` | (U6a) as `rp2atu_test`: snapshots are dropped, the chip is never written (needs `--rtc`) |
| `--keys-at <ms> <text>` | type text at that guest time; escapes `\e \r \xNN`, key names `{DEL} {F2} {F10} {ESC} {ENTER} {UP} {DOWN} {LEFT} {RIGHT}` (PuTTY sequences) and, with `SHIFT+` `CTRL+` `ALT+` prefixes, the xterm sequences with modifiers: `{SHIFT+UP}` `{CTRL+F5}` `{CTRL+ALT+DEL}` `{ALT+x}` |

Realtime pacing follows the wall clock; the output pump runs every 20 ms with a budget of 1843 bytes (= 921600 baud).
The Windows console is switched to UTF-8 and VT mode and restored on exit (also after Ctrl+Break).

Examples:

```bash
build-host/rp2atu_host.exe --floppy build-host/testdisk.img --headless          # test floppy, prints [exit N]
build-host/rp2atu_host.exe --floppy build-host/bootdisk.img                     # boot floppy (FreeDOS + GW-BASIC)
build-host/rp2atu_host.exe --floppy my.img --realtime --tcp 2323                # then PuTTY: Telnet 127.0.0.1 2323
```

Use image copies. Commands inside the terminal: Ctrl+] then `r` (redraw), `b` (reset), `s` (reset into the BIOS setup;
needs the POST window), `q` (quit).

**Test floppy:** `tools/mktestdisk.py` builds `testdisk.img` in the build directory from the original FreeDOS 1.4 boot
floppy (`third_party/freedos/144m/x86BOOT.img`, see "Build and flash"; without the original the dependent ctests are
SKIP, re-run cmake after fetching it). Since U5 it is a 720 KB disk (`--kb 720`, the default; the test firmware must end below the drive B: region
of the program flash). It holds `KERNEL.SYS`, `COMMAND.COM`, `PCTEST.COM` and `CPUBENCH.COM`; the kernel CONFIG block is patched
(`SKIPCONFIGSECONDS` = FFh), no SWITCHES line, FILES=20 BUFFERS=10. Boot: reset to first port E9h byte 2746 ms guest
time. `PCTEST /E9` (groups CPU, BDA, PIT, PIC, KBD, CMOS, A20, BIOS, I15) ends with `[exit 0]`. The floppy is a build
product (FreeDOS is GPL) and is never committed.

**Boot floppy (U2b):** `tools/mkbootdisk.py` builds `bootdisk.img` (720 KB, fixed since U5) for the
interactive firmware: FreeDOS 1.4 (fast kernel, FreeCOM, `BIN\` FORMAT, SYS, FDISK, EDIT, MEM, CHKDSK - EDIT and CHKDSK
come from the install disks' package archive via `tools/fdextract.py`), GW-BASIC (`third_party/gwbasic/`, TK Chia's
release, MIT; `GWBASICA.EXE`, the variant with `TIMER`, stored as `GWBASIC.EXE`) in `BASIC\` with the programs `test/dos/basic/*.BAS`, the own texts of `test/dos/bootdisk/` (welcome text
in AUTOEXEC.BAT, README.TXT, GWBASIC.BAT = `CD \BASIC` + GW-BASIC) and `LICENSE\` (GPL-2, GW-BASIC's MIT text,
SOURCES.TXT, RP2ATU.TXT = the repository's `LICENSE`). README.TXT names the firmware version (`Firmware version
X.Y.Z`); the build checks it against the project version (`mkbootdisk.py --version`), so a version bump in
`CMakeLists.txt` needs README.TXT too. Details:
`test/dos/README.md`. The rule is `cmake/bootdisk.cmake`, shared by the host build (`build-host/bootdisk.img` for the
ctests) and the firmware build (`build/bootdisk.img` for `rp2atu`). Without the sources the target is missing and
`bootdisk_*` are SKIP.

**GW-BASIC notes:** `INKEY$` of this build does not return the cursor keys, Ins, Del, Home and End (TK Chia's OEM layer
turns them into editor codes); catch the arrows with `ON KEY(11..14) GOSUB` + `KEY(n) ON` (11 Up, 12 Left, 13 Right,
14 Down), as KLOTZ does. `TIMER` works (GWBASICA.EXE; GWBASIC.EXE of the release has none). A: is read-only: `SAVE`
gives "Disk write protected" - own programs go to B: (U5). Writes of unchanged data are accepted (see below), so `LOAD`,
`RUN "name"` and `SYSTEM` work although FreeDOS rewrites the directory entry on every FCB close.

ctests (30 before U3, 47 now: 17 new = `hdd_powercut`, `hdd_powercut_cache`, `host_nor_box_supported`/`_unsupported`/`_absent` and 12 host runner tests `hdd_*`, the latter listed in "Hard disk C: (U3)"): `unit_tests`, `unit_tests_opt`, `shift_exhaustive`, `host_e9_exit`, `host_timeout`, `host_boot_ok`,
`host_numlock`, `vt_snapshot`, `host_post_window_hint`, `host_setup_f2`, `host_setup_save`, `host_setup_box_after_save`,
`host_setup_esc`, `host_settings_load`, `mktestdisk_py`, `testdisk_boot`, `testdisk_wrong`, `testdisk_boot_time`,
`bootdisk_boot`, `bootdisk_gwbasic`, `klotz_start`, `klotz_quit`, `klotz_system`, `klotz_drop`, `klotz_gameover`,
`hello_bas`, `basic_load_system`, `basic_run_file`, `basic_save_refused`, `mkbootdisk_py`.

Machine: 80286 AT, 640 KB + 6144 KB extended, CGA text only (modes 2/3/7; graphics modes are refused with the terminal
hint "graphics mode N not supported"), BIOS banner "RP2AT-UART BIOS". Third-party notices: `THIRD_PARTY_NOTICES.md`.

### BIOS setup

- **Keys:** during the 2 s POST window ("Press DEL or F2 for Setup", interactive firmware and host runner, not in
  `rp2atu_test`) press **Del** or **F2** (PuTTY: `ESC[3~` / `ESC[12~`). No timing needed: **Ctrl+] `s`** (or the CDC
  console's `setup`) restarts the machine like Ctrl+] `b` (C:/B: saved first, refused during a USB hand-over) and the
  next POST opens the page at once (one-shot). On the page: Up/Down select, Left/Right/Space change, Enter on "Load
  Defaults", **F10** save and restart, **Esc** discard and boot on.
- **Fields:** Boot Order `A:, C:` / `C:, A:` / `A: only` (a missing or empty C: falls back to A:; default `C:, A:`), Hard Disk C: `Auto` / `Off`
  (U3: `Off` = C: is not attached, A: only; an open journal record is still completed at the start), Speaker LED `On` / `Off`. NumLock is always on at the POST (the former "NumLock at Start" byte
  is reserved and ignored).
- **Storage:** a 14-byte block "R2AU" (version 1, CRC-32) in the last 4 KB sector of the 2 MB program flash, written with
  `flash_safe_execute` (core 1 locked out) followed by a watchdog reboot. It **survives re-flashing** the firmware (only the
  `.uf2` range is rewritten); an empty or damaged sector means defaults. A failed save keeps the page open ("Saving failed -
  nothing changed"); F10 again only tries once more after another key or a change. The build checks that the firmware ends at
  least 384 KB below the sector. Host runner: the block lives in the `--settings` file.
- **System Configuration** box before every boot: Processor, Base/Ext. Memory, Display (`CGA (text only)`), Floppy A:,
  Floppy B:, Hard Disk C:, Boot Order, QSPI Speed (`Normal` / `Safe` / `Safe (auto)`), PSRAM Clock, NOR Flash
  (`W25Q128 16 MB QPI` with the mode `SPI` / `QUAD` / `QPI`, or the JEDEC ID; `not found`; the NOR SCK is in the start
  line only), RTC.
- **Beep:** every POST and every BEL (`ECHO ^G`) programs a ~0.1 s 896 Hz tone; the board shows it as a white LED flash
  (setting Speaker LED).

### QSPI speed (build option)

For self-built boards on plug-in wiring the PSRAM/NOR bus may not reach the default timing. `RP2ATU_QSPI_SPEED`
(cmake cache variable, PSRAM and NOR together):

| Value | Behaviour |
|---|---|
| `auto` (default) | start at normal; if the start-up PSRAM self-test fails, test once more at safe and run with safe when that passes |
| `normal` | 252 MHz: PSRAM 31.5 MHz (N 8, d 5) |
| `safe` | about half the SCK: PSRAM 15.75 MHz (N 16, d 7), NOR N 16, d 11 (200 MHz build: 14.29 MHz) |

A fallback shows as the status LED blinking **orange 3 times**, the start line `RP2ATU: QSPI safe (fallback)` and the box line
`QSPI Speed : Safe (auto)`. Safe costs no measurable speed (the cache hits 99.7 %). If even safe fails the start ends with
the red PSRAM code (`[exit 98]` in the test firmware). To force it: `cmake -DRP2ATU_QSPI_SPEED=safe` (delete `build/` or
re-run cmake), then build and flash. Without a NOR flash the system runs with A: only.

### Status LED

| Colour | Meaning |
|---|---|
| yellow | start-up |
| dark | running, nothing to show |
| blue (at least 30 ms) | drive access (INT 13h) |
| white (at least 50 ms) | PC speaker tone (not with Speaker LED `Off`) |
| orange | alert/warning (3 blinks = QSPI fallback) |
| red | fatal: 1 blink PSRAM, 2 NOR, 4 init error |

## Hard disk C: (U3)

C: is a hard disk (FAT, MBR, 16 heads) that lives in the NOR flash on the QSPI bus. Without a supported NOR the machine runs
with A: only, as before. DOS sector n sits at a fixed NOR address (direct mapping, no wear levelling); writes go through a
256 x 4 KB write-back cache in the PSRAM and are written back in small steps through a journal, so every 4 KB sector is
either old or new after a power loss. A power cut in the middle of a longer write can still leave the FAT inconsistent
(sectors are durable one by one, not all together): run `CHKDSK C: /F` after such a cut.

| NOR chip | C: size (cylinders x heads x sectors) |
|---|---|
| 16 MB (JEDEC capacity 18h, e.g. W25Q128) | 15.75 MiB (32 x 16 x 63) |
| 8 MB (17h, e.g. W25Q64) | 7.88 MiB (16 x 16 x 63) |
| 4 MB (16h, e.g. W25Q32) | 3.75 MiB (15 x 16 x 32) |

**Supported NOR chips:** 3-byte addressing only (4, 8, 16 MB), command set 9Fh/EBh/02h/32h/20h/D8h/05h/35h. QPI (4-4-4) is
used where the chip has it (W25Q128FV/FW), else 1-4-4 reads. The quad-enable (QE) bit is set once for Winbond (EFh) and
GigaDevice (C8h) chips when it is missing (box note "NOR: QE bit set (one-time)"); other makers run quad only if QE is already
set, else single-bit. At the start a read check (SFDP signature when present AND the header sector compared with a slow bit-banged read; start line "read check ok (SFDP + compare)") runs on
the chosen QSPI level; if it fails at normal, `auto` moves PSRAM and NOR together to safe (see "QSPI speed"); if it fails at
safe, C: stays off. Only the W25Q128FV was tested for re-programming a page (the journal needs it).

**LED rule:** blue steady = C: has unsaved data (cache lines or an open journal record); **dark = safe to power off** (at
the DOS prompt, without a write cache in the guest). Unplugging the board or flashing over USB while the LED is blue is a power
loss for C: (see above). Setup F10 and Ctrl+] `b` first write everything back ("Saving C: ..." on the last row, up to about
6 s, 13 s at worst); a guest reset only requests a sync.

**Set up C: without tools:**

1. Boot from A: (the boot floppy; with an empty C: the BIOS falls back to A:, box "Hard Disk C: 15.75 MB (empty)"). The NOR
   is not touched until the guest first writes to C:.
2. `FDISK 1 /PRI:MAX /ACTIVATE:1` (one active primary partition over the whole disk).
3. Reset with Ctrl+] `b` (FreeDOS sees the partition only after a restart).
4. `FORMAT C: /S /V:RP2ATU` and answer `YES`; then copy files, e.g. `COPY A:\BASIC\*.* C:\`, and create `C:\AUTOEXEC.BAT`
   (without one FreeCOM asks for date and time at every boot).
5. Wait until the LED is dark, then Ctrl+] `b`: the machine boots from C:.

An empty or foreign NOR (e.g. one that holds a file system of another firmware) shows as "(empty)" and is read as zeros until the first write; the first
write formats it (header, journal, first 64 KB). Foreign sectors that merely look erased (FFh) are accepted as they are;
use "Erase C:" below if the chip is used and you want a clean start.

**BIOS setup fields (Del/F2 in the POST window):** Hard Disk C: `Auto` / `Off`; Boot Order default `C:, A:` (a stored
settings block keeps its value; "Load Defaults" restores `C:, A:`); **Erase C: (whole NOR)** (below "Load Defaults", only with
a supported NOR, also with C: Off): after "All data on C: will be lost. Erase? (Y/N)" it erases the whole NOR in 64 KB steps
with a percentage display (about 50 s for 16 MB; the page stays live, **do not interrupt or power off**), then writes the
header with the mark "fully erased". F10 restarts. An interrupted erase leaves "erase interrupted": C: is read-only and empty
until the erase is repeated from the setup.

**Box texts (Hard Disk C:):** `15.75 MB` (ready), `15.75 MB (empty)` (nothing written yet), `Off`, `none (no NOR)`,
`not supported` (unsupported NOR ID or failed read check), `incompatible format` (valid header with another
version/geometry; C: is not attached, repair via Setup "Erase C:"), `erase interrupted`. The console shows the NOR mode in the
start line (`NOR 4-4-4 QPI`) and a statistics line per sync pass (`RP2ATU: C: synced ...`, with the longest sync step, the
longest BUSY wait and the core-0 stack high-water mark).

**Measured (2026-12-20, RP2040-Zero, W25Q128FV):** erase 4 KB (20h) 84-100 ms (avg 88), 64 KB (D8h) 156-227 ms, page program
0.65 ms; "Erase C:" about 50 s; longest sync step 2.5 ms, longest BUSY wait 71 ms, worst core-0 block about 0.42 s at the
datasheet maximum; overwriting existing data about 20 KB/s sustained, writing into erased space about 270 KB/s (host
model with board timings); at most 32 dirty cache lines (128 KB), so the restart flush takes about 6 s (13 s worst case);
core-0 stack high-water 1552 of 4096 B (guest install run, U3 task 5); SRAM free about 90 KB; CPUBENCH within layout noise of U2.

**Host runner options (C:):**

| Option | Meaning |
|---|---|
| `--hdd <nor-file>` | raw NOR image as the NOR chip with C:; a missing file is a blank chip; flushed and saved at the end |
| `--nor-size 4\|8\|16` | simulated chip size in MB (default 16) |
| `--hdd-cut-after <ops>` | power cut after that many NOR operations; the partial image is saved, exit code 75; `0` = no cut, but the end of the run is a power cut (no flush) |
| `--hdd-cut-from <ms>` | guest time at which the cut counter is armed |
| `--hdd-export <img>` | after the flush, write C: as the guest sees it (a raw hard disk image) |
| `{RESET}` (in `--keys-at`) | Ctrl+] `b` (restart with a flush of C:) |
| `{SETUP}` (in `--keys-at`) | Ctrl+] `s` (the same restart, the POST opens the BIOS setup; ctests `host_setup_restart`, `host_setup_restart_esc`) |

In Git Bash write a backslash inside `--keys-at` as `\x5c`. New ctests (`hdd_*`, together about 3 s; the ones using the boot
floppy are SKIP without it): `hdd_boot_fallback`, `hdd_boot_fallback_foreign`, `hdd_setup_erase`, `hdd_setup_erase_cut`,
`hdd_guest_install` (FDISK, FORMAT, COPY, boot from C:; leaves `build-host/hdd_freedos.nor`/`.img`), `hdd_cut_idle`,
`hdd_cut_write`, `hdd_cut_flush` (the cut tests each have a `_check` stage: CHKDSK, `/F` where needed). The power-cut harness
`hdd_powercut` is a separate executable with two ctests (`hdd_powercut`, `hdd_powercut_cache`; `--cuts N --seed S`; 50 000 cuts were run once for the phase).

**Known:** `CHKDSK C:` takes about 16 s on a nearly empty 16 MB C: (to be looked at in the performance stage).

**Drive B: (U5):** a writable 720 KB floppy in the program flash (region 13F000h-1FEFFFh, `include/rp2atu/flash_layout.h`),
stored with the C: journal store in the layout "Floppy 720K" behind its own 64-line cache (`include/rp2atu/bdrive.h`).
First start: the region is erased and an empty FAT12 disk "RP2ATU B" is written (`fat12_blank.h`). `FORMAT B: /U` works
(INT 13h AH=05h is accepted on B: without writing). A failed write-back to the flash reaches DOS as INT 13h status CCh
(a hard disk code): DOS shows "General failure". Box row "Floppy B:" (`720 KB (flash)`, `incompatible`, `not attached`
with a note for an image overlap or a flash error, `None`). Every
firmware must end below 13F000h: the post-build check `cmake/flash_guard.cmake` stops the build otherwise, and
`bdrive_open` never touches the region when the running image reaches into it. Host runner options:

| Option | Meaning |
|---|---|
| `--bflash <file>` | raw 768 KB image of the B: region; a missing file is an erased region (first start); flushed and saved at the end |
| `--bflash-cut-after <ops>` / `--bflash-cut-from <ms>` | power cut on the region as `--hdd-cut-after` / `--hdd-cut-from` (exit 75) |
| `--bflash-export <img>` | after the flush, write B: as the guest sees it (a 720 KB image) |

ctests `bdrive_first_format`, `bdrive_blank_dos`, `bdrive_persist` (+ `_check`), `bdrive_cut_write` (+ `_check`),
`bdrive_format`, `bdrive_incompatible` (+ `_dos`); B: header of another version for tests: `tools/hexfile.py bversion`.

USB hand-over in the host runner (U5 task 5): with `--usb-pc` the setup shows "USB: B: to PC" / "USB: C: to PC" and a
simulated PC drives the mass-storage LUN like TinyUSB/Windows (re-enumeration, mount, 4 KB WRITE10/READ10 pieces at
about 1 MB/s, eject). The setup refuses a hand-over while it holds unsaved changes ("Press F10 to save the changes
first") - every hand-over ends with a restart that saves nothing.

| Option | Meaning |
|---|---|
| `--usb-pc put:<img>` / `get:<img>` | the PC writes the image from sector 0 / reads the whole drive into img |
| `--usb-pc touch` | what Windows reads after the mount: sector 0, then sectors 1-63 |
| `--usb-pc scatter:<img>` | Explorer-like: reads the drive, writes only the changed sectors in pieces of 1-3 sectors (FAT first and again last, data runs backwards, READ10s between) |
| `--usb-pc eject` / `unmount` | Windows "Eject" (SYNCHRONIZE CACHE, PREVENT ALLOW, START STOP) / "safely remove hardware" |
| `--usb-pc wait:<ms>` / `none` | the PC idles for ms / no PC at all (the export waits for it) |
| `--keys-at r<n>+<ms>` / `m<n>+<ms>` | keys ms after the n-th restart by the runner / the n-th mount by the PC (also `--dump-text-at`) |

ctests `usb_b_pc_to_dos`, `usb_b_scatter`, `usb_b_dos_to_pc`, `usb_c_get`, `usb_c_put` (+ `_boot`), `usb_esc_confirm`,
`usb_status_page`, `usb_esc_no_host`, `usb_b_unmount`, `usb_actions_*`, `usb_b_cut_saving` (+ `_check`); the drive at
the end (`--bflash-export` / `--hdd-export`) is compared bit by bit with the PC's image. `tools/fat12.py add|cmp` builds
(text, pseudo-random and deleted files - fragmentation) and compares the PC's images.

## USB drives (U5)

The Zero's USB-C port is a composite device: the CDC console (diagnostics, `[exit N]`, BOOTSEL reset for `picotool -f`) plus a mass-storage interface with **one**
LUN. Outside a hand-over (below) the PC sees an empty removable drive ("no medium"); the system is not connected to the PC unless you ask for it.

**Drive B:** a writable 720 KB floppy in the program flash (13F000h-1FEFFFh). It survives power off and **re-flashing** (a `.uf2` only rewrites the
firmware range). The first start with an empty region prepares it (about 7 s, the terminal shows "Preparing drive B: (first start)"; keys typed meanwhile
are dropped). `FORMAT B:` works. Own programs (GW-BASIC `SAVE`, EDIT) go here because A: is read-only. B: cannot be booted from.

**Hand-over to the PC (BIOS setup only):**

1. Press Del or F2 in the POST window; on the setup page select **"USB: B: to PC"** or **"USB: C: to PC"** and press Enter ("USB: C: to PC" appears only while
   C: is attached and valid). One drive at a time. Unsaved setup edits block it ("Press F10 to save the changes first").
2. The system saves C:/B:, reads B: into the PSRAM (C: is served directly) and re-enumerates the USB device: the **USB COM port disappears for 1-2 s** (reconnect
   the serial terminal on the CDC port). The page asks "Connect the Zero's USB-C port to the PC".
3. Windows shows a **removable disk** (a drive letter of its own choosing; it may add "System Volume Information"). Copy, rename and delete files. Long file
   names appear as 8.3 names in DOS (`60WEBC~1.JPG`).
4. **Eject** the drive in Explorer (or "Safely remove"). The hand-over also ends when the PC suspends the bus for 2 s or longer after the drive was mounted, and
   with **Esc** in the terminal (when the PC has not ejected: "The PC has not ejected B:. Disconnect anyway? (Y/N)"). The system then saves ("Saving B: n blocks
   left") and **restarts** (every hand-over ends with a restart; DOS never sees changes without it).

**Speed:** C: written over existing data runs at about 20 KB/s (erase-bound, as in U3), into free space much faster (about 3 MB in 30-60 s measured). For a full
C: restore do **Setup -> Erase C:** first, then write the image. Reading ran at about 574 KB/s in a first probe (XIP direct, no PSRAM hand-over). B: is copied through the PSRAM at full USB speed and written back
at the end (only changed 4 KB sectors).

**Win32 Disk Imager** (<https://sourceforge.net/projects/win32diskimager/>) works for images: B: reads as **741 376 bytes** (1448 sectors: the 1440 floppy
sectors plus 4 KB of zero padding; the LUN reports 1448 sectors so that Windows treats it as a removable disk with "Eject" instead of a floppy). Writing such an
image back works (zeros in the padding are accepted and ignored). C: is the raw disk (MBR + FAT16 partition, 16 MB on a 16 MB NOR): read/write it with administrator
rights and pick the **right drive letter** - the tool writes whatever drive you select. Never accept Windows' offer to initialise or format C:.

**Watchdog and crash records:** a hardware watchdog (8 s) restarts the board if core 0 stops (core 1: about 11 s). A short record in uninitialised RAM survives the
reset and is printed at the next start: console `RP2ATU: watchdog reset - last core 0: <place>, core 1: <place>, USB: export <state>..., usb irqs N, core-0 loops N,
core-1 beats N, at N ms` (again as `last watchdog reset` at every Ctrl+] `b`), the terminal's bottom row "WATCHDOG RESET - core 0: ..." for 3 s, `panic on core N: "..."`
and `hardfault on core N: pc 0x... lr 0x...`. **A watchdog reset is like a power loss for C: and B:** (unsaved cache contents are lost; every 4 KB sector keeps its
old or new content; run `CHKDSK /F` if DOS complains). The watchdog is stopped before BOOTSEL entry (picotool `-f`), so it cannot interfere; flashing over USB or unplugging with the LED blue is still a power loss for C: and B:. A reset during a hand-over loses what the PC wrote: for C: up to the unsynced cap (128 KB, still in the cache), for B: everything written in that hand-over (it lives only in the PSRAM copy until SAVING). Debug build `-DRP2ATU_WD_TEST=ON` adds Ctrl+] `w`/`W` (stall core 1/0), `p`
(panic), `h` (HardFault via `BX` to an even address; the first version, an unaligned read, was split into byte loads by GCC and never faulted), `d` (old disconnect path).

**Flash guard:** every firmware (also `bench`, `rp2atu_test`) must end at or below 13F000h, otherwise `cmake/flash_guard.cmake` stops the build; the running
firmware checks the same limit before it touches B:. The test floppy and the boot floppy are 720 KB.
Bench group `f` (program flash timing, writes the area 1C0000h-1FEFFFh = inside B:) is listed in the bench table above.

**Host runner options of U5** (details in "Hard disk C: (U3)" above, after "Drive B: (U5)"): `--bflash <file>`, `--bflash-cut-after <ops>`, `--bflash-cut-from <ms>`,
`--bflash-export <img>`; `--usb-pc put:<img>|get:<img>|touch|scatter:<img>|eject|unmount|wait:<ms>|none` (simulated PC, repeatable); `--keys-at` /
`--dump-text-at` times `r<n>+<ms>` (after the n-th restart) and `m<n>+<ms>` (after the n-th mount by the PC). New ctests: `bdrive_first_format`, `bdrive_blank_dos`,
`bdrive_persist` (+ `_check`), `bdrive_cut_write` (+ `_check`), `bdrive_format`, `bdrive_incompatible` (+ `_dos`), `usb_b_pc_to_dos`, `usb_b_scatter`,
`usb_b_dos_to_pc`, `usb_c_get`, `usb_c_put_boot`, `usb_esc_confirm`, `usb_status_page`, `usb_esc_no_host`, `usb_b_unmount`, `usb_actions_*`, `usb_b_cut_saving` (+ `_check`);
74 ctests and 998 unit tests in total.

## Board firmware (U1)

Two firmwares run the machine on the RP2040-Zero: `rp2atu` (interactive, terminal on the CH340 line) and `rp2atu_test`
(test mode: output over USB-CDC, ends with a statistics line and `[exit N]`). Flash **only** over USB (no SWD on the Zero):

```bash
picotool load -x -f build/rp2atu.uf2          # interactive
picotool load -x -f build/rp2atu_test.uf2     # test run; read the CDC console until [exit N] (about 280 s)
```

Drive A: is a floppy image embedded in the firmware (XIP flash, read-only: a write of data identical to the sectors
already there succeeds without effect - FreeDOS rewrites unchanged directory entries on FCB close -, any other write
answers 03h "write protected"; a program probing write protection with an unchanged write sees a writable disk;
720 KB - since drive B: (U5) a 1440 KB image no longer fits below 13F000h and the flash guard stops the build). `rp2atu` takes the boot floppy: CMake cache variable `RP2ATU_FLOPPY`, empty by default = `build/bootdisk.img`,
built in the firmware build from `third_party/` (see "Boot floppy"; no host compiler needed), or any image file;
`rp2atu_test` the test floppy, `RP2ATU_TEST_FLOPPY` (default `build-host/testdisk.img`, made by the host build). The
images are never committed; without one the firmware's target is an error target that names the missing step. Flash use of
`rp2atu` with the 720 KB boot floppy: 971 596 bytes (U5 task 3: 1 005 264 bytes; `rp2atu_test` with the 720 KB test
floppy 985 812 bytes). Every firmware (also `bench`) must end at or below flash offset 13F000h, where drive B: begins:
`cmake/flash_guard.cmake` (post-build, numbers from `include/rp2atu/flash_layout.h`) prints the room left and fails the
build otherwise.

**Publishing a firmware with the boot floppy:** it contains FreeDOS components (GPL-2). The corresponding source code
of these components (kernel, FreeCOM, FORMAT, SYS, FDISK, MEM, EDIT, CHKDSK - list and URLs in
`test/dos/bootdisk/SOURCES.TXT` and `THIRD_PARTY_NOTICES.md`) is provided as an archive next to each release (release
asset, see "Making a release").

**Machine:** core 0 runs the 252 MHz / 1.15 V emulation (`-DRP2ATU_EMU_SYS_KHZ=252000`, `200000` possible - not measured on the board), 80286 AT, guest
memory 640 KB + 6144 KB behind a 64 KB / 32-byte-line / 2-way cache on the PSRAM (QPI 31.5 MHz). A self-test of the PSRAM
(256 KB, ~512 ms) runs at start. Guest address = PSRAM address for 0-9FFFFh and 100000h-6FFFFFh; 700000h-7FFFFFh is the
C: sector cache (U3). Guest time follows the wall clock. Core 1 does the terminal (UART0 921600, TX by DMA, at most 1843 bytes
per 20 ms), USB-CDC and WFE idle.

**Test run:** `rp2atu_test` waits up to 10 s for the CDC host (DTR + 50 ms), ignores UART input, runs `CPUBENCH /E9` and
`PCTEST /E9` from the floppy and prints a statistics line, then `[exit N]`. Statistics line: `run avg` = guest cycles over the
whole run divided by wall time (the speed figure); `cpu ... cycles/s` = only the last one-second window (not a speed
metric); at the end `uart overruns`, `uart errors`, `rx drops` (UART RX ring full), `key drops` (key ring full) and
`con drops` (console ring full, interactive build only) - all 0 in a normal run.

**LED / exit codes:** PSRAM self-test failure = `[exit 98]` + red LED code 1; any other init failure = `[exit 99]` + red
LED code 4. Otherwise `[exit 0]` = all PCTEST groups passed.

**Debug counters** (ELF symbols, readable with a debug probe on a board that has SWD; the RP2040-Zero has none): `rp2atu_exit_code`, `rp2atu_con_out_bytes`,
`rp2atu_core0_loops`, `rp2atu_term_rx_discarded`, `rp2atu_con_drops`, `rp2atu_term_redraws_on_input`,
`rp2atu_term_key_drops`, `rp2atu_term_key_stalls`, `rp2atu_uart_rx_overruns`, `rp2atu_uart_rx_errors`,
`rp2atu_uart_rx_drops`.

**Build options:** `RP2ATU_EMU_SYS_KHZ` (emulation clock, set once at start); `RP2ATU_CACHE_HIT_COUNT` (default ON, counts
cache hits for the statistics, costs ~0.9 %); `RP2ATU_PCPROF` (PC sampling profile; map the samples to functions with
`py tools/pcprof_map.py` and the ELF of that build).
`RP2ATU_QSPI_SPEED` = `auto` (default) \| `normal` \| `safe` (U2): PSRAM/NOR timing level; `auto` runs normal and, if the
start-up PSRAM self-test fails, tests once more at safe (about half the SCK) - passing there runs with safe, start line
`RP2ATU: QSPI safe (fallback)`, LED orange code 3. `RP2ATU_QSPI_FAIL_NORMAL=ON` (probe) makes the normal self-test fail.
`RP2ATU_TEST_HDD=ON` lets `rp2atu_test` open C: (default OFF: the test firmware never writes the NOR).
`RP2ATU_TEST_RTC_WRITE=ON` lets `rp2atu_test` write the DS3231 (default OFF: it only reads the clock, see "Battery clock").
`RP2ATU_NOR_PROBE=off|absent|unsupported|readfail|readfail_normal` (probe) fakes the NOR start: no ID, unsupported ID, read check
failing at every level / only at normal.
The start also reads the NOR's JEDEC ID (read only; no NOR is no error, line `RP2ATU: NOR none (...)`).

### Battery clock DS3231 (U6a)

An optional DS3231 module on I2C1 (GP10/GP11, 100 kHz) keeps date and time without the PC.
Right before the power-on the firmware reads it; the console (USB-CDC only, never the terminal) shows
`RP2ATU: RTC DS3231 2026-12-21 14:03:05 (25 C)` / `... time invalid (OSF)` / `... time invalid` / `... read error` /
`RP2ATU: RTC none`, then `RP2ATU: rtc start <us> us, I2C <Hz> Hz, read/write|read-only`. A valid time sets the guest's
CMOS clock; otherwise the CMOS starts at 1990-01-01. Every POST (power-on, Ctrl+Alt+Del, Ctrl+] b/s, CDC reset/setup,
end of a USB hand-over) reads the chip again. `DATE` / `TIME` in DOS (INT 1Ah or ports 70h/71h) go back to the chip from
the main loop (~2 ms); a chip time less than 2 s from the set is kept (the FreeDOS kernel sets the clock at every boot
with the time it just read). Box "System Configuration" row `RTC`: `DS3231` / `DS3231 invalid` (with the note
`RTC: time invalid - set it with DATE and TIME` under the box) / `None`. An empty backup cell means OSF after every power
loss: set the time once with `DATE`/`TIME` (or bench `r set yes ...`). No module: no further I2C access at all.
`rp2atu_test` only reads (sets are dropped and counted as `suppressed`) unless built with `RP2ATU_TEST_RTC_WRITE=ON`.
Counters line (before `[exit N]` of the test build and with every Ctrl+] b of the interactive one):
`RP2ATU: rtc <n> notices, <n> writes, <n> unchanged, <n> suppressed, <n> errors, <n> rejected, <n> I2C errors`.

### Terminal over CH340 (board)

PuTTY settings as in "Terminal" (Serial, the CH340 COM port, 921600, 8N1, flow control None, UTF-8, Consolas). The
interactive build does not wait for a host: the **first keypress after >= 60 s of silence forces a full redraw**, so PuTTY can
be opened after the board started. Ctrl+] (German keyboard: Ctrl++) then `r` = redraw, `b` = reset, `s` = reset into the
BIOS setup; `q` is ignored on the board (nothing to quit). Keys are held back while the guest reads slowly, but if it takes no key for 1 s with the key
ring full (hung guest), the board reads on and drops the keys that do not fit, so Ctrl+] r/b always arrive. Pasting more
than ~1 KB may therefore lose characters when the guest reads slowly.

### Remote work: CDC command console

The interactive firmware `rp2atu` also takes commands on its USB-CDC console (the test build ignores them). ASCII lines
ending with CR or LF, other bytes are ignored, at most 200 characters; every reply line starts with `RP2ATU: `. The
console needs **DTR** (stdio's output): serial terminals such as PuTTY or picocom and pyserial set it. On Windows a COM
port has one owner at a time - close a terminal on the CDC port before `uartctl.py cdc`.

| Command | Effect |
|---|---|
| `screen` | the current 80x25 text screen: `RP2ATU: screen begin 80x25 cursor row R col C` (0-based; `cursor hidden (...)`), 25 rows (CP437 -> UTF-8 as on the terminal, trailing blanks trimmed), `RP2ATU: screen end` |
| `reset` | as Ctrl+] `b` (C:/B: saved first; refused during a USB hand-over) |
| `setup` | as Ctrl+] `s` (the same restart, the POST opens the BIOS setup) |
| `rtc` | (U6a) the battery clock: a pending set is written, the DS3231 read again; replies `RP2ATU: rtc <state>` (as the start line), the counters line and `RP2ATU: rtc I2C <n> transfers, ... longest <us> us, this answer <us> us, ...` (core 0 answers through the console) |
| `keys <text>` | type text as if it came from PuTTY (same key path and key gate): everything after `keys `, plus key names `{ENTER}` `{ESC}` `{TAB}` `{BKSP}` `{UP}` `{DOWN}` `{LEFT}` `{RIGHT}` `{HOME}` `{END}` `{PGUP}` `{PGDN}` `{INS}` `{DEL}` `{F1}`..`{F12}` (case-insensitive; the names shared with the host runner's `--keys-at`, without `{RESET}`/`{SETUP}` and without backslash escapes), each with `SHIFT+` `CTRL+` `ALT+` prefixes (any combination, each once) as the xterm sequence with modifiers (`{SHIFT+UP}`, `{CTRL+F5}`, `{CTRL+ALT+DEL}` = Ctrl+Alt+Del warm boot), `{SHIFT+TAB}`, `{ALT+x}` = Alt+character; `{ESC}` is the Esc key at once (followed by a flush: `{ESC}x` = Esc, then x; in `--keys-at` it would be Alt+x, use `{ALT+x}`) |
| `help` | the list |

```bash
py tools/uartctl.py cdc screen                  # prints the screen block (exit 2 without "screen end" in 5 s)
py tools/uartctl.py cdc setup                   # restart into the setup
py tools/uartctl.py cdc "keys {DOWN}{RIGHT}{F10}"
py tools/uartctl.py cdc "keys dir{ENTER}"       # other commands: prints what arrives within --timeout (1.5 s)
```

While a reply is being sent the console's own lines wait (core 0 waits if the console ring fills meanwhile;
a reply nobody reads is dropped after 0.5 s, or at once without DTR). "keys" queues up to 512 bytes; core 1 never waits
on the CDC. Counters (ELF symbols, readable over SWD on a board that has it): `rp2atu_cdc_cmds`,
`rp2atu_cdc_replies_dropped`.

### Measured results (U1, 2026-12-20)

| Item | Value |
|---|---|
| First board run | PCTEST FAIL=0, `[exit 0]`; final 10/10 reboots `[exit 0]` |
| CPUBENCH | 66 150 loops/s (hit counting on), 66 764 with `RP2ATU_CACHE_HIT_COUNT` off (~0.74 MIPS) |
| Cache hit rate / PSRAM errors / rt drops | 99.7 % / 0 / 0 |
| SRAM | .data ~47 KB, .bss ~117 KB (cache ~77 KB), ~98 KB free |
| Flash | 1.63 of 2 MB (floppy 1.44 MB) |

Tried and dropped: fixed cache geometry (+0.3 %), tag-only fast path (+0.6 %), PSRAM header code in RAM (0 %), 64-byte
lines (CPUBENCH 0, run average +1.4 %). Kept: `-O3` for the core (+3.9 % over `-O2`). Profile: `cpu_run` 44 % (per-instruction
preamble ~37 %, a later performance stage), `cpu_alu16` 6.4 %, `cpu_window_refill` 4.5 %.

## History

The comments in the sources name the development stage (and its "task n") in which a part was added or changed:

| Stage | Content |
|---|---|
| U0 | hardware set-up and measurements: PSRAM, NOR, CH340 line, system clock, status LED (bench firmware) |
| H1 | the AT machine (80286, CGA text card, own BIOS) on the host, screen as a VT/ANSI stream (host runner) |
| U1 | the machine on the board: firmwares `rp2atu` and `rp2atu_test`, PSRAM cache, terminal on core 1 |
| U2 | BIOS setup page, box "System Configuration", QSPI speed levels, LED meanings |
| U2b | boot floppy A: with FreeDOS, GW-BASIC, HELLO and KLOTZ |
| U3 | hard disk C: in the NOR flash (direct mapping + journal, write-back cache in the PSRAM) |
| U4 | remote control over the CDC console (`screen`, `keys`, `setup`, `reset`), Ctrl+] `s` |
| U5 | drive B: in the program flash, USB hand-over of B:/C: to the PC, watchdog with crash records |
| U6 | battery clock DS3231 (U6a) |
| T | terminal keys: xterm and PuTTY forms, held modifiers |
