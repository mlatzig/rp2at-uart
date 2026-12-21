RP2AT-UART boot floppy
======================
Firmware version 1.0.0

This floppy (drive A:, 720 KB, read-only) starts FreeDOS 1.4 and holds
GW-BASIC and a few tools. The PC is an emulated AT (80286, text mode).

Directories
  A:\          KERNEL.SYS, COMMAND.COM, FDCONFIG.SYS, AUTOEXEC.BAT,
               GWBASIC.BAT (starts BASIC in A:\BASIC), this file
  A:\BIN       FORMAT, SYS, FDISK, EDIT, MEM, CHKDSK (FreeDOS 1.4)
  A:\BASIC     GWBASIC.EXE and the BASIC programs (*.BAS)
  A:\LICENSE   licence texts and where the programs' sources are

GW-BASIC
  GWBASIC            start BASIC (in A:\BASIC)
  LOAD "KLOTZ"       load the game KLOTZ (falling blocks), then RUN
  LOAD "HELLO"       a small first example, then RUN
  LIST               show the program
  FILES              list the files of the current directory
  SYSTEM             back to DOS
  Keys in KLOTZ: Left/Right move, Up rotates, Down drops faster,
  Space drops the block, P pauses, Esc or Q ends the game.

Notes on this GW-BASIC
  INKEY$ does not return the cursor keys, Ins, Del, Home and End.
  Catch the arrows with key trapping, as KLOTZ does:
    ON KEY(11) GOSUB 100: KEY(11) ON   (11 Up, 12 Left, 13 Right,
                                        14 Down)
  PgUp/PgDn arrive in INKEY$ as CHR$(0)+"I" / CHR$(0)+"Q".
  TIMER and RANDOMIZE TIMER work.
  A: is read-only: SAVE gives "Disk write protected". Save your own
  programs on drive B:, e.g. SAVE "B:MYPROG". After a failed SAVE,
  SYSTEM may ask "Abort, Retry, Ignore, Fail?" - answer A or F.

DOS
  DIR, CD, TYPE      as usual; MEM shows the memory
  EDIT README.TXT    view a text file (Alt+F, X leaves EDIT)
  CHKDSK A:          check the floppy

The floppy is write-protected: programs cannot be saved on A:
(writing back unchanged data is accepted, so DOS and BASIC can read
from it without errors). Drive B: is a 720 KB disk in the board's
flash that keeps your files; use it for your own programs.

Licences
  FreeDOS programs: GNU General Public License, version 2
    (LICENSE\COPYING). GW-BASIC: MIT licence (LICENSE\GWBASIC.TXT).
  RP2AT-UART's own files (AUTOEXEC.BAT, GWBASIC.BAT, this file,
  HELLO.BAS, KLOTZ.BAS): MIT licence (LICENSE\RP2ATU.TXT).
  LICENSE\SOURCES.TXT tells where the programs and their sources come
  from.
