# DOS test programs

## PCTEST.COM

`pctest.S` is the self-checking DOS test program of the RP2AT-UART test floppy, written for the text AT of this
project - an AT with a 286, CGA text card, one floppy, no serial ports (no COM, EGA or VGA groups, no options `/STEP`
and `/LIST`). It checks the emulated
hardware and BIOS from inside DOS, in the order of an AT POST.

Build: part of the host build (preset `host`, target `pctest`): GNU as of the host GCC (`as --32 -I
test/dos`, `.code16`, `.arch i8086`), linked at 100h, `objcopy -O binary` -> `build-host/pctest/PCTEST.COM`. It goes onto the
test floppy `build-host/testdisk.img` (`tools/mktestdisk.py`, see below).

```
PCTEST [/G:<group>] [/E9] [/EXPECTFAIL] [/C]
```

- `/G:` runs only this group (`CPU`, `BDA`, `PIT`, `PIC`, `KBD`, `CMOS`, `A20`, `BIOS`, `I15`).
- `/E9`: every output line goes to port E9h as well, and at the very end `[exit <n>]` (n = the number of FAILs,
  decimal, at most 255) is written to E9h only. In the host runner (`rp2atu_host --headless`) port E9h is the test
  channel and `[exit <n>]` ends the run with exit code n.
- `/EXPECTFAIL`: the result of BDA.3 is inverted (the header line says so), so a correct machine shows exactly one
  FAIL - the counter-check of the ctest `testdisk_wrong`.
- `/C`: the machine booted from a hard disk C: (no floppy needed): BDA.2 does not check the floppy bit, BIOS.3 and
  BIOS.4 use drive 80h.
- The CPU is always expected to be a 286.
- Arguments are case-insensitive. A bad argument or an unknown group is one `FAIL ARGS ...` line (the rest of the
  command line is still read, so a later `/E9` counts).

Output (through INT 21h AH=40h, so `PCTEST > file` works), one line per check:

```
PCTEST - RP2AT-UART (AT, CGA text), CPU <detected>, group <all|name>[, /EXPECTFAIL: BDA.3 inverted][, /C: boot disk C:]
PASS <id> <text>
FAIL <id> <text>: want <expected> got <actual>
PCTEST DONE FAIL=<n>
[exit <n>]                   (/E9 only, port E9h only)
```

The exit code (ERRORLEVEL) is the number of FAILs (at most 255). Hex values end with `h`.

Rules for the program: only 8086 instructions (`.arch i8086`); no 0Fh opcode for a detection (8088:
`POP CS`); time limits only against the PIT (or the RTC), generous, never against loop counts. A wait ends at its
PIT time limit; the only other exit is the hang guard "PIT stalled" (10 000 polls in a row without any change of the
count - impossible for a running PIT at any CPU speed), so a broken device cannot hang the program and a fast CPU
cannot cut a wait short. Time base: PIT channel 2 in mode 0 with count 0 (gate on, speaker data off) counts down by
one per clock (1.193182 MHz) on every 8253/8254 (unlike mode 3, which counts by two on real chips). Channel 0 (the
BIOS timer, mode 3) serves as reference while channel 2 itself is tested; its clock counts are exact in the emulator
and twice the time on real chips - all limits allow for that. At the end channel 2 is left in mode 3 with the BIOS
beep count 0533h and port 61h bits 0/1 are restored. Every group is one routine (`grp_<name>`, entry in the `groups`
table) that restores what it changes (vectors, IMRs, RTC registers A/B, CMOS byte 3Fh, the 8042 command byte and
output port, port 92h, the A20 state, the 1 KB at 100000h, 40:67h and CMOS 0Fh; port 70h is write-only and is left on
register D with NMI enabled, as after the POST). The 8042 is only polled (64h bit 1 before every write, bit 0 for
every read, each within 100 ms) with IRQ 1 masked, and its output buffer is read empty before every command, so
INT 09h never sees the replies. Buffers (I15.2, BIOS.4) lie behind the program in the 64 KB of the .COM segment.

