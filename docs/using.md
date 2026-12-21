# Using RP2AT-UART

This page explains the emulated PC once it runs: loading the firmware, the start, the BIOS setup, the drives, the clock
and the status LED.

Contents:

- [Loading the firmware](#loading-the-firmware)
- [The start](#the-start)
- [BIOS setup](#bios-setup)
- [Drive A: the boot floppy](#drive-a-the-boot-floppy)
- [Drive B: your own floppy](#drive-b-your-own-floppy)
- [Setting up drive C:](#setting-up-drive-c)
- [Copying files from and to your computer (USB)](#copying-files-from-and-to-your-computer-usb)
- [Date and time](#date-and-time)
- [Status LED](#status-led)
- [Switching off](#switching-off)

## Loading the firmware

The firmware is one `.uf2` file: `rp2at-uart-<version>.uf2` from the release page, or `build/rp2atu.uf2` if you built
it yourself ([building.md](building.md)).

> **First check the status LED.** If it shows steady blue, wait until it is dark. Loading a firmware is like a power cut
> for drives C: and B:.

1. Unplug the Zero's USB-C cable.
2. Hold down the **BOOT** button on the Zero and plug the cable in. Then let go of the button.
   (Or, with the cable plugged in: hold BOOT, press and release RESET, then release BOOT.)
3. A new drive called **RPI-RP2** appears on your computer.
4. Copy the `.uf2` file onto this drive. The Zero restarts by itself with the new firmware.

Your BIOS settings and the files on drive B: stay as they are when you load a new firmware. Drive C: is in its own
chip and is not touched either.

With picotool you can do the same in one command while an RP2AT-UART firmware runs:
`picotool load -x -f rp2at-uart-<version>.uf2`.

## The start

When the Zero starts, the terminal shows:

1. The BIOS line `RP2AT-UART BIOS <version>` and, in the last row, **Press DEL or F2 for Setup** for 2 seconds.
2. The box **RP2AT-UART System Configuration** with the hardware the BIOS found:

| Row | Example | Meaning |
|---|---|---|
| Processor | `80286` | |
| Base Memory / Ext. Memory | `640 KB` / `6144 KB` | Memory in the PSRAM |
| Display | `CGA (text only)` | |
| Floppy A: | `720 KB (flash)` | The boot floppy |
| Floppy B: | `720 KB (flash)` | Your own floppy (see [drive B:](#drive-b-your-own-floppy)) |
| Hard Disk C: | `15.75 MB`, `15.75 MB (empty)`, `none (no NOR)`, `Off`, `not supported` | See [drive C:](#setting-up-drive-c) |
| Boot Order | `C:, A:` / `C:, A: (no C:)` | From the BIOS setup; "(no C:)" = there is no drive C:, so it starts from A: |
| QSPI Speed | `Normal`, `Safe (auto)` | See [hardware.md](hardware.md#short-wires-and-the-safe-speed) |
| PSRAM Clock | `31.50 MHz` | |
| NOR Flash | `W25Q128 16 MB QPI`, `not found` | The flash chip for C: |
| RTC | `DS3231`, `DS3231 invalid`, `None` | The clock module (see [date and time](#date-and-time)) |

3. `Booting from C:` or `Booting from A:`, then DOS.

On the first start with a new NOR flash chip the box also shows the note `NOR: QE bit set (one-time)`. This is
normal: the firmware switched on the chip's quad mode once.

![The box "System Configuration" during the start](images/post.png)

The box shows the current settings. In this screenshot Boot Order is set to `A: only`, the setting used to boot
from the floppy; the default is `C:, A:`.

The emulated PC is an AT with an 80286 processor and a CGA card in text mode (80 x 25 characters). Programs that switch
to a graphics mode do not work; the terminal then shows the note "graphics mode N not supported".

## BIOS setup

Press **Del** or **F2** while "Press DEL or F2 for Setup" is shown. If you miss the moment, press **Ctrl+]** and then
**s**: the emulated PC restarts straight into the setup (German keyboard: Ctrl and +, then s).

![The BIOS setup page](images/setup.png)

Keys on the setup page (they are also shown in its bottom row):

| Key | Effect |
|---|---|
| Up / Down | select an item |
| Left / Right or Space | change the value |
| Enter | run the selected action (the last items) |
| F10 | save and restart |
| Esc | discard the changes and go on booting |

Items:

| Item | Values | Meaning |
|---|---|---|
| Boot Order | `A:, C:` / `C:, A:` / `A: only` | Which drives the BIOS tries to start from, in this order. Default `C:, A:`. A drive that does not start passes on to the next one. |
| Hard Disk C: | `Auto` / `Off` | Auto: use the NOR flash as C: when present. Off: no C:. |
| Speaker LED | `On` / `Off` | There is no loudspeaker. On: PC speaker tones show as a white flash of the status LED. |
| Load Defaults | (action) | Sets every item to its default. F10 saves. |
| Erase C: (whole NOR) | (action) | Only with a NOR flash. Erases all of C: - see [below](#erasing-drive-c). |
| USB: B: to PC | (action) | Shows drive B: to your computer as a USB drive - see [Copying files](#copying-files-from-and-to-your-computer-usb). |
| USB: C: to PC | (action) | The same for drive C: (only when C: is set up). |

The settings are stored in the Zero's flash and survive power off and loading a new firmware.

## Drive A: the boot floppy

Drive A: is a 720 KB floppy that is built into the firmware. It is **read-only**. It holds:

| Folder | Contents |
|---|---|
| `A:\` | FreeDOS 1.4 (`KERNEL.SYS`, `COMMAND.COM`), `FDCONFIG.SYS`, `AUTOEXEC.BAT`, `GWBASIC.BAT`, `README.TXT` |
| `A:\BIN` | FORMAT, SYS, FDISK, EDIT, MEM, CHKDSK |
| `A:\BASIC` | GW-BASIC and the BASIC programs HELLO and KLOTZ |
| `A:\LICENSE` | the licence texts and where the sources are |

`TYPE README.TXT` or `EDIT README.TXT` shows more (Alt+F, then X leaves EDIT).

![DOS prompt with DIR of A:](images/dir-a.png)

**GW-BASIC:**

```
GWBASIC          starts BASIC (in A:\BASIC)
LOAD "HELLO"     a small first example, then RUN
LOAD "KLOTZ"     the game KLOTZ, then RUN
LIST             shows the program
SYSTEM           back to DOS
```

![GW-BASIC running HELLO](images/gwbasic.png)

**KLOTZ** (German for "block") is a falling-blocks game. Keys: Left/Right move, Up turns, Down falls faster, Space drops
the block, P pauses, Esc or Q ends the game.

![KLOTZ during a game](images/klotz.png)

Your own programs cannot be saved on A:. Save them on drive B:, for example `SAVE "B:MYPROG"`.

## Drive B: your own floppy

Drive B: is a writable 720 KB floppy in the Zero's flash. Use it for your own files and programs. It keeps its files
when you switch off and when you load a new firmware. You cannot start DOS from B:.

The very first start prepares drive B: (about 7 seconds; the last row shows "Preparing drive B: (first start) ...").
Keys you press meanwhile are lost. `FORMAT B:` works as on a real floppy.

## Setting up drive C:

With a NOR flash chip (see [hardware.md](hardware.md#option-b-hard-disk-c)) the emulated PC has a hard disk C: of
3.75 MB, 7.88 MB or 15.75 MB. A new chip shows as `15.75 MB (empty)` (for a 16 MB chip) and the emulated PC starts from
A:. Set it up
once like this:

1. At the `A:\>` prompt type `FDISK 1 /PRI:MAX /ACTIVATE:1` and press Enter. This creates one partition over the whole
   disk.
2. Restart with **Ctrl+]** then **b**. (DOS sees the new partition only after a restart.)
3. Type `FORMAT C: /S /V:RP2ATU` and answer `YES`.
4. Copy files to C:, for example `COPY A:\BASIC\*.* C:\`.
5. Create a start file: `ECHO @ECHO OFF>C:\AUTOEXEC.BAT` (without one, DOS asks for date and time at every start).
6. Wait until the status LED is dark, then press **Ctrl+]** and **b**. The emulated PC now starts from C:.

**A used chip** (one that held other data) may show strange contents. Erase it first, see below.

### Erasing drive C:

In the BIOS setup choose **Erase C: (whole NOR)** and press Enter. Answer the question "All data on C: will be lost.
Erase? (Y/N)" with **Y**. The setup shows "Erasing C: NN% - please wait" (about a minute for 16 MB). **Do not switch
off meanwhile.** Then press **F10** to restart. If the erase was interrupted, the box shows `erase interrupted`: repeat
the erase.

### After a power cut

Each piece of C: is written safely: after a power cut it holds either the old or the new data. A longer write that was
cut in the middle can still leave DOS's file tables out of step. If DOS reports errors after a power cut, run
`A:\BIN\CHKDSK C: /F`.

## Copying files from and to your computer (USB)

The Zero's USB-C port can show drive B: or C: to your computer as a USB drive. This works only from the BIOS setup, one
drive at a time. (In the setup's texts, "PC" means your computer.)

1. Open the BIOS setup (Del or F2 at the start, or Ctrl+] then s).
2. Select **USB: B: to PC** (or **USB: C: to PC**) and press Enter. If you changed a setting before, the setup asks you
   to press F10 first ("Press F10 to save the changes first").
3. The Zero's USB-C cable must go to your computer. The page shows "B: is connected to the PC". The Zero reconnects
   to your computer with its new drive; its own USB serial port disappears for 1-2 seconds. (The terminal on the CH340
   adapter is not affected.)
4. Windows shows a removable drive. Copy, rename or delete files. Long file names appear in DOS as short 8.3 names
   (for example `LONGFI~1.TXT`).
5. **Eject** the drive in Windows Explorer (right-click -> Eject). RP2AT-UART then saves the drive ("Saving B: n
   blocks left") and the emulated PC restarts.

Notes:

- Never let Windows "initialise" or "format" the drive when it offers to.
- Windows may add a folder "System Volume Information". You can ignore it or delete it in DOS.
- **Esc** on the setup page ends the hand-over, too. If Windows has not ejected the drive, the setup page asks "The
  PC has not ejected B:. Disconnect anyway? (Y/N)".
- Every hand-over ends with a restart of the emulated PC.
- Writing to C: over old data is slow (about 20 KB/s); writing into free space is much faster. To copy a whole new C:
  image, first [erase C:](#erasing-drive-c).

## Date and time

Without a clock module the emulated PC starts with the date 1990-01-01 each time. With a DS3231 module (see
[hardware.md](hardware.md#option-a-real-time-clock)) it keeps date and time:

1. Set them once in DOS with `DATE` and `TIME`. The firmware writes them into the clock module.
2. The box row **RTC** shows `DS3231` when the time is valid.

`DS3231 invalid` with the note "RTC: time invalid - set it with DATE and TIME" means the clock lost the time (for
example because its battery is empty): set the time again. A rechargeable LIR2032 cell is not charged at 3.3 V - use a
CR2032 cell and remove the charging part on the module (see the module check list in
[hardware.md](hardware.md#option-a-real-time-clock)).

## Status LED

The RGB LED on the Zero shows what the emulated PC is doing:

| LED | Meaning |
|---|---|
| yellow | the firmware starts |
| dark | running, nothing to report - **safe to switch off** |
| blue flash | a drive is read or written |
| **blue, steady** | data for C: or B: is not saved yet - **do not unplug or load a firmware now** |
| white flash | a PC speaker tone (with the setting Speaker LED = On) |
| orange, 3 blinks, pause, again | the PSRAM and NOR bus runs at the safe speed (see [hardware.md](hardware.md#short-wires-and-the-safe-speed)) |
| red, 1 blink, pause, again | the PSRAM does not work |
| red, 4 blinks, pause, again | another start-up error |

The hardware check firmware has its own LED codes (see
[troubleshooting.md](troubleshooting.md#hardware-check-firmware)).

## Switching off

Leave the programs and go back to the DOS prompt. Wait until the status LED is dark. Then unplug the Zero.

The emulated PC keeps changes to C: and B: in its memory for a short while and saves them in the background. Ctrl+] b
and F10 in the setup save everything first (the last row shows "Saving C: ...").
