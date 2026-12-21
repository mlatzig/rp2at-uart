# Troubleshooting

Contents:

- [The terminal stays empty](#the-terminal-stays-empty)
- [The status LED blinks red](#the-status-led-blinks-red)
- [The status LED blinks orange](#the-status-led-blinks-orange)
- [Drive C: is missing or "not supported"](#drive-c-is-missing-or-not-supported)
- [The clock shows "DS3231 invalid"](#the-clock-shows-ds3231-invalid)
- [DOS reports errors on C: or B:](#dos-reports-errors-on-c-or-b)
- [Keys get lost](#keys-get-lost)
- [Doubled lines in PuTTY's scrollback](#doubled-lines-in-puttys-scrollback)
- [WATCHDOG RESET](#watchdog-reset)
- [Hardware check firmware](#hardware-check-firmware)
- [The diagnostic console (USB)](#the-diagnostic-console-usb)
- [Reporting a problem](#reporting-a-problem)

## The terminal stays empty

- **Speed:** the terminal must use **921 600 baud**, 8 data bits, no parity, 1 stop bit, flow control **None**.
- **Port:** use the COM port of the CH340 adapter, not the Zero's own USB port.
- **Wires:** the adapter's TXD goes to GP13, its RXD to GP12. If they are swapped, nothing arrives. GND must be
  connected.
- **Adapter level:** the adapter must be set to 3.3 V.
- **Opened later:** if you opened the terminal after the start, press a key or Ctrl+] then r - the screen is redrawn.
- **Status LED:** if it blinks red, see below.
- **Power order:** power the Zero first, then plug in the USB-serial adapter. If the Zero does not start, unplug both
  and try again in this order.
- **Garbled frame characters:** set the terminal to UTF-8 and use the font Consolas, see [terminal.md](terminal.md).
- **Window size:** set the terminal window to 80 x 25 characters.

## The status LED blinks red

| Blinks | Meaning | What to do |
|---|---|---|
| 1 | The PSRAM does not work, even at the safe speed. | Check the wiring of step 1 in [hardware.md](hardware.md#step-1-the-minimal-set-up): every wire, the pull-ups, 3V3 and GND, the 100 nF capacitor. Use short wires. |
| 4 | Another start-up error. | Load the firmware again. If it stays, [report it](#reporting-a-problem). |

The NOR flash is optional: without it the emulated PC runs with drives A: and B: (no red code).

## The status LED blinks orange

3 blinks, a pause, again: the PSRAM (or the NOR flash) failed its check at full speed, and both run at the safe
speed. The emulated PC works normally.
The box "System Configuration" shows `QSPI Speed : Safe (auto)`. Shorter wires may help; see
[hardware.md](hardware.md#short-wires-and-the-safe-speed).

## Drive C: is missing or "not supported"

The box row **Hard Disk C:** tells why:

| Box shows | Meaning |
|---|---|
| `none (no NOR)` and NOR Flash `not found` | No NOR flash answers. Check the wiring of option B in hardware.md, especially CS2 on GP7. |
| `not supported`, note `NOR: not supported (xx xx xx)` | The chip is not a supported type. Supported: chips up to 16 MB, such as W25Q32, W25Q64, W25Q128. |
| `not supported`, note `NOR: read check failed (C: off)` | The chip answers, but reading it is not reliable. Check the wiring; use shorter wires. |
| `not supported`, note `NOR: init failed (C: off)` | The chip answers, but could not be set up. Check the wiring and the pull-ups (SIO2, SIO3, CS2). |
| note `NOR: QE bit set (one-time)` | Normal on the first start with a new chip. |
| note `NOR: QE bit missing (not written)` | The chip's quad mode is off and the firmware does not switch it on for this maker; C: runs slower. |
| `15.75 MB (empty)` | The chip is empty: [set up C:](using.md#setting-up-drive-c). |
| `Off` | The BIOS setup has Hard Disk C: = Off. |
| `incompatible format`, `erase interrupted`, `incomplete upload` | Erase C: in the BIOS setup ([how](using.md#erasing-drive-c)). |
| `Auto (restart)` | C: was just erased in the setup; it is attached after the restart. |

## The clock shows "DS3231 invalid"

The module answers, but its time is not valid: the battery is empty or missing, or the time was never set. Set the
time with `DATE` and `TIME` in DOS. If it is lost again after every power off, check the battery: a LIR2032 is not
charged at 3.3 V; use a CR2032 and remove the charging part (see [hardware.md](hardware.md#option-a-real-time-clock)).

`None` means: no module found. The module must be connected before the Zero is powered.

## DOS reports errors on C: or B:

After a power cut, a firmware load or a watchdog reset while the LED was blue, the last changes may be missing. Run
`A:\BIN\CHKDSK C: /F` (or `B:` for drive B:). To avoid it: unplug only when the status LED is dark.

## Keys get lost

- **Pasting:** about 1 KB per paste works. Paste larger texts in parts.
- **First start:** while drive B: is prepared (about 7 seconds), keys are lost.

## Doubled lines in PuTTY's scrollback

When you scroll back in PuTTY, some lines may appear twice. The firmware redraws the screen instead of scrolling it;
PuTTY keeps both copies. This does not affect the emulated PC.

## WATCHDOG RESET

If the firmware stops working, it restarts itself after a few seconds. Then the last row of the terminal shows
**WATCHDOG RESET - core 0: ..., core 1: ..., USB irqs N** for 3 seconds. This should never happen: please
[report it](#reporting-a-problem) with that line. A watchdog reset is like a power cut for C: and B:.

## Hardware check firmware

The hardware check (`rp2at-uart-<version>-hwcheck.uf2` in a release, `build/bench.uf2` when you build it yourself)
tests the PSRAM, the NOR flash and the LED without DOS.

1. Load it like the normal firmware ([using.md](using.md#loading-the-firmware)).
2. Open the **Zero's own USB serial port** in a terminal (on Windows, a new COM port appears in the Device Manager; the
   speed does not matter).
3. Type a command and press Enter. Every answer ends with a line `ok: ...` or `FAIL: ...`.

The commands below only read and are safe with your drive C: on the NOR flash. Commands with the word `yes` (for example
`n wtest yes ...`) write to the NOR flash and **destroy data on drive C:** - use them only on an empty or expendable
NOR flash.

| Command | Test |
|---|---|
| `h` | list of all commands |
| `i` | system clock, board, flash size |
| `p selftest` | short PSRAM test |
| `p test` | PSRAM test over all 8 MB |
| `n id` | NOR flash type and size (W25Q32, W25Q64 or W25Q128); without a NOR flash: "no NOR flash (optional)" |
| `led test` | shows each LED colour for half a second |

At the start the LED blinks red once if the PSRAM check fails, twice if a NOR flash answers but is not a supported
type (`n id` then shows its ID and "not supported") or does not work. Without a NOR flash the check only reports
"no NOR flash (optional)". To go back, load the normal firmware.

## The diagnostic console (USB)

The normal firmware also writes messages to the **Zero's own USB serial port** (any speed). Open it in a second terminal
window. After Ctrl+] b in the main terminal you see, among others, the line `RP2ATU: last watchdog reset - ...` if
there was one.

## Reporting a problem

See [Reporting problems](../README.md#reporting-problems) in the README.