Everything (code, texts, variables) lives in `.text`: only `.text` is copied into the .COM file, and the build stops
if the object has data in any other section (`cmake/pctest_sections.cmake`).

### Checks (54 rows)

There is no KBD.1 (the id of an XT check).

| Id | Check | Expected |
|---|---|---|
| CPU.1 | flag bits 12-15 after `POPF` of 0000h and of F000h (high byte: first, low byte: second result) | 0000h (286 real mode: stuck at 0; 8088/V20: F0F0h) |
| CPU.2 | `PUSH SP`: SP before minus the pushed value | 0 (8088/V20: 2) |
| CPU.3 | `AAD 16` (`D5 10`) on AX = 0102h, AL | 12h (the operand is the base; V20: 0Ch) |
| CPU.4 | the CPU type from CPU.1 (286) and CPU.3 (V20) | 286 |
| BDA.1 | INT 11h = equipment word 40:10h | equal |
| BDA.2 | equipment word AND 0E33h: floppy present, no FPU, video bits 10 (CGA 80x25 colour), no serial ports (/C: AND 0E32h) | 0021h (/C: 0020h) |
| BDA.3 | memory size 40:13h | 640 |
| BDA.4 | INT 12h | 640 |
| BDA.5-7 | segment of the vectors 08h, 09h, 13h | F000h, or DOS: 0060h up to below the PSP of PCTEST (FreeDOS hooks 08h/09h, MS-DOS 13h) |
| BDA.8 | segment of the vector 1Ah (no DOS hooks it) | F000h |
| PIT.1 | channel 0 counts down: two latched reads, earlier minus later (mod 65536) | 1..7FFFh |
| PIT.2 | a latched count holds: latch, wait 2 ms (time base), read, latch again | difference 1000..7FFFh |
| PIT.3 | channel 2 OUT (61h bit 5) after a mode 0 control word, gate off | 0 |
| PIT.4 | channel 2 with the gate off (61h bit 0 = 0) keeps the count 500 for 2400 channel-0 clocks (2 ms; >= 1 ms on real chips) | 500 |
| PIT.5 | gate on: OUT goes high (count 500) within 12 000 channel-0 clocks (10 ms) | 1 |
| PIT.6 | channel 2 mode 3, count 1193 (1 ms period): changes of OUT within 12 000 channel-0 clocks (emulator: 20) | 6..40 |
| PIT.7 | channel 2 mode 2, count 1193: highest latched count over 6000 channel-0 clocks (mode 0 would run on into FFFFh) | 1..1193 |
| PIT.8 | the same: reloads seen (the count goes up) | at least 2 |
| PIC.1/2 | master IMR (21h): write A5h and 5Ah, read back; then the original value restored | A55Ah / original |
| PIC.3 | own INT 08h handler (chains to the old one): IRQ 0 within 100 ms after `STI` | at least 1 |
| PIC.4 | IRQ 0 repeats, i.e. the EOI works: 3 IRQs within 300 ms | 3 |
| PIC.5 | ISR bit 0 in the handler before the old handler (1) and after its EOI (0) | 10h |
| PIC.6/7 | slave IMR (A1h) as PIC.1/2 | A55Ah / original |
| PIC.8 | RTC periodic interrupt (register A rate 6 = 1024 Hz, register B PIE) arrives as INT 70h (IRQ 8, slave and cascade IRQ 2 unmasked), 2 within 100 ms; RTC registers A/B, both IMRs and the vector restored | 2 |
| PIC.9 | register C read in the INT 70h handler shows PF (bit 6) | 40h |
| KBD.2 | 8042 self-test AAh | 0055h |
| KBD.3 | command byte read (20h), written back (60h) unchanged, read again (after the self-test, which a real 8042 may reset; then AEh if the keyboard interface was on) | the first value |
| KBD.4 | keyboard command EEh (echo) | 00EEh |
| KBD.5/6 | keyboard command F2h (identify): acknowledge, then the two ID bytes of an MF2 keyboard; with translation on (command byte bit 6, read in KBD.3) the 8042 passes the 83h through its set 2 -> set 1 table as 41h, as on a real AT | 00FAh / AB41h (translated), AB83h (not) |
| CMOS.1/2 | CMOS byte 3Fh (unused by the BIOS): write A5h and 5Ah, read back; then the original value restored | A55Ah / original |
| CMOS.3 | sum of 10h-2Dh | the checksum 2Eh (high)/2Fh (low) |
| CMOS.4 | extended memory 17h/18h (KB) | INT 15h AH=88h |
| CMOS.5 | RTC second (register 0, read only while register A shows no update in progress - UIP, bit 7 = 0) changes; time in ms on the PIT time base | within 1100 ms |
| A20.1 | 8042 output port bit 1 = 0 (D1h) and port 92h bit 1 = 0: a word written to FFFF:0510h appears at 0000:0500h (both words restored). Interrupts are off from this switch until A20 is back (A20.7) | mirrored |
| A20.2/3 | 8042 output port bit 1 = 1, then 0 again | separate / mirrored |
| A20.4/5 | port 92h bit 1 = 1, then 0 again (bit 0, the fast reset, never set) | separate / mirrored |
| A20.6 | 8042 output port (D0h) and port 92h (without bit 0) after the restore | as at the start |
| A20.7 | A20 state after the restore | as at the start |
| BIOS.1 | INT 10h AH=0Fh: video mode (AL) | 03h |
| BIOS.2 | INT 10h AH=02h cursor to row 5, column 10 on the active page, AH=03h read back; the old position restored | 050Ah |
| BIOS.3 | INT 13h AH=08h drive 0 (/C: 80h): sectors per track (CL bits 0-5; 0 if CF = 1) | 8..36 (/C: 1..63) |
| BIOS.4 | INT 13h AH=02h drive 0 (/C: 80h, the MBR), cylinder 0, head 0, sector 1 (3 tries with a reset in between) into a buffer that does not cross a 64 KB boundary: word at 510 | AA55h |
| BIOS.5 | INT 16h AH=01h: keyboard buffer empty at the start | empty |
| BIOS.6 | INT 16h AH=05h stores 1E61h ('a'), AH=01h sees it, AH=00h reads it | 1E61h |
| BIOS.7 | INT 1Ah AH=00h twice, around a wait of up to 200 ms for 40:6Ch to change; a midnight flag returned in AL (the call clears it) is written back to 40:70h for DOS | 1..100 |
| BIOS.8/9 | INT 1Ah AH=02h (the CMOS clock; up to 3 tries while CF = 1): CH/CL and DH valid BCD | hours <= 23h, minutes and seconds <= 59h |
| I15.1 | INT 15h AH=88h (with an XMS driver such as HIMEM.SYS: 0, the driver hooks it - the test floppy loads none) | 6144 (the 6 MB of the host runner, `MACHINE_AT_EXT_DEFAULT`) |
| I15.2 | AH=87h moves 1 KB (pattern) to 100000h and back into a cleared buffer, compared; the 1 KB at 100000h is saved before and restored after | 1024 equal bytes |
| I15.3 | AH=86h with CX:DX = 50 000 us, started just after a tick edge of 40:6Ch; after the return the next edge is awaited: duration = k x 65536 PIT clocks - time from the return to that edge (time base) | 40..200 ms |
| I15.4 | AH=C0h (CF = 0, AH = 0): model byte at ES:BX+2 | FCh |
| I15.5 | AH=89h with our GDT (18h/20h data and 30h code = our segment, 28h = SS, IDT limit 0, BX = 2028h); in the protected mode CS is stored | 0030h |
| I15.6 | back to real mode: CMOS 0Fh = 05h and 40:67h = the resume address set before, then 8042 command FEh (CPU reset); if no reset comes within 100 ms, a line `FAIL I15.6 no CPU reset by 8042 FEh ...` is written straight into the bottom text line (GDT entry 40h, B800h) and INT 3 with the IDT limit 0 shuts the CPU down (#GP, #DF, shutdown) - the same resume, but FAIL, and the text line is restored. If the shutdown does not reset the CPU either, the PC hangs with that line on the screen (the ctest then times out). After the resume: SS:SP, both 8259s (re-initialised to 08h/70h - AH=89h re-based them -, masks as before), 40:67h, CMOS 0Fh, 8042 output port (A20) and port 92h restored | reset by 8042 FEh |
| I15.7 | CMOS 0Fh read right after the resume - behaviour of our BIOS (IBM-class BIOSes clear it as well), not a documented requirement | 00h |
| I15.8 | IRQ 0 runs again: 40:6Ch changes within 200 ms | 1..100 |
| I15.9 | the real-mode IVT (0000:0000-03FFh) copied before AH=89h, compared word by word after the resume (`REPE CMPSW`; got = equal words from the start) | 512 |

Text AT specifics: BDA.2 wants 0021h (CGA 80x25 colour in the video bits, no serial ports); the header says
"RP2AT-UART (AT, CGA text)". No other check depends on the video card or the serial ports (BIOS.1 only reads the video mode: 03h; CMOS.x
use byte 3Fh, the checksum and 17h/18h, no equipment byte). I15.1 still wants 6144 KB (6 MB extended).

## CPUBENCH.COM

`cpubench.S` is a small CPU speed benchmark. `CPUBENCH [/E9]` waits for an edge of the BIOS tick counter (40:6Ch),
then runs a fixed loop until 91 ticks (about 5 s) have passed - per pass `MOV`/`ADD`/`XOR` on registers, a read and a
write in a 4 KB buffer behind the program, one `LOOP`; the tick is checked every 256 passes - and prints

```
CPUBENCH <n> loops/s
```

(n = passes / 5, decimal, 32-bit counter) through INT 21h AH=40h and, with `/E9`, to port E9h as well. No `[exit]`
line (PCTEST ends the run after it). Only 8086 instructions, everything in `.text`; assembled like PCTEST.COM (target
`cpubench`, `build-host/cpubench/CPUBENCH.COM`). On the test floppy AUTOEXEC.BAT runs `CPUBENCH /E9` before PCTEST;
the ctests only require the line (`CPUBENCH `), not a value.

## RTCSHOW.COM

`rtcshow.S` (U6a task 2) shows what DOS and the BIOS think the date and time are. Target `rtcshow`,
`build-host/rtcshow/RTCSHOW.COM`.

```
RTCSHOW [/E9] [/X]
```

- One line: DOS (INT 21h AH=2Ah date, AH=2Ch time) and BIOS (INT 1Ah AH=04h date, AH=02h time = the CMOS clock):
  `RTCSHOW DOS 2026-11-20 14:03:07 BIOS 2026-11-20 14:03:07`, or `... BIOS error` if INT 1Ah returned CF = 1.
- Output through INT 21h AH=40h (handle 1); with `/E9` to port E9h as well (there first).
- `/X`: at the end `[exit N]` on port E9h only (N = ERRORLEVEL), which ends the host runner.
- Only 8086 instructions, everything in `.text`.

Used by the ctests `rtc_*` (floppies `rtc.img`: AUTOEXEC `RTCSHOW /E9`, `rtc_x.img`: `RTCSHOW /E9 /X`). The tests type
`date 12-24-2030`, `time 08:15:00`, `rtcshow /e9` at `A:\>` with `--keys-at` - FreeCOM takes date (MM-DD-YYYY) and time
as arguments without asking.

## KEYTEST.COM

`keytest.S` (phase T task 2) shows what the BIOS hands to a program for every key. Target `keytest`,
`build-host/keytest/KEYTEST.COM`.

```
KEYTEST [/E9] [/Q] [/X]
```

- One line per key: `KEY <AX of INT 16h AH=10h> <AX of AH=12h> <char>`, e.g. `KEY 48E0 0022 .` = Shift+Up (scan code 48h,
  character E0h for the gray keys; status AL = 40:17h: 01 right Shift, 02 left Shift, 04 Ctrl, 08 Alt, 20 Num Lock,
  80 Insert; AH = left Ctrl 01, left Alt 02, ...). The status is read right after the key, so it is the state at the
  moment the key was fetched. The character is `.` unless AL is 20h-7Eh.
- Esc twice in a row ends the program. `/E9`: every line to port E9h as well. `/Q`: no screen output (only E9h with
  `/E9`; fast enough that a burst of autorepeated keys is read while the terminal's Shift is still down). `/X`: at the end
  `[exit 0]` on port E9h only (ends the host runner).
- Only 8086 instructions, everything in `.text`.

Used by the ctests `keys_xterm_nav`, `keys_xterm_fn`, `keys_putty`, `keys_xterm_repeat`, `keys_xterm_combo` (floppy
`keytest.img`: AUTOEXEC `KEYTEST /E9 /Q /X`; keys typed with `--keys-at` every 250 ms guest time, the whole output compared
against the IBM table). By hand: `rp2atu_host --floppy build-host/keytest.img --realtime` in a terminal.

## Test floppy (`tools/mktestdisk.py`)

`py tools/mktestdisk.py <x86BOOT.img> <out.img> [--kb 720|1440] [--fast-kernel] [--config "LINE" ...] [--run "LINE" ...] [--add FILE ...]`
turns the FreeDOS 1.4 boot floppy (not in the repository, GPL; `third_party/freedos/144m/x86BOOT.img` from
`tools/fetch_third_party.py`, other places with the CMake cache variable `RP2ATU_IMAGE_DIR`) into a fresh FAT12 disk (720 KB by default since U5, 1.44 MB with `--kb 1440`) that boots as fast as possible:
only KERNEL.SYS, COMMAND.COM, FDCONFIG.SYS (`FILES=20`, `BUFFERS=10`, then the `--config` lines),
AUTOEXEC.BAT (`@ECHO OFF`, `PATH A:` plus a backslash, then the `--run` lines) and the `--add` files. `--fast-kernel` patches
the kernel's CONFIG block in KERNEL.SYS (found by the signature `CONFIG` + size word; SKIPCONFIGSECONDS = -1 skips the
2 s F5/F8 pause, BootHarddiskSeconds = 0). No SWITCHES line (every one costs ~80 ms); without the patch pass `--config "SWITCHES=/F"` to avoid the 2 s pause; if the block is not found, the tool stops with a message. Missing original:
exit 77. The images are build products only (build directory, never committed).

ctests (host build; without the original the first three are SKIP, 77 - re-run cmake after putting it in place):

| ctest | What | Pass |
|---|---|---|
| `testdisk_boot` | `rp2atu_host --headless --floppy testdisk.img` | exit 0, header, `CPUBENCH `, `PASS CPU.1`, `PASS BDA.2`, `PASS BIOS.1`, `PASS I15.1`, `PASS I15.9`, `PCTEST DONE FAIL=0` + `[exit 0]`, no `FAIL` line |
| `testdisk_wrong` | the same with `testdisk_wrong.img` (`PCTEST /E9 /EXPECTFAIL`) | exit 1, `CPUBENCH `, `FAIL BDA.3`, `PASS I15.9`, `PCTEST DONE FAIL=1` + `[exit 1]` |
| `testdisk_boot_time` | `rp2atu_host --headless --report-boot --floppy boot_time.img` (runs `PCTEST /E9 /G:CPU`) | exit 0; prints `[boot] <ms> ms guest` = guest time from the reset to the first E9h byte (no limit) |
| `mktestdisk_py` | `tools/test_mktestdisk.py` (synthetic boot disk, no external data) | - |

## Boot floppy (`tools/mkbootdisk.py`, U2b)

`py tools/mkbootdisk.py <freedos_144m_dir> <gwbasic_exe> <out.img> [--kb 720|1440] [--files DIR] [--basic DIR]
[--max-used-kb N]` builds the boot floppy of the interactive firmware `rp2atu` (CMake target `bootdisk`, rule
`cmake/bootdisk.cmake` -> `bootdisk.img` in the build directory; sources `third_party/freedos/144m/` x86BOOT.img +
x86DSK01-06.img and `third_party/gwbasic/GWBASICA.EXE` of the release (has `TIMER`), fetched by
`tools/fetch_third_party.py`; size 720 KB). Contents:

- root: `KERNEL.SYS` (CONFIG block patched as `--fast-kernel`), `COMMAND.COM`, `FDCONFIG.SYS` (`FILES=20`, `BUFFERS=10`),
  `AUTOEXEC.BAT` (`@ECHO OFF`, `PATH A:\;A:\BIN`, welcome text), `GWBASIC.BAT` (`CD \BASIC`, `GWBASIC.EXE`, `CD \` -
  so `GWBASIC` at `A:\>` starts BASIC in the directory of the programs and `LOAD "KLOTZ"` finds them), `README.TXT`
- `BIN\`: FORMAT.EXE, SYS.COM, FDISK.EXE, FDISK.INI, MEM.EXE (boot disk), EDIT.EXE (package EDIT 0.9b, runs without
  EDIT.HLP), CHKDSK.EXE (package CHKDSK 0.9.2)
- `BASIC\`: GWBASIC.EXE (= the given binary, i.e. GWBASICA.EXE) and every `test/dos/basic/*.BAS`
- `LICENSE\`: `COPYING` (the GPL-2 text of the FreeDOS packages), `GWBASIC.TXT` (MIT, Microsoft), `SOURCES.TXT`

The own texts live in `test/dos/bootdisk/` (AUTOEXEC.BAT, GWBASIC.BAT, README.TXT, SOURCES.TXT, GWBASIC.TXT) and
`test/dos/basic/` with LF line ends; on the floppy every text file has CR LF. All entries carry one fixed time stamp
(the image only changes with its inputs). The tool prints the file list with sizes and the free space; more than
`--max-used-kb` (default 600) is an error. Missing FreeDOS disks or GW-BASIC binary: exit 77.

EDIT and CHKDSK are not on the boot disk: `tools/fdextract.py` reads them from the install disks'
"File Slicer" archive (file name, zero byte, gzip stream). EDIT.EXE starts in FREEDOS.082 and continues in FREEDOS.083
(the next volume repeats the name and a zero byte, the first part ends before the volume's end mark `00 00 xx`); the gzip
CRC-32 checks the joined stream.

| ctest | What | Pass |
|---|---|---|
| `bootdisk_boot` | `rp2atu_host --headless --floppy bootdisk.img --dump-text-at 6000` | box `Floppy A: : 720 KB (file)`, welcome text, `A:\>` (welcome after ~2.5 s, prompt after ~3.8 s guest time) |
| `bootdisk_gwbasic` | the same with `--keys-at 6000 GWBASIC\r --keys-at 10000 SYSTEM\r` | GW-BASIC header, `Bytes free`, `Ok`, then `SYSTEM` and `A:\>` |
| `klotz_start` | `GWBASIC`, `LOAD "KLOTZ"`, `RUN`, dump at 20 s | frame bytes (`<xHH>`), KLOTZ, NEXT, Score/Rows/Level 0/0/1, key list |
| `klotz_quit` | ... Esc, `PRINT 6*7` | `Thanks for playing KLOTZ. Score: 0`, `Ok`, `42`, function key line |
| `klotz_system` | ... Esc, `SYSTEM` | `A:\>`, no "protected"/"Abort" |
| `klotz_drop` | three Space drops | score not 0, rows 0 (any piece sequence) |
| `klotz_gameover` | 24 unmoved drops, then `n` | `Thanks for playing KLOTZ. Score:` (not 0), `Ok` |
| `hello_bas` | `LOAD "HELLO"`, `RUN`, a name | greeting with the name, hint to KLOTZ |
| `basic_load_system` | `LOAD "KLOTZ"`, `SYSTEM` | `Ok`, `A:\>`, no "Disk write protected" |
| `basic_run_file` | `RUN "HELLO"`, `PRINT TIMER > 5` | greeting, `-1` (TIMER runs) |
| `basic_save_refused` | `SAVE "X"` | `Disk write protected` (A: stays read-only) |
| `mkbootdisk_py` | `tools/test_mkbootdisk.py` (synthetic FreeDOS disks with a stream across two volume files) | - |
