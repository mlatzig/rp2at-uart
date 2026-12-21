# Third-Party Notices

RP2AT-UART's own code, tools, documents and boot-floppy files are by Mario Latzig and licensed under the MIT licence
(`LICENSE`; scope in `NOTICE`). This file lists the third-party material that is part of the repository, the material
that was only consulted, and the third-party software that a built firmware image contains.
A short overview is the table "Licences" in [`README.md`](README.md); what to observe when you pass on a firmware
you built yourself is in [`docs/building.md`](docs/building.md#licence-note-for-your-own-builds).

## In this repository

### Unity (unit test framework)

- Project: Unity 2.7.0 by ThrowTheSwitch.org, https://github.com/ThrowTheSwitch/Unity
- Used for: `lib/unity/` (unmodified), host unit tests only; not part of the firmware.
- License: MIT, full text in `lib/unity/LICENSE.txt`.

### Raspberry Pi Pico SDK USB descriptors

- Work: `src/rp2_common/pico_stdio_usb/stdio_usb_descriptors.c` of the Raspberry Pi Pico SDK 2.3.1 (based on a
  MicroPython file), https://github.com/raspberrypi/pico-sdk
- Used for: `src/hw/usb_desc.c` (copied and extended by the mass storage interface; the original notice is kept in the
  file).
- License: MIT, Copyright (c) 2020 Raspberry Pi (Trading) Ltd., Copyright (c) 2019 Damien P. George; full text in the
  file header and in the release archive (`licences/usb-descriptors-MIT.txt`).

### Pico SDK import script

- Work: `pico_sdk_import.cmake` of the Raspberry Pi Pico SDK 2.3.1, https://github.com/raspberrypi/pico-sdk
- Used for: `pico_sdk_import.cmake` in the repository root (copied unchanged; locates the SDK for the build).
- License: BSD 3-Clause, Copyright (c) 2020 Raspberry Pi (Trading) Ltd.; text in the file header.

### The Ultimate Oldschool PC Font Pack (8x8 font of the BIOS)

- Work: The Ultimate Oldschool PC Font Pack v2.2 by VileR, https://int10h.org/oldschool-pc-fonts/
- Used for: `tools/data/font_cp437_8x8.c` (adapted material: the PxPlus IBM CGA glyphs rendered to an 8x8 bitmap table
  in CP437 order), read by `tools/mkbios.py` and embedded in the BIOS ROM of every firmware as the 8x8 font (`FONT8`,
  F000:FA6E). The table is shared under the same license.
- License: Creative Commons Attribution-ShareAlike 4.0 International (CC BY-SA 4.0), full text in
  `tools/fonts/LICENSE-oldschool-pc-fonts.txt`; https://creativecommons.org/licenses/by-sa/4.0/

### SparkFun EAGLE library (memory chip footprints of the author's board)

- Work: the `SparkFun-DigitalIC` EAGLE library of SparkFun Electronics, https://github.com/sparkfun/SparkFun-Eagle-Libraries
- Used for: the parts U$1 and U$2 (device AT25FS010, package SO08WIDE) embedded in `hardware/dev-pi-pico-zero-02.sch`
  and `hardware/dev-pi-pico-zero-02.brd`; the library description with the licence notice is kept in both files.
  The rest of the design files is MIT (see `hardware/README.md`).
- License: Creative Commons Attribution-ShareAlike 4.0 International (CC BY-SA 4.0),
  https://creativecommons.org/licenses/by-sa/4.0/

### EAGLE library `ch340g` (USB-serial converter of the author's board)

- Work: the EAGLE library `ch340g` (symbol and package of U$3), embedded in `hardware/dev-pi-pico-zero-02.sch` and
  `hardware/dev-pi-pico-zero-02.brd`.
- Origin: third-party library of unknown origin; not covered by the MIT licence of the author's design. If you are its
  author, please open an issue: https://github.com/mlatzig/rp2at-uart/issues

The other embedded EAGLE parts come from the standard libraries of CadSoft EAGLE 6.5 and from the author's own
libraries.

## Consulted only (no code taken)

### MartyPC

- Project: MartyPC, https://github.com/dbalsom/martypc
- Used for: MartyPC's V20 core (`crates/lib/marty_core/src/cpu_vx0/execute.rs`, `muldiv.rs`, `bcd.rs`, `string.rs`) was
  consulted for the 80186 instructions in `src/core/cpu_186.c` (PUSHA/POPA, BOUND, IMUL imm, INS/OUTS, ENTER/LEAVE,
  C0/C1); reimplemented in C, no source files were copied.
- License: MIT, MartyPC Copyright 2022-2026 Daniel Balsom. Full licence text:

```
MIT LICENSE

MartyPC Copyright 2022-2026 Daniel Balsom

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

### SingleStepTests 80286 (behaviour source)

- Project: SingleStepTests/80286, https://github.com/SingleStepTests/80286
- Used for: the 80286 behaviour of the CPU core (`src/core/cpu_286.c`, `src/core/cpu_186.c`) was derived from this
  corpus; no code was taken from it. The corpus itself is not part of this project and is not distributed.
- License: MIT, Copyright (c) 2025 Daniel Balsom. The licence text is the MIT text quoted above with that copyright
  line.

## Contained in the firmware images (not in this repository)

### Raspberry Pi Pico SDK and TinyUSB

- Projects: Raspberry Pi Pico SDK 2.3.1 (incl. boot stage 2 and runtime), https://github.com/raspberrypi/pico-sdk, and
  TinyUSB (part of the SDK), https://github.com/hathach/tinyusb
- Used for: every firmware is linked against the SDK; the USB device stack (CDC console, mass storage) is TinyUSB.
- License: Pico SDK BSD 3-Clause (Copyright (c) 2020 Raspberry Pi (Trading) Ltd.), TinyUSB MIT (Copyright (c) 2018, hathach
  (tinyusb.org)); the texts are in the SDK (`LICENSE.TXT`, `lib/tinyusb/LICENSE`) and in the release
  archive.
- The SDK's printf (`src/rp2_common/pico_printf/printf.c`, linked into every firmware) is by Marco Paland
  (Copyright (c) 2014-2019 Marco Paland, PALANDesign Hannover), MIT licence; its notice is in the file header and in the
  release archive (`licences/pico-printf-MIT.txt`).

### C library of the toolchain

- Every firmware links the C library newlib and libgcc of the Arm GNU Toolchain (tested: 15.2.Rel1, newlib 4.5.0).
- License: newlib is a collection of files under BSD-style and similar licences, listed in its `COPYING.NEWLIB`
  (newlib 4.5.0, https://sourceware.org/newlib/; copied unchanged to `tools/licences/COPYING.NEWLIB` and into the
  release archive as `licences/newlib-COPYING.NEWLIB`); libgcc is under the GPL with the GCC Runtime Library
  Exception, which needs no notice.

### FreeDOS 1.4 (floppy A: of the firmware)

- Project: FreeDOS 1.4, https://www.freedos.org/
- Used for: the boot floppy `bootdisk.img` of the interactive firmware `rp2atu` (`tools/mkbootdisk.py`): FreeDOS 1.4
  kernel, FreeCOM and FORMAT, SYS, FDISK, MEM, EDIT, CHKDSK (the last two from the install disks' package archive), and
  the test floppy `testdisk.img` of `rp2atu_test` and the host tests (`tools/mktestdisk.py`: kernel, FreeCOM). Both are
  build products made from the original FreeDOS floppies (`tools/fetch_third_party.py` -> `third_party/`) and embedded in the
  firmware as drive A: (`src/hw/floppy_image.S`, CMake cache `RP2ATU_FLOPPY` / `RP2ATU_TEST_FLOPPY`). Only the kernel's
  CONFIG block is patched (no F5/F8 prompt, `tools/mktestdisk.py`); every other file is unchanged. The boot floppy
  carries the GPL-2 text (`LICENSE\COPYING`, taken from the FreeDOS packages), `LICENSE\SOURCES.TXT` with the
  download and source URLs and `LICENSE\RP2ATU.TXT` (this project's MIT licence, for its own files on the floppy).
- Origin: FreeDOS 1.4 floppy edition,
  https://www.ibiblio.org/pub/micro/pc-stuff/freedos/files/distributions/1.4/FD14-FloppyEdition.zip (SHA-256
  `45b1fa7c52dd996c3bfa5e352ffcd410781b952a6ad629f15a4c9ec4bbaefc5a`, as in the distribution's `verify.txt`).
- Components on the boot floppy and their sources (package archives of the FreeDOS 1.4 repository,
  https://www.ibiblio.org/pub/micro/pc-stuff/freedos/files/repositories/1.4/base/, the versions whose binaries match the
  floppy edition; `tools/fetch_third_party.py --list` prints the URLs and SHA-256 values): kernel incl. SYS
  (`kernel/20250409.9/kernel.zip`, https://github.com/FDOS/kernel), FreeCOM (`freecom.zip`,
  https://github.com/FDOS/freecom), FORMAT (`format/20250409.9/format.zip`), FDISK (`fdisk/20250316.0/fdisk.zip`), MEM
  (`mem.zip`), EDIT (`edit.zip`), CHKDSK (`chkdsk/20250316.0/chkdsk.zip`). The unversioned `fdisk.zip`/`chkdsk.zip`
  in `base/` are newer packages and do not match.
- GPL-2 section 3(a): the corresponding source code of these components (the package archives, unchanged) is provided
  as an archive next to each published release of the firmware (`rp2at-uart-<version>-sources-and-licences.zip`).
- EDIT: `edit.zip` lacks the source of the D-Flat+ library EDIT 0.9b links (`DFLATP*.LIB` and its tools library
  `DTOOL0*.LIB`). The release archive therefore also holds `dfp100s.zip` (D-Flat+ 1.0.0, `files/devel/libs/dflat/` on
  ibiblio, unchanged; GPL or a special LGPL), the closest upstream release, with the source of both libraries; the
  exact library version inside EDIT 0.9b cannot be confirmed.
- License: GNU General Public License version 2 (the FreeDOS components keep their licenses). A firmware image built
  with a FreeDOS floppy must not be passed on without the licence text and the corresponding source code (or a written
  offer); `-DRP2ATU_FLOPPY=<img>` builds a firmware with another floppy.

### GW-BASIC (floppy A: of the firmware)

- Work: GW-BASIC, Microsoft's source release https://github.com/microsoft/GW-BASIC, built by TK Chia
  (https://codeberg.org/tkchia/GW-BASIC, release 20261005, `GWB26A05.ZIP`, SHA-256
  `077e4b36c079fecbd127cc85a01ce6b4d6ad9e8546c7e6a6d43e5c3a37243d6b`).
- Used for: `BASIC\GWBASIC.EXE` on the boot floppy `bootdisk.img` (the release's `GWBASICA.EXE`, copied unchanged;
  `tools/fetch_third_party.py` -> `third_party/gwbasic/`); not part of this repository.
- License: MIT, Copyright (c) Microsoft Corporation; the OEM modules of TK Chia's build carry "(C) Copyright
  D. Spinellis, S. Gros, T.K. Chia 2020--2022" (`OEM.ASM`, also shown in the program's start banner); text with both
  lines in `test/dos/bootdisk/GWBASIC.TXT`, on the floppy as `LICENSE\GWBASIC.TXT`.

## Not included

No commercial software is part of this repository or of a published firmware image.
