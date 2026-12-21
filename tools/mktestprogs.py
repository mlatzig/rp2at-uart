#!/usr/bin/env python3
"""mktestprogs.py - generates the boot sector test programs of the RP2AT-UART AT machine as C source.
(It imports tools/mkbios.py.)

Usage: py mktestprogs.py <out_c> <out_h>
  <out_c>  testprogs.c: one 512-byte boot sector per program (const uint8_t testprog_<name>[512]) plus the listing
  <out_h>  testprogs.h: declarations and the constants shared with the unit tests
Usage: py mktestprogs.py --image <program> <image>
  writes a 1.44 MB floppy image with one of the programs below as its boot sector (host runner ctests)

The unit tests (test/unit/test_bios_disk.c) pack these sectors into small RAM floppy images and boot the machine
with the real BIOS ROM. Each program is loaded by INT 19h to 0000:7C00h and entered with CS = 0. As in
tools/mkbios.py there is no assembler: every instruction is written as (mnemonic, bytes) and decoded again by a
small disassembler (mkbios.disasm plus the extra instructions below); mnemonic, length and jump targets must match.
Addresses of data labels used as immediates are resolved by building each program twice (instruction lengths never
depend on the values).

Programs (all end in "STI / HLT / JMP back"):
  boot_ok  writes "BOOT OK" (attribute 1Fh) straight into the CGA text buffer at row 12, column 0
  timer    hooks INT 08h (counting handler that chains to the old vector), measures one second with PIT channel 2
           (mode 3, divisor 11932 = 100 Hz, 100 rising edges of OUT2 polled on port 62h bit 5), restores the vector
           and prints "IRQ <count>" through INT 10h AH=0Eh (18 or 19 at 18.2 Hz)
  disk     reads CHS 0/0/2 of the boot drive (DL as passed by the BIOS) to 0000:8000h with INT 13h AH=02h and
           compares it with the pattern byte[i] = PATTERN_FIRST + i * PATTERN_STEP (mod 256); prints "DISK OK",
           "DISK BAD" (mismatch) or "DISK ERR" (INT 13h returned CF = 1)
  key      prints "PRESS A KEY", waits with INT 16h AH=00h and prints "KEY=<ASCII code in hex>h"
  cpuid    the usual CPU detection of DOS programs: PUSH SP pushes the old SP and FLAGS bits 12-15 read as 0
           -> "CPU 286"; otherwise AAD with base 16 (the NEC V20 always uses 10) -> "CPU V20" or "CPU 8086"
  pm_loader (AT only) moves itself to 0000:0600h, switches A20 on through the 8042 (D1h, DFh), reads
           PM_SECTORS sectors from CHS 0/0/2 of the boot drive to 0000:7C00h and jumps there with CS = 0 - the entry
           conditions of pm_roundtrip.S (loaded at 7C00h, real mode, writes above 1 MB). "LOAD ERR" if INT 13h fails.
  e9_exit  writes "hello", CR, LF, "[exit 3]" to the debug port E9h (ctest host_e9_exit: the host runner
           must end with exit code 3)
  kbflags  waits 9 timer ticks (about 0.5 s, so the test channel can still read the System
           Configuration box), then reads the keyboard flags at 40:17h and writes "numlock on" or "numlock off"
           (bit 5), CR, LF, "[exit 0]" to the debug port E9h (ctests setup_*: the setup page and the box)
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkbios  # noqa: E402

ORG = 0x7C00
SECTOR = 512
PATTERN_FIRST = 0x03
PATTERN_STEP = 0x07
PM_SECTORS = 2          # pm_loader: sectors of the payload behind the boot sector (pm_roundtrip.h: 768 bytes)
RELOC = 0x0600          # pm_loader runs from here once it has moved itself
FLOPPY_1440K = 1474560

REG16 = mkbios.REG16
REG8 = mkbios.REG8


def disasm_ext(code, pos, addr):
    """mkbios.disasm plus the instructions the test programs need. Raises ValueError outside that subset."""
    op = code[pos]

    def b(i):
        return code[pos + i]

    def w(i):
        return code[pos + i] | (code[pos + i + 1] << 8)

    def h8(v):
        return "%02Xh" % v

    def h16(v):
        return "%04Xh" % v

    simple = {0xAC: "LODSB", 0xAB: "STOSW", 0x9C: "PUSHF", 0x9D: "POPF"}
    if op in simple:
        return simple[op], 1, None
    if op == 0xF3:
        if b(1) != 0xA5:
            raise ValueError("only REP MOVSW")
        return "REP MOVSW", 2, None
    if 0x40 <= op <= 0x47:
        return "INC " + REG16[op - 0x40], 1, None
    if 0x48 <= op <= 0x4F:
        return "DEC " + REG16[op - 0x48], 1, None
    if op == 0xA1:
        return "MOV AX,[%s]" % h16(w(1)), 3, None
    if op == 0xA3:
        return "MOV [%s],AX" % h16(w(1)), 3, None
    if op == 0xA8:
        return "TEST AL," + h8(b(1)), 2, None
    if op == 0x04:
        return "ADD AL," + h8(b(1)), 2, None
    if op == 0x3C:
        return "CMP AL," + h8(b(1)), 2, None
    if op in (0x08, 0x30, 0x85):
        modrm = b(1)
        if modrm >> 6 != 3:
            raise ValueError("register form only")
        reg, rm = (modrm >> 3) & 7, modrm & 7
        if op == 0x08:
            return "OR %s,%s" % (REG8[rm], REG8[reg]), 2, None
        if op == 0x30:
            return "XOR %s,%s" % (REG8[rm], REG8[reg]), 2, None
        return "TEST %s,%s" % (REG16[rm], REG16[reg]), 2, None
    if op == 0x39:
        modrm = b(1)
        if modrm >> 6 != 3:
            raise ValueError("register form only")
        return "CMP %s,%s" % (REG16[modrm & 7], REG16[(modrm >> 3) & 7]), 2, None
    if op == 0x0D:
        return "OR AX," + h16(w(1)), 3, None
    if op == 0xA9:
        return "TEST AX," + h16(w(1)), 3, None
    if op == 0xD5:
        return "AAD " + h8(b(1)), 2, None
    if op == 0x38:
        if b(1) != 0x04:
            raise ValueError("only CMP [SI],AL")
        return "CMP [SI],AL", 2, None
    if op == 0xF7:
        modrm = b(1)
        if modrm >> 6 != 3 or (modrm >> 3) & 7 != 6:
            raise ValueError("only DIV r16")
        return "DIV " + REG16[modrm & 7], 2, None
    if op == 0xD2:
        modrm = b(1)
        if modrm >> 6 != 3 or (modrm >> 3) & 7 != 5:
            raise ValueError("only SHR r8,CL")
        return "SHR %s,CL" % REG8[modrm & 7], 2, None
    if op == 0x2E:
        if b(1) != 0xFF or b(2) & 0xC7 != 0x06:
            raise ValueError("only CS: FF [disp16]")
        sub = (b(2) >> 3) & 7
        mem = "CS:[%s]" % h16(w(3))
        if sub == 0:
            return "INC WORD " + mem, 5, None
        if sub == 5:
            return "JMP FAR " + mem, 5, None
        raise ValueError("unsupported CS: FF form")
    return mkbios.disasm(code, pos, addr)


class Prog(mkbios.Blob):
    decode = staticmethod(disasm_ext)


def assemble(name, body):
    """body(p, lab) fills Prog p; lab(name) returns a label address (0 in the first pass). Returns (prog, bytes)."""
    labels = {}
    for _ in range(2):
        p = Prog(name, ORG)
        body(p, lambda n: labels.get(n, 0))
        code = p.assemble()
        if labels and labels != p.labels:
            raise ValueError("%s: labels moved between passes" % name)
        labels = dict(p.labels)
    if len(code) > SECTOR - 2:
        raise ValueError("%s: %d bytes, does not fit a boot sector" % (name, len(code)))
    sector = bytearray(SECTOR)
    sector[:len(code)] = code
    sector[510] = 0x55                  # signature (the BIOS does not require it)
    sector[511] = 0xAA
    return p, bytes(sector)


def lo(v):
    return v & 0xFF


def hi(v):
    return (v >> 8) & 0xFF


def halt(p):
    p.label("halt")
    p.ins("STI", 0xFB)
    p.ins("HLT", 0xF4)
    p.jmp8("JMP", "halt")


def print_si(p, tag):
    """Teletype the zero-terminated string at DS:SI (DS = 0) through INT 10h AH=0Eh."""
    p.label(tag + "_next")
    p.ins("LODSB", 0xAC)
    p.ins("OR AL,AL", 0x08, 0xC0)
    p.jmp8("JZ", tag + "_done")
    p.ins("MOV AH,0Eh", 0xB4, 0x0E)
    p.ins("MOV BX,0007h", 0xBB, 0x07, 0x00)
    p.ins("INT 10h", 0xCD, 0x10)
    p.jmp8("JMP", tag + "_next")
    p.label(tag + "_done")


def ds_zero(p):
    p.ins("XOR AX,AX", 0x31, 0xC0)
    p.ins("MOV DS,AX", 0x8E, 0xD8)


def prog_boot_ok(p, lab):
    ds_zero(p)
    p.ins("MOV AX,B800h", 0xB8, 0x00, 0xB8)
    p.ins("MOV ES,AX", 0x8E, 0xC0)
    p.ins("MOV DI,0780h", 0xBF, 0x80, 0x07)        # row 12 * 160
    m = lab("msg")
    p.ins("MOV SI,%04Xh" % m, 0xBE, lo(m), hi(m))
    p.ins("CLD", 0xFC)
    p.ins("MOV AH,1Fh", 0xB4, 0x1F)                 # white on blue
    p.label("next")
    p.ins("LODSB", 0xAC)
    p.ins("OR AL,AL", 0x08, 0xC0)
    p.jmp8("JZ", "done")
    p.ins("STOSW", 0xAB)                            # character + attribute
    p.jmp8("JMP", "next")
    p.label("done")
    halt(p)
    p.label("msg")
    p.data("'BOOT OK',0", b"BOOT OK\x00")


def prog_timer(p, lab):
    count, old, handler, msg = lab("count"), lab("old"), lab("handler"), lab("msg")
    p.ins("CLI", 0xFA)
    ds_zero(p)
    p.ins("MOV AX,[0020h]", 0xA1, 0x20, 0x00)       # save the INT 08h vector
    p.ins("MOV [%04Xh],AX" % old, 0xA3, lo(old), hi(old))
    p.ins("MOV AX,[0022h]", 0xA1, 0x22, 0x00)
    p.ins("MOV [%04Xh],AX" % (old + 2), 0xA3, lo(old + 2), hi(old + 2))
    p.ins("MOV WORD [0020h],%04Xh" % handler, 0xC7, 0x06, 0x20, 0x00, lo(handler), hi(handler))
    p.ins("MOV WORD [0022h],0000h", 0xC7, 0x06, 0x22, 0x00, 0x00, 0x00)
    p.ins("MOV WORD [%04Xh],0000h" % count, 0xC7, 0x06, lo(count), hi(count), 0x00, 0x00)
    p.ins("MOV AL,B6h", 0xB0, 0xB6)                 # PIT channel 2: lo/hi, mode 3, binary
    p.ins("OUT 43h,AL", 0xE6, 0x43)
    p.ins("MOV AL,9Ch", 0xB0, 0x9C)                 # divisor 11932 = 2E9Ch -> 100.0 Hz
    p.ins("OUT 42h,AL", 0xE6, 0x42)
    p.ins("MOV AL,2Eh", 0xB0, 0x2E)
    p.ins("OUT 42h,AL", 0xE6, 0x42)
    p.ins("IN AL,61h", 0xE4, 0x61)
    p.ins("AND AL,FCh", 0x24, 0xFC)                 # speaker data off
    p.ins("OR AL,01h", 0x0C, 0x01)                  # gate 2 on
    p.ins("OUT 61h,AL", 0xE6, 0x61)
    # sync to a rising edge of OUT2 (AT: port 61h bit 5); the timer IRQ is still masked by CLI
    p.label("sync_low")
    p.ins("IN AL,61h", 0xE4, 0x61)
    p.ins("TEST AL,20h", 0xA8, 0x20)
    p.jmp8("JNZ", "sync_low")
    p.label("sync_high")
    p.ins("IN AL,61h", 0xE4, 0x61)
    p.ins("TEST AL,20h", 0xA8, 0x20)
    p.jmp8("JZ", "sync_high")
    p.ins("STI", 0xFB)                              # count from here: 100 periods = 1 s
    p.ins("MOV CX,0064h", 0xB9, 0x64, 0x00)
    p.label("wait_low")
    p.ins("IN AL,61h", 0xE4, 0x61)
    p.ins("TEST AL,20h", 0xA8, 0x20)
    p.jmp8("JNZ", "wait_low")
    p.label("wait_high")
    p.ins("IN AL,61h", 0xE4, 0x61)
    p.ins("TEST AL,20h", 0xA8, 0x20)
    p.jmp8("JZ", "wait_high")
    p.ins("DEC CX", 0x49)
    p.jmp8("JNZ", "wait_low")
    p.ins("CLI", 0xFA)
    p.ins("MOV AX,[%04Xh]" % old, 0xA1, lo(old), hi(old))        # restore the vector
    p.ins("MOV [0020h],AX", 0xA3, 0x20, 0x00)
    p.ins("MOV AX,[%04Xh]" % (old + 2), 0xA1, lo(old + 2), hi(old + 2))
    p.ins("MOV [0022h],AX", 0xA3, 0x22, 0x00)
    p.ins("STI", 0xFB)
    p.ins("MOV SI,%04Xh" % msg, 0xBE, lo(msg), hi(msg))
    print_si(p, "msg")
    p.ins("MOV AX,[%04Xh]" % count, 0xA1, lo(count), hi(count))  # print the count in decimal
    p.ins("XOR CX,CX", 0x31, 0xC9)
    p.ins("MOV BX,000Ah", 0xBB, 0x0A, 0x00)
    p.label("div")
    p.ins("XOR DX,DX", 0x31, 0xD2)
    p.ins("DIV BX", 0xF7, 0xF3)
    p.ins("PUSH DX", 0x52)
    p.ins("INC CX", 0x41)
    p.ins("TEST AX,AX", 0x85, 0xC0)
    p.jmp8("JNZ", "div")
    p.label("digit")
    p.ins("POP AX", 0x58)
    p.ins("ADD AL,30h", 0x04, 0x30)
    p.ins("MOV AH,0Eh", 0xB4, 0x0E)
    p.ins("MOV BX,0007h", 0xBB, 0x07, 0x00)
    p.ins("INT 10h", 0xCD, 0x10)
    p.ins("DEC CX", 0x49)
    p.jmp8("JNZ", "digit")
    halt(p)
    p.label("handler")                              # INT 08h: count, then chain to the BIOS handler
    p.ins("INC WORD CS:[%04Xh]" % count, 0x2E, 0xFF, 0x06, lo(count), hi(count))
    p.ins("JMP FAR CS:[%04Xh]" % old, 0x2E, 0xFF, 0x2E, lo(old), hi(old))
    p.label("count")
    p.data("count", [0, 0])
    p.label("old")
    p.data("old INT 08h vector", [0, 0, 0, 0])
    p.label("msg")
    p.data("'IRQ ',0", b"IRQ \x00")


def prog_disk(p, lab):
    ok, bad, err = lab("msg_ok"), lab("msg_bad"), lab("msg_err")
    ds_zero(p)
    p.ins("MOV ES,AX", 0x8E, 0xC0)
    p.ins("MOV AX,0201h", 0xB8, 0x01, 0x02)         # read 1 sector
    p.ins("MOV CX,0002h", 0xB9, 0x02, 0x00)         # cylinder 0, sector 2
    p.ins("XOR DH,DH", 0x30, 0xF6)                  # head 0, DL = boot drive
    p.ins("MOV BX,8000h", 0xBB, 0x00, 0x80)         # ES:BX = 0000:8000h
    p.ins("INT 13h", 0xCD, 0x13)
    p.jmp8("JC", "error")
    p.ins("MOV SI,8000h", 0xBE, 0x00, 0x80)
    p.ins("MOV CX,0200h", 0xB9, 0x00, 0x02)
    p.ins("MOV AL,%02Xh" % PATTERN_FIRST, 0xB0, PATTERN_FIRST)
    p.label("compare")
    p.ins("CMP [SI],AL", 0x38, 0x04)
    p.jmp8("JNZ", "mismatch")
    p.ins("INC SI", 0x46)
    p.ins("ADD AL,%02Xh" % PATTERN_STEP, 0x04, PATTERN_STEP)
    p.ins("DEC CX", 0x49)
    p.jmp8("JNZ", "compare")
    p.ins("MOV SI,%04Xh" % ok, 0xBE, lo(ok), hi(ok))
    p.jmp8("JMP", "print")
    p.label("mismatch")
    p.ins("MOV SI,%04Xh" % bad, 0xBE, lo(bad), hi(bad))
    p.jmp8("JMP", "print")
    p.label("error")
    p.ins("MOV SI,%04Xh" % err, 0xBE, lo(err), hi(err))
    p.label("print")
    print_si(p, "msg")
    halt(p)
    p.label("msg_ok")
    p.data("'DISK OK',0", b"DISK OK\x00")
    p.label("msg_bad")
    p.data("'DISK BAD',0", b"DISK BAD\x00")
    p.label("msg_err")
    p.data("'DISK ERR',0", b"DISK ERR\x00")


def hex_digit(p, tag):
    """AL = 0..15 -> teletype '0'-'9'/'A'-'F'."""
    p.ins("ADD AL,30h", 0x04, 0x30)
    p.ins("CMP AL,3Ah", 0x3C, 0x3A)
    p.jmp8("JC", tag)
    p.ins("ADD AL,07h", 0x04, 0x07)
    p.label(tag)
    p.ins("MOV AH,0Eh", 0xB4, 0x0E)
    p.ins("MOV BX,0007h", 0xBB, 0x07, 0x00)
    p.ins("INT 10h", 0xCD, 0x10)


def prog_key(p, lab):
    prompt, result = lab("msg_prompt"), lab("msg_key")
    ds_zero(p)
    p.ins("MOV SI,%04Xh" % prompt, 0xBE, lo(prompt), hi(prompt))
    print_si(p, "prompt")
    p.ins("MOV AH,00h", 0xB4, 0x00)                 # wait for a key
    p.ins("INT 16h", 0xCD, 0x16)
    p.ins("MOV DL,AL", 0x88, 0xC2)                  # ASCII code
    p.ins("MOV SI,%04Xh" % result, 0xBE, lo(result), hi(result))
    print_si(p, "key")
    p.ins("MOV AL,DL", 0x88, 0xD0)
    p.ins("MOV CL,04h", 0xB1, 0x04)
    p.ins("SHR AL,CL", 0xD2, 0xE8)
    hex_digit(p, "high_done")
    p.ins("MOV AL,DL", 0x88, 0xD0)
    p.ins("AND AL,0Fh", 0x24, 0x0F)
    hex_digit(p, "low_done")
    p.ins("MOV AL,68h", 0xB0, 0x68)                 # 'h'
    p.ins("MOV AH,0Eh", 0xB4, 0x0E)
    p.ins("INT 10h", 0xCD, 0x10)
    halt(p)
    p.label("msg_prompt")
    p.data("'PRESS A KEY',13,10,0", b"PRESS A KEY\r\n\x00")
    p.label("msg_key")
    p.data("'KEY=',0", b"KEY=\x00")


def prog_cpuid(p, lab):
    m86, mv20, m286 = lab("msg_8086"), lab("msg_v20"), lab("msg_286")
    ds_zero(p)
    p.ins("PUSH SP", 0x54)                          # 286+: the value before the push
    p.ins("POP BX", 0x5B)
    p.ins("CMP BX,SP", 0x39, 0xE3)
    p.jmp8("JNZ", "not_286")
    p.ins("PUSHF", 0x9C)                            # 286 real mode: bits 12-15 read as 0 and cannot be set
    p.ins("POP AX", 0x58)
    p.ins("OR AX,F000h", 0x0D, 0x00, 0xF0)
    p.ins("PUSH AX", 0x50)
    p.ins("POPF", 0x9D)
    p.ins("PUSHF", 0x9C)
    p.ins("POP AX", 0x58)
    p.ins("TEST AX,F000h", 0xA9, 0x00, 0xF0)
    p.jmp8("JNZ", "not_286")
    p.ins("MOV SI,%04Xh" % m286, 0xBE, lo(m286), hi(m286))
    p.jmp8("JMP", "print")
    p.label("not_286")
    p.ins("MOV AX,0101h", 0xB8, 0x01, 0x01)
    p.ins("AAD 10h", 0xD5, 0x10)                    # 8086: 1 * 16 + 1 = 11h, V20: 1 * 10 + 1 = 0Bh
    p.ins("CMP AL,0Bh", 0x3C, 0x0B)
    p.jmp8("JZ", "v20")
    p.ins("MOV SI,%04Xh" % m86, 0xBE, lo(m86), hi(m86))
    p.jmp8("JMP", "print")
    p.label("v20")
    p.ins("MOV SI,%04Xh" % mv20, 0xBE, lo(mv20), hi(mv20))
    p.label("print")
    print_si(p, "msg")
    halt(p)
    p.label("msg_8086")
    p.data("'CPU 8086',0", b"CPU 8086\x00")
    p.label("msg_v20")
    p.data("'CPU V20',0", b"CPU V20\x00")
    p.label("msg_286")
    p.data("'CPU 286',0", b"CPU 286\x00")


def prog_pm_loader(p, lab):
    def moved(name):
        return (RELOC + lab(name) - ORG) & 0xFFFF   # address of a label once the sector runs at RELOC
    cont, err = moved("cont"), moved("msg_err")
    p.ins("CLI", 0xFA)
    p.ins("XOR AX,AX", 0x31, 0xC0)
    p.ins("MOV SS,AX", 0x8E, 0xD0)
    p.ins("MOV SP,7C00h", 0xBC, 0x00, 0x7C)
    p.ins("MOV DS,AX", 0x8E, 0xD8)
    p.ins("MOV ES,AX", 0x8E, 0xC0)
    p.ins("CLD", 0xFC)
    p.ins("MOV SI,7C00h", 0xBE, 0x00, 0x7C)
    p.ins("MOV DI,%04Xh" % RELOC, 0xBF, lo(RELOC), hi(RELOC))
    p.ins("MOV CX,0100h", 0xB9, 0x00, 0x01)        # 256 words = the whole sector
    p.ins("REP MOVSW", 0xF3, 0xA5)
    p.ins("JMP FAR 0000h:%04Xh" % cont, 0xEA, lo(cont), hi(cont), 0x00, 0x00)
    p.label("cont")
    p.ins("STI", 0xFB)
    p.ins("MOV AL,D1h", 0xB0, 0xD1)                 # 8042: write output port ...
    p.ins("OUT 64h,AL", 0xE6, 0x64)
    p.ins("MOV AL,DFh", 0xB0, 0xDF)                 # ... A20 on, reset line released
    p.ins("OUT 60h,AL", 0xE6, 0x60)
    p.ins("MOV AX,02%02Xh" % PM_SECTORS, 0xB8, PM_SECTORS, 0x02)
    p.ins("MOV CX,0002h", 0xB9, 0x02, 0x00)         # cylinder 0, sector 2
    p.ins("XOR DH,DH", 0x30, 0xF6)                  # head 0, DL = boot drive
    p.ins("MOV BX,7C00h", 0xBB, 0x00, 0x7C)         # ES:BX = 0000:7C00h (over the original boot sector)
    p.ins("INT 13h", 0xCD, 0x13)
    p.jmp8("JC", "error")
    p.ins("JMP FAR 0000h:7C00h", 0xEA, 0x00, 0x7C, 0x00, 0x00)
    p.label("error")
    p.ins("MOV SI,%04Xh" % err, 0xBE, lo(err), hi(err))
    print_si(p, "msg")
    halt(p)
    p.label("msg_err")
    p.data("'LOAD ERR',0", b"LOAD ERR\x00")


def prog_e9_exit(p, lab):
    msg = lab("msg")
    ds_zero(p)
    p.ins("MOV SI,%04Xh" % msg, 0xBE, lo(msg), hi(msg))
    p.ins("CLD", 0xFC)
    p.label("next")
    p.ins("LODSB", 0xAC)
    p.ins("OR AL,AL", 0x08, 0xC0)
    p.jmp8("JZ", "done")
    p.ins("OUT E9h,AL", 0xE6, 0xE9)
    p.jmp8("JMP", "next")
    p.label("done")
    halt(p)
    p.label("msg")
    p.data("'hello',13,10,'[exit 3]',0", b"hello\r\n[exit 3]\x00")


def prog_kbflags(p, lab):
    on, off = lab("msg_on"), lab("msg_off")
    ds_zero(p)
    # first about 0.5 s (9 timer ticks at 40:6Ch): the System Configuration box stays on the screen meanwhile, so a
    # test channel "wait" for it (and a "dump text") gets its turn before "[exit 0]" ends the run
    p.ins("MOV CX,0009h", 0xB9, 0x09, 0x00)
    p.label("tick")
    p.ins("MOV AX,[046Ch]", 0xA1, 0x6C, 0x04)
    p.ins("MOV BX,AX", 0x8B, 0xD8)
    p.label("same")
    p.ins("STI", 0xFB)
    p.ins("HLT", 0xF4)
    p.ins("MOV AX,[046Ch]", 0xA1, 0x6C, 0x04)
    p.ins("CMP AX,BX", 0x39, 0xD8)
    p.jmp8("JZ", "same")
    p.ins("DEC CX", 0x49)
    p.jmp8("JNZ", "tick")
    p.ins("MOV AX,[0417h]", 0xA1, 0x17, 0x04)       # BDA keyboard flags (DS = 0)
    p.ins("MOV SI,%04Xh" % on, 0xBE, lo(on), hi(on))
    p.ins("TEST AL,20h", 0xA8, 0x20)                # bit 5 = NumLock on
    p.jmp8("JNZ", "print")
    p.ins("MOV SI,%04Xh" % off, 0xBE, lo(off), hi(off))
    p.label("print")
    p.ins("CLD", 0xFC)
    p.label("next")
    p.ins("LODSB", 0xAC)
    p.ins("OR AL,AL", 0x08, 0xC0)
    p.jmp8("JZ", "done")
    p.ins("OUT E9h,AL", 0xE6, 0xE9)
    p.jmp8("JMP", "next")
    p.label("done")
    halt(p)
    p.label("msg_on")
    p.data("'numlock on',13,10,'[exit 0]',0", b"numlock on\r\n[exit 0]\x00")
    p.label("msg_off")
    p.data("'numlock off',13,10,'[exit 0]',0", b"numlock off\r\n[exit 0]\x00")


PROGRAMS = [("boot_ok", prog_boot_ok), ("timer", prog_timer), ("disk", prog_disk), ("key", prog_key),
            ("cpuid", prog_cpuid), ("pm_loader", prog_pm_loader), ("e9_exit", prog_e9_exit),
            ("kbflags", prog_kbflags)]


def self_test():
    """The extended decoder must reject wrong encodings, lengths and mnemonics as well."""
    for text, code in [("LODSB", [0xAD]), ("CMP [SI],AL", [0x38, 0x05]), ("DIV BX", [0xF7, 0xF1]),
                       ("INC WORD CS:[7C80h]", [0x2E, 0xFF, 0x06, 0x80, 0x7D]), ("DEC CX", [0x49, 0x90])]:
        bad = Prog("self_test", 0)
        bad.ins(text, *code)
        try:
            bad.assemble()
        except ValueError:
            continue
        raise AssertionError("self-check accepted '%s' = %s" % (text, code))


def emit(out_c, out_h, built):
    h = ["/* testprogs.h - GENERATED by tools/mktestprogs.py, do not edit. Boot sector test programs. */",
         "#ifndef RP2ATU_TESTPROGS_H",
         "#define RP2ATU_TESTPROGS_H",
         "",
         "#include <stdint.h>",
         "",
         "/* testprog_disk compares CHS 0/0/2 with byte[i] = FIRST + i * STEP (mod 256). */",
         "#define TESTPROG_PATTERN_FIRST 0x%02Xu" % PATTERN_FIRST,
         "#define TESTPROG_PATTERN_STEP 0x%02Xu" % PATTERN_STEP,
         "/* testprog_pm_loader loads TESTPROG_PM_SECTORS sectors from CHS 0/0/2 to 0000:7C00h. */",
         "#define TESTPROG_PM_SECTORS %du" % PM_SECTORS,
         ""]
    for name, _, _ in built:
        h.append("extern const uint8_t testprog_%s[%d];" % (name, SECTOR))
    h += ["", "#endif"]
    c = ["/* testprogs.c - GENERATED by tools/mktestprogs.py, do not edit. Boot sector test programs, loaded by INT 19h",
         " * to 0000:7C00h. Listing (offset, bytes, mnemonic):"]
    for name, prog, _ in built:
        c.append(" *")
        c.append(" * %s:" % name)
        for a, code, text in prog.listing:
            if a:
                c.append(" *   %s  %-20s %s" % (a, code, text))
            else:
                c.append(" *   %s" % text)
    c += [" */", '#include "testprogs.h"', ""]
    for name, _, sector in built:
        c.append("const uint8_t testprog_%s[%d] = {" % (name, SECTOR))
        for i in range(0, SECTOR, 16):
            c.append("    " + " ".join("0x%02X," % x for x in sector[i:i + 16]))
        c.append("};")
        c.append("")
    with open(out_h, "w", newline="") as f:
        f.write("\n".join(h) + "\n")
    with open(out_c, "w", newline="") as f:
        f.write("\n".join(c))


def write_prog_image(name, path):
    """A 1.44 MB floppy image with program name as its boot sector (rest zero)."""
    body = dict(PROGRAMS).get(name)
    if body is None:
        raise ValueError("unknown program %s" % name)
    _, sector = assemble(name, body)
    img = bytearray(FLOPPY_1440K)
    img[:SECTOR] = sector
    with open(path, "wb") as f:
        f.write(img)


def main():
    self_test()
    if len(sys.argv) == 4 and sys.argv[1] == "--image":
        write_prog_image(sys.argv[2], sys.argv[3])
        return 0
    if len(sys.argv) != 3:
        sys.stderr.write("usage: mktestprogs.py <out_c> <out_h> | --image <program> <image>\n")
        return 2
    built = []
    for name, body in PROGRAMS:
        prog, sector = assemble(name, body)
        built.append((name, prog, sector))
    emit(sys.argv[1], sys.argv[2], built)
    return 0


if __name__ == "__main__":
    sys.exit(main())
