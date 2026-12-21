#!/usr/bin/env python3
"""mkbios.py - generates the 64 KB BIOS ROM of the RP2AT-UART machine (an AT with an 80286, CGA text) as C source.
(Only the --at path. The generated symbols keep their historical names: rp2at_bios_rom, rp2at_bios_entries,
rp2at_bios_ivt; the header is "rp2atu/bios_rom.h".)

Usage: py mkbios.py --at <out_c> <out_h>
  <out_c>  bios_rom.c: const uint8_t rp2at_bios_rom[65536], the callback entry table rp2at_bios_entries and the IVT
           template rp2at_bios_ivt
  <out_h>  rp2atu/bios_rom.h: BIOS_ROM_SEG, the BIOS_OFF_* offsets, enum bios_fn, bios_rom_entry_t and the table
           declarations (included by src/core/bios*.c and tests; stands alone)

The system ROM keeps the IBM PC/XT entry points and
tables at their addresses (list below), with the AT's model byte FCh and BIOS date 10/27/26; INT 09h has no PPI
acknowledge (the 8042 needs none); INT 15h is a retry loop "OUT EEh,AL / JNC done / STI / JMP back / done: IRET" (the
C side sets the live CF to go round again through a second callback entry - AH=86h waits on the device time); INT 19h
at E6F2 is a short jump over the system configuration table at E6F5 (INT 15h AH=C0h, the IBM AT address) to its body;
extra stubs (E100) for INT 70h (RTC: callback, AH = 1 -> INT 4Ah), INT 71h (IRQ 9: slave EOI, INT 0Ah), INT 75h (IRQ
13: clear the FPU busy latch, EOI both, INT 02h), and EOI-only handlers for the other slave IRQs and for INT 0Ah. The
IVT template has the BIOS vectors plus 0Ah and 70h-77h. The bytes are kept unchanged (FreeDOS's boot timing
depends on them).

The ROM is only a small 8086 stub; the
BIOS functions themselves are C (src/core/bios*.c). No assembler is needed: the few instructions are hand-assembled
below, each with its mnemonic, and verified by a small disassembler for exactly that instruction subset (every
emitted instruction is decoded again and must give back its mnemonic and length; jump targets must be the labels).

Callback protocol (see include/rp2atu/bios.h for the C side):
  - A BIOS function implemented in C is reached through "OUT EEh,AL" (E6 EE) at an offset listed in the generated
    entry table (rp2at_bios_entries: ROM offset of the OUT instruction -> function ID). On the callback the CPU's
    IP already points behind the OUT, so the C side looks up CS:IP-2 (CS must be F000h). A write to port EEh from
    anywhere else is ignored. The "signature" of an entry is that table entry plus the E6 EE bytes it points at;
    there are no extra marker bytes, so the IBM entry points stay exact.
  - Plain entries are "OUT EEh,AL / IRET". Results come back in the registers; flags (CF, ZF) are returned by
    changing the FLAGS word the INT pushed (at SS:SP+4 during the callback), which IRET then restores.
  - INT 16h: "CLI / OUT EEh,AL / JNC done / STI / HLT / JMP back / done: IRET". The C side sets the live CF to ask
    for a retry (AH=00h/10h with an empty buffer); STI;HLT is atomic (STI's one-instruction interrupt shadow), so
    a key arriving in between still wakes the HLT.
  - INT 19h: "OUT EEh,AL / STI / MOV AH,00h / INT 16h / JMP back to the OUT". On success the C side loads CS:IP
    itself (0000:7C00h, the boot sector it just read); on failure it prints a message and returns, the stub waits
    for a key through INT 16h and calls it again (retry).
  - INT 18h (U3 task 4, in the INT 19h blob behind its body): "OUT EEh,AL / JMP to INT 19h's key wait". The C side
    boots the next device of the boot order (CS:IP loaded by C) or prints the retry message and returns; after the key
    INT 19h starts the order over.
  - INT 13h (U3 task 4): a retry loop "CLI / OUT EEh,AL / JNC done / STI / JMP back / done: IRET". The C side sets
    the live CF only for a hard disk write the NOR cache cannot take yet (HDD_CACHE_RETRY); the stub calls again at
    once (pending interrupts are served between the JMP and the CLI). No HLT: a caller with IRQ0/IRQ1
    masked, or inside an IRQ handler before its EOI, would never wake up. The spinning guest still ends every machine
    slice, so the main loop's hdd_cache_tick frees the cache meanwhile; each round is one cheap admission check.
  - Reset: F000:FFF0 JMP FAR F000:E05B -> CLI, stack 0000:7C00, DS=ES=0, OUT EEh,AL (init callback), STI, INT 19h.
  - POST wait loop (E200h): "CLI / OUT EEh,AL / JNC boot / STI / HLT / JMP back / boot: STI /
    INT 19h". The init callback loads CS:IP = F000:E200 itself when the setup hint or the setup page is wanted; the C
    side (POSTW) keeps the live CF set while it waits (as INT 16h does).
  - INT 08h and INT 09h are real 8086 code (programs that hook and chain them see IBM behaviour); INT 09h reads port
    60h, calls the keyboard intercept INT 15h AH=4Fh (CF = 1; a hook may change AL or drop the code by returning CF =
    0), sends the EOI itself and only calls C for the scancode translation. Pause: the callback returns
    AH = 3, the stub sends the EOI and waits (STI/HLT) inside the interrupt while 40:18h bit 3 is set.

Entry points follow the IBM BIOS addresses (E05B reset, E6F2 INT 19h, E6F5 configuration table, E739 INT 14h, E82E
INT 16h, E987 INT 09h, EC59 INT 13h, EFC7 diskette parameters, EFD2 INT 17h, F065 INT 10h, F0A4 video parameters, F841
INT 12h, F84D INT 11h, F859 INT 15h, FA6E 8x8 font glyphs 00h-7Fh (1 KB), FE6E INT 1Ah, FEA5 INT 08h, FF53
dummy IRET, FF54 INT 05h), for software that jumps there directly; EFE0 holds the per drive type diskette parameters
for INT 13h AH=08h. All tables and code are written here from the published register/port documentation; no foreign
BIOS code is used.
"""
import os
import re
import sys

ROM_SIZE = 0x10000
ROM_SEG = 0xF000

# Function IDs of the C callbacks (enum bios_fn in the generated header; order is the C enum order).
FUNCTIONS = ["INIT", "INT10", "INT11", "INT12", "INT13", "INT14", "INT15", "INT16", "INT17", "INT19", "INT1A",
             "KBD", "INT70", "INT15W", "POSTW", "INT18"]

REG16 = ["AX", "CX", "DX", "BX", "SP", "BP", "SI", "DI"]
REG8 = ["AL", "CL", "DL", "BL", "AH", "CH", "DH", "BH"]
SREG = ["ES", "CS", "SS", "DS"]
JCC = ["JO", "JNO", "JC", "JNC", "JZ", "JNZ", "JBE", "JA", "JS", "JNS", "JPE", "JPO", "JL", "JGE", "JLE", "JG"]


def h8(v):
    return "%02Xh" % v


def h16(v):
    return "%04Xh" % v


def disasm(code, pos, addr):
    """Decodes one instruction of the subset used here. Returns (text, length, jump_target or None).
    Raises ValueError for anything outside the subset (so a typo in the byte lists cannot go unnoticed)."""
    op = code[pos]

    def b(i):
        return code[pos + i]

    def w(i):
        return code[pos + i] | (code[pos + i + 1] << 8)

    simple = {0xFB: "STI", 0xFA: "CLI", 0xFC: "CLD", 0xF4: "HLT", 0xCF: "IRET", 0x1E: "PUSH DS", 0x1F: "POP DS",
              0x06: "PUSH ES", 0x07: "POP ES", 0xF9: "STC"}
    if op in simple:
        return simple[op], 1, None
    if 0x50 <= op <= 0x57:
        return "PUSH " + REG16[op - 0x50], 1, None
    if 0x58 <= op <= 0x5F:
        return "POP " + REG16[op - 0x58], 1, None
    if 0xB8 <= op <= 0xBF:
        return "MOV %s,%s" % (REG16[op - 0xB8], h16(w(1))), 3, None
    if 0xB0 <= op <= 0xB7:
        return "MOV %s,%s" % (REG8[op - 0xB0], h8(b(1))), 2, None
    if op in (0x8E, 0x31, 0x8A, 0x8B, 0x89, 0x88):
        modrm = b(1)
        if modrm >> 6 != 3:
            raise ValueError("register form only")
        reg, rm = (modrm >> 3) & 7, modrm & 7
        if op == 0x8E:
            return "MOV %s,%s" % (SREG[reg & 3], REG16[rm]), 2, None
        if op == 0x31:
            return "XOR %s,%s" % (REG16[rm], REG16[reg]), 2, None
        if op == 0x8A:
            return "MOV %s,%s" % (REG8[reg], REG8[rm]), 2, None
        if op == 0x88:
            return "MOV %s,%s" % (REG8[rm], REG8[reg]), 2, None
        if op == 0x8B:
            return "MOV %s,%s" % (REG16[reg], REG16[rm]), 2, None
        return "MOV %s,%s" % (REG16[rm], REG16[reg]), 2, None
    if op in (0xFF, 0x83, 0x81, 0xC7, 0xC6):
        modrm = b(1)
        if modrm & 0xC7 != 0x06:
            raise ValueError("only [disp16] operands")
        sub = (modrm >> 3) & 7
        mem = "[%s]" % h16(w(2))
        if op == 0xFF and sub == 0:
            return "INC WORD " + mem, 4, None
        if op == 0x83 and sub == 7:
            return "CMP WORD %s,%s" % (mem, h8(b(4))), 5, None
        if op == 0x81 and sub == 7:
            return "CMP WORD %s,%s" % (mem, h16(w(4))), 6, None
        if op == 0xC7 and sub == 0:
            return "MOV WORD %s,%s" % (mem, h16(w(4))), 6, None
        if op == 0xC6 and sub == 0:
            return "MOV BYTE %s,%s" % (mem, h8(b(4))), 5, None
        raise ValueError("unsupported group form")
    if op == 0xF6:
        modrm = b(1)
        if modrm != 0x06:
            raise ValueError("only TEST BYTE [disp16],imm8")
        return "TEST BYTE [%s],%s" % (h16(w(2)), h8(b(4))), 5, None
    if op == 0x80:
        modrm = b(1)
        if modrm >> 6 != 3 or (modrm >> 3) & 7 != 7:
            raise ValueError("only CMP r8,imm8")
        return "CMP %s,%s" % (REG8[modrm & 7], h8(b(2))), 3, None
    if op == 0xCD:
        return "INT " + h8(b(1)), 2, None
    if op == 0xE4:
        return "IN AL," + h8(b(1)), 2, None
    if op == 0xE6:
        return "OUT %s,AL" % h8(b(1)), 2, None
    if op == 0x0C:
        return "OR AL," + h8(b(1)), 2, None
    if op == 0x24:
        return "AND AL," + h8(b(1)), 2, None
    if 0x70 <= op <= 0x7F or op == 0xEB:
        rel = b(1) - 256 if b(1) >= 128 else b(1)
        target = (addr + 2 + rel) & 0xFFFF
        name = "JMP" if op == 0xEB else JCC[op - 0x70]
        return name, 2, target
    if op == 0xEA:
        return "JMP FAR %s:%s" % (h16(w(3)), h16(w(1))), 5, None
    raise ValueError("opcode %02X not in the mkbios subset" % op)


class Blob:
    """A piece of code or data placed at a fixed ROM offset. Instructions are given as (mnemonic, bytes); jumps as
    (mnemonic, label) and get their rel8 filled in. Every instruction is checked against decode() (disasm() here;
    tools/mktestprogs.py subclasses Blob with a decoder for a larger subset)."""

    decode = staticmethod(disasm)

    def __init__(self, name, org):
        self.name = name
        self.org = org
        self.items = []
        self.labels = {}

    def label(self, name):
        self.items.append(("label", name))

    def ins(self, text, *code):
        self.items.append(("ins", text, bytes(code)))

    def jmp8(self, text, label):
        op = 0xEB if text == "JMP" else 0x70 + JCC.index(text)
        self.items.append(("jmp8", text, op, label))

    def data(self, comment, code):
        self.items.append(("data", comment, bytes(code)))

    def assemble(self):
        addr = self.org
        for it in self.items:          # pass 1: label addresses (every jump is 2 bytes)
            if it[0] == "label":
                if it[1] in self.labels:
                    raise ValueError("duplicate label " + it[1])
                self.labels[it[1]] = addr
            elif it[0] == "jmp8":
                addr += 2
            else:
                addr += len(it[2])
        out = bytearray()
        self.listing = []
        addr = self.org
        for it in self.items:          # pass 2: bytes, self-check
            if it[0] == "label":
                self.listing.append(("", "", it[1] + ":"))
                continue
            if it[0] == "data":
                code = it[2]
                text = it[1]
            elif it[0] == "jmp8":
                target = self.labels[it[3]]
                rel = target - (addr + 2)
                if not -128 <= rel <= 127:
                    raise ValueError("%s: jump to %s out of range" % (self.name, it[3]))
                code = bytes([it[2], rel & 0xFF])
                text = "%s %s" % (it[1], it[3])
                dtext, dlen, dtarget = self.decode(code, 0, addr)
                if dtext != it[1] or dlen != 2 or dtarget != target:
                    raise ValueError("%s: self-check failed for %s" % (self.name, text))
            else:
                code = it[2]
                text = it[1]
                dtext, dlen, _ = self.decode(code, 0, addr)
                if dtext != text or dlen != len(code):
                    raise ValueError("%s: self-check failed: '%s' decodes as '%s' (%d of %d bytes)"
                                     % (self.name, text, dtext, dlen, len(code)))
            self.listing.append(("%04X" % addr, " ".join("%02X" % x for x in code), text))
            out += code
            addr += len(code)
        self.code = bytes(out)
        return self.code


FONT8_ORG = 0xFA6E
POST_ORG = 0xE200     # POST wait loop, free space in both ROMs (behind the AT's slave IRQ stubs at E100h)
FONT8_SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data", "font_cp437_8x8.c")


def read_font(path, height):
    """All 256 glyphs (height bytes each) from a generated table tools/data/font_cp437_8x<height>.c."""
    rows = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            m = re.match(r"\s*\{((?:0x[0-9A-Fa-f]{2},?\s*){%d})\}" % height, line)
            if m:
                rows.append(bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", m.group(1))))
    if len(rows) != 256:
        raise ValueError("%s: %d glyphs instead of 256" % (path, len(rows)))
    return rows


def read_font8():
    """Glyphs 00h-7Fh (8 bytes each) from the generated table tools/data/font_cp437_8x8.c."""
    return read_font(FONT8_SRC, 8)[:128]

def build():
    """The system ROM (see the module docstring)."""
    blobs = []
    entries = []      # (label in blob, blob, function name)

    def cb(blob, fn):
        """OUT EEh,AL callback to C function fn, recorded in the entry table."""
        lab = "cb_" + fn.lower()
        blob.label(lab)
        blob.ins("OUT EEh,AL", 0xE6, 0xEE)
        entries.append((lab, blob, fn))

    # ---- reset: F000:E05B (reached from F000:FFF0) ----
    b = Blob("reset", 0xE05B)
    b.ins("CLI", 0xFA)
    b.ins("CLD", 0xFC)
    b.ins("XOR AX,AX", 0x31, 0xC0)
    b.ins("MOV SS,AX", 0x8E, 0xD0)
    b.ins("MOV SP,7C00h", 0xBC, 0x00, 0x7C)
    b.ins("MOV DS,AX", 0x8E, 0xD8)
    b.ins("MOV ES,AX", 0x8E, 0xC0)
    cb(b, "INIT")                       # BDA, IVT, PIC, PIT, PPI, video mode 3, banner
    b.ins("STI", 0xFB)
    b.ins("INT 19h", 0xCD, 0x19)
    b.label("halt")                     # INT 19h returned: wait forever with interrupts on
    b.ins("STI", 0xFB)
    b.ins("HLT", 0xF4)
    b.jmp8("JMP", "halt")
    blobs.append(b)

    # ---- POST wait loop (both ROMs): the setup hint and the BIOS setup page. The init callback jumps here
    # (CS:IP loaded by C) only when the platform wants the hint or the setup - otherwise the reset path above runs
    # unchanged. Same pattern as INT 16h: the C side (POSTW) sets the live CF while it waits (hint time, setup keys),
    # STI;HLT until the next interrupt (timer tick or key), then asks again; CF = 0 -> boot through INT 19h ----
    b = Blob("post", POST_ORG)
    b.label("retry")
    b.ins("CLI", 0xFA)
    cb(b, "POSTW")
    b.jmp8("JNC", "boot")
    b.ins("STI", 0xFB)
    b.ins("HLT", 0xF4)
    b.jmp8("JMP", "retry")
    b.label("boot")
    b.ins("STI", 0xFB)
    b.ins("INT 19h", 0xCD, 0x19)
    b.label("halt")
    b.ins("STI", 0xFB)
    b.ins("HLT", 0xF4)
    b.jmp8("JMP", "halt")
    blobs.append(b)

    # ---- simple callback entries "OUT EEh,AL / IRET" ----
    simple = [("INT14", 0xE739), ("INT17", 0xEFD2), ("INT10", 0xF065),
              ("INT12", 0xF841), ("INT11", 0xF84D), ("INT1A", 0xFE6E)]   # INT 15h: a retry loop (below)
    for fn, org in simple:
        b = Blob(fn.lower(), org)
        cb(b, fn)
        b.ins("IRET", 0xCF)
        blobs.append(b)

    # ---- INT 19h: F000:E6F2, bootstrap from A: ----
    # The callback reads the boot sector to 0000:7C00h and on success jumps there itself (CS:IP loaded by C). On
    # failure it prints "Boot failed - press a key to retry" and returns here: wait for a key, then try again.
    b = Blob("int19", 0xE6F2)
    # a short jump over the system configuration table (INT 15h AH=C0h) at the IBM AT address E6F5h: 8 bytes follow
    # the length word - model FCh, submodel 01h, BIOS revision 00h, feature byte 70h (second 8259, RTC, INT 09h calls
    # INT 15h AH=4Fh), three reserved bytes
    b.jmp8("JMP", "body")
    b.data("unused", [0xFF])
    b.label("config_table")
    b.data("system configuration table", [0x08, 0x00, 0xFC, 0x01, 0x00, 0x70, 0x00, 0x00, 0x00, 0x00])
    b.label("body")
    cb(b, "INT19")
    b.label("key_wait")
    b.ins("STI", 0xFB)
    b.ins("MOV AH,00h", 0xB4, 0x00)
    b.ins("INT 16h", 0xCD, 0x16)        # wait for a key (BIOS keyboard buffer)
    b.jmp8("JMP", "cb_int19")
    # INT 18h (U3 task 4): the next boot device; if none, the same key wait and INT 19h over again
    b.label("int18")
    cb(b, "INT18")
    b.jmp8("JMP", "key_wait")
    blobs.append(b)

    # ---- INT 13h: F000:EC59, retry loop (U3 task 4: a hard disk write the NOR cache cannot take yet) ----
    b = Blob("int13", 0xEC59)
    b.label("retry")
    b.ins("CLI", 0xFA)
    cb(b, "INT13")                      # live CF = 1: call again (no HLT, see the docstring)
    b.jmp8("JNC", "done")
    b.ins("STI", 0xFB)                  # interrupts are taken after the JMP, before the CLI
    b.jmp8("JMP", "retry")
    b.label("done")
    b.ins("IRET", 0xCF)
    blobs.append(b)

    # ---- INT 16h: F000:E82E, retry loop for "wait for a key" ----
    b = Blob("int16", 0xE82E)
    b.label("retry")
    b.ins("CLI", 0xFA)
    cb(b, "INT16")                      # live CF = 1: buffer empty, wait and ask again
    b.jmp8("JNC", "done")
    b.ins("STI", 0xFB)                  # STI;HLT: an interrupt cannot slip in between
    b.ins("HLT", 0xF4)
    b.jmp8("JMP", "retry")
    b.label("done")
    b.ins("IRET", 0xCF)
    blobs.append(b)

    # ---- INT 09h: F000:E987, keyboard IRQ1 ----
    b = Blob("int09", 0xE987)
    b.ins("STI", 0xFB)
    b.ins("PUSH AX", 0x50)
    b.ins("IN AL,60h", 0xE4, 0x60)      # scancode (the 8042 needs no acknowledge: reading 60h is enough)
    # keyboard intercept (AT style): INT 15h AH=4Fh with CF = 1 may change AL or, by
    # returning CF = 0, drop the code (expected to let FreeDOS KEYB work without /9 - not tested)
    b.ins("MOV AH,4Fh", 0xB4, 0x4F)
    b.ins("STC", 0xF9)
    b.ins("INT 15h", 0xCD, 0x15)
    b.jmp8("JNC", "no_prtsc")           # dropped: only the EOI
    cb(b, "KBD")                        # C: shift state, ASCII, buffer; AH = 1: INT 1Bh, 2: INT 05h, 3: pause
    b.ins("CMP AH,01h", 0x80, 0xFC, 0x01)
    b.jmp8("JNZ", "no_break")
    b.ins("INT 1Bh", 0xCD, 0x1B)        # Ctrl+Break
    b.label("no_break")
    # Pause - EOI first (further keys must come in: the next make ends the pause), then wait with
    # interrupts on until the C side clears 40:18h bit 3
    b.ins("CMP AH,03h", 0x80, 0xFC, 0x03)
    b.jmp8("JNZ", "no_pause")
    b.ins("CLI", 0xFA)
    b.ins("MOV AL,20h", 0xB0, 0x20)
    b.ins("OUT 20h,AL", 0xE6, 0x20)
    b.ins("PUSH DS", 0x1E)
    b.ins("MOV AX,0040h", 0xB8, 0x40, 0x00)
    b.ins("MOV DS,AX", 0x8E, 0xD8)
    b.label("pause_wait")
    b.ins("STI", 0xFB)
    b.ins("HLT", 0xF4)
    b.ins("TEST BYTE [0018h],08h", 0xF6, 0x06, 0x18, 0x00, 0x08)
    b.jmp8("JNZ", "pause_wait")
    b.ins("POP DS", 0x1F)
    b.ins("POP AX", 0x58)
    b.ins("IRET", 0xCF)
    b.label("no_pause")
    b.ins("CMP AH,02h", 0x80, 0xFC, 0x02)
    b.jmp8("JNZ", "no_prtsc")
    b.ins("INT 05h", 0xCD, 0x05)        # Shift+PrtSc
    b.label("no_prtsc")
    b.ins("CLI", 0xFA)
    b.ins("MOV AL,20h", 0xB0, 0x20)     # non-specific EOI
    b.ins("OUT 20h,AL", 0xE6, 0x20)
    b.ins("POP AX", 0x58)
    b.ins("IRET", 0xCF)
    blobs.append(b)

    # ---- INT 08h: F000:FEA5, timer IRQ0 (18.2 Hz) ----
    b = Blob("int08", 0xFEA5)
    b.ins("STI", 0xFB)
    b.ins("PUSH DS", 0x1E)
    b.ins("PUSH AX", 0x50)
    b.ins("MOV AX,0040h", 0xB8, 0x40, 0x00)
    b.ins("MOV DS,AX", 0x8E, 0xD8)
    b.ins("INC WORD [006Ch]", 0xFF, 0x06, 0x6C, 0x00)          # tick counter low word
    b.jmp8("JNZ", "no_carry")
    b.ins("INC WORD [006Eh]", 0xFF, 0x06, 0x6E, 0x00)          # high word
    b.label("no_carry")
    b.ins("CMP WORD [006Eh],18h", 0x83, 0x3E, 0x6E, 0x00, 0x18)  # 1800B0h ticks = 24 h
    b.jmp8("JNZ", "no_midnight")
    b.ins("CMP WORD [006Ch],00B0h", 0x81, 0x3E, 0x6C, 0x00, 0xB0, 0x00)
    b.jmp8("JNZ", "no_midnight")
    b.ins("MOV WORD [006Eh],0000h", 0xC7, 0x06, 0x6E, 0x00, 0x00, 0x00)
    b.ins("MOV WORD [006Ch],0000h", 0xC7, 0x06, 0x6C, 0x00, 0x00, 0x00)
    b.ins("MOV BYTE [0070h],01h", 0xC6, 0x06, 0x70, 0x00, 0x01)  # midnight flag
    b.label("no_midnight")
    b.ins("INT 1Ch", 0xCD, 0x1C)                                # user timer tick
    b.ins("CLI", 0xFA)
    b.ins("MOV AL,20h", 0xB0, 0x20)                             # non-specific EOI
    b.ins("OUT 20h,AL", 0xE6, 0x20)
    b.ins("POP AX", 0x58)
    b.ins("POP DS", 0x1F)
    b.ins("IRET", 0xCF)
    blobs.append(b)

    # ---- dummy IRET (all unused vectors, INT 1Ch) and INT 05h placeholder ----
    b = Blob("dummy", 0xFF53)
    b.label("dummy_iret")
    b.ins("IRET", 0xCF)
    b.label("int05")                    # F000:FF54 print screen: placeholder
    b.ins("IRET", 0xCF)
    blobs.append(b)

    # ---- reset vector F000:FFF0, BIOS date, model byte ----
    b = Blob("reset_vector", 0xFFF0)
    b.ins("JMP FAR F000h:E05Bh", 0xEA, 0x5B, 0xE0, 0x00, 0xF0)
    b.data("BIOS date", b"10/27/26")
    b.data("unused", [0x00])
    b.data("model byte FCh = AT", [0xFC])
    # FFFFh: checksum byte, filled in below
    blobs.append(b)

    # ---- data tables ----
    # Diskette parameter table (INT 1Eh) at the XT address, XT values for a 360 KB drive: SRT/HUT CFh, HLT/DMA 02h,
    # motor-off 25h ticks, 512-byte sectors (02h), EOT 9 (the 9-sector format; the 1981 BIOS had 8, DOS patches it
    # to 9 anyway), gap 2Ah, DTL FFh, format gap 50h, fill byte F6h, head settle 25 ms, motor start 4/8 s.
    b = Blob("diskette_parms", 0xEFC7)
    b.data("diskette parameter table 360K", [0xCF, 0x02, 0x25, 0x02, 0x09, 0x2A, 0xFF, 0x50, 0xF6, 0x19, 0x04])
    blobs.append(b)
    # Per drive type tables returned by INT 13h AH=08h in ES:DI (AT-style values; type 1 = 360K uses the INT 1Eh
    # table above). EOT and gaps match the geometry INT 13h reports for that type.
    b = Blob("diskette_types", 0xEFE0)
    b.label("dpt_1200k")
    b.data("diskette parameters 1.2M (type 2)", [0xDF, 0x02, 0x25, 0x02, 0x0F, 0x1B, 0xFF, 0x54, 0xF6, 0x0F, 0x08])
    b.label("dpt_720k")
    b.data("diskette parameters 720K (type 3)", [0xDF, 0x02, 0x25, 0x02, 0x09, 0x2A, 0xFF, 0x50, 0xF6, 0x0F, 0x08])
    b.label("dpt_1440k")
    b.data("diskette parameters 1.44M (type 4)", [0xAF, 0x02, 0x25, 0x02, 0x12, 0x1B, 0xFF, 0x6C, 0xF6, 0x0F, 0x08])
    b.label("dpt_2880k")
    b.data("diskette parameters 2.88M (type 5)", [0xAF, 0x02, 0x25, 0x02, 0x24, 0x1B, 0xFF, 0x53, 0xF6, 0x0F, 0x08])
    blobs.append(b)
    # Video parameters (INT 1Dh): 6845 R0-R15 for 40x25, 80x25, graphics, monochrome; then regen lengths, columns
    # and the 3D8h mode control values per mode 0-7 (IBM layout for programs that read them; the EGA BIOS takes only
    # the mode control byte for 40:65h).
    b = Blob("video_parms", 0xF0A4)
    b.data("CRTC 40x25", [0x38, 0x28, 0x2D, 0x0A, 0x1F, 0x06, 0x19, 0x1C, 0x02, 0x07, 0x06, 0x07, 0, 0, 0, 0])
    b.data("CRTC 80x25", [0x71, 0x50, 0x5A, 0x0A, 0x1F, 0x06, 0x19, 0x1C, 0x02, 0x07, 0x06, 0x07, 0, 0, 0, 0])
    b.data("CRTC graphics", [0x38, 0x28, 0x2D, 0x0A, 0x7F, 0x06, 0x64, 0x70, 0x02, 0x01, 0x06, 0x07, 0, 0, 0, 0])
    b.data("CRTC mono", [0x61, 0x50, 0x52, 0x0F, 0x19, 0x06, 0x19, 0x19, 0x02, 0x0D, 0x0B, 0x0C, 0, 0, 0, 0])
    b.data("regen lengths 40x25/80x25/graphics/graphics", [0x00, 0x08, 0x00, 0x10, 0x00, 0x40, 0x00, 0x40])
    b.data("columns per mode 0-7", [40, 40, 80, 80, 40, 40, 80, 80])
    b.data("3D8h mode control per mode 0-7", [0x2C, 0x28, 0x2D, 0x29, 0x2A, 0x2E, 0x1E, 0x29])
    blobs.append(b)

    # ---- AT INT 15h: F000:F859 with a wait loop (AH=86h: the C side sets the live CF until the time is up;
    # every other function clears it and returns its flags through the pushed FLAGS word like a plain entry).
    # The loop calls a second entry (INT15W), so a round of the running wait is never taken for a new call ----
    b = Blob("int15", 0xF859)
    cb(b, "INT15")
    b.label("check")
    b.jmp8("JNC", "done")
    b.ins("STI", 0xFB)                  # interrupts run while waiting
    cb(b, "INT15W")
    b.jmp8("JMP", "check")
    b.label("done")
    b.ins("IRET", 0xCF)
    blobs.append(b)

    # ---- AT interrupt stubs of the slave PIC (free space behind the reset code) ----
    b = Blob("at_irq", 0xE100)
    b.label("int70")                    # IRQ 8, RTC: C reads register C and sends both EOIs; AH = 1: alarm
    b.ins("PUSH AX", 0x50)
    cb(b, "INT70")
    b.ins("CMP AH,01h", 0x80, 0xFC, 0x01)
    b.jmp8("JNZ", "int70_done")
    b.ins("STI", 0xFB)
    b.ins("INT 4Ah", 0xCD, 0x4A)        # user alarm routine
    b.ins("CLI", 0xFA)
    b.label("int70_done")
    b.ins("POP AX", 0x58)
    b.ins("IRET", 0xCF)
    b.label("int71")                    # IRQ 9: redirected to INT 0Ah (IRQ 2 of the XT), slave EOI here
    b.ins("PUSH AX", 0x50)
    b.ins("MOV AL,20h", 0xB0, 0x20)
    b.ins("OUT A0h,AL", 0xE6, 0xA0)
    b.ins("POP AX", 0x58)
    b.ins("INT 0Ah", 0xCD, 0x0A)        # its handler sends the master EOI
    b.ins("IRET", 0xCF)
    b.label("int75")                    # IRQ 13, coprocessor: clear the busy latch, EOI both, NMI handler
    b.ins("PUSH AX", 0x50)
    b.ins("MOV AL,00h", 0xB0, 0x00)
    b.ins("OUT F0h,AL", 0xE6, 0xF0)
    b.ins("MOV AL,20h", 0xB0, 0x20)
    b.ins("OUT A0h,AL", 0xE6, 0xA0)
    b.ins("OUT 20h,AL", 0xE6, 0x20)
    b.ins("POP AX", 0x58)
    b.ins("INT 02h", 0xCD, 0x02)
    b.ins("IRET", 0xCF)
    b.label("eoi_slave")                # IRQ 10-12, 14, 15 without a handler: EOI to both PICs
    b.ins("PUSH AX", 0x50)
    b.ins("MOV AL,20h", 0xB0, 0x20)
    b.ins("OUT A0h,AL", 0xE6, 0xA0)
    b.ins("OUT 20h,AL", 0xE6, 0x20)
    b.ins("POP AX", 0x58)
    b.ins("IRET", 0xCF)
    b.label("eoi_master")               # INT 0Ah (IRQ 2 / redirected IRQ 9) without a handler: master EOI
    b.ins("PUSH AX", 0x50)
    b.ins("MOV AL,20h", 0xB0, 0x20)
    b.ins("OUT 20h,AL", 0xE6, 0x20)
    b.ins("POP AX", 0x58)
    b.ins("IRET", 0xCF)
    blobs.append(b)

    # ---- 8x8 ROM font: glyphs 00h-7Fh at F000:FA6E (IBM CGA address) ----
    b = Blob("font8", FONT8_ORG)
    glyphs = read_font8()
    for ch in range(128):
        b.data("glyph %02X" % ch, glyphs[ch])
    blobs.append(b)

    # ---- place everything ----
    rom = bytearray([0xFF] * ROM_SIZE)
    used = [None] * ROM_SIZE
    for blob in blobs:
        code = blob.assemble()
        for i, byte in enumerate(code):
            a = blob.org + i
            if a >= ROM_SIZE - 1:
                raise ValueError("%s runs past FFFEh" % blob.name)
            if used[a] is not None:
                raise ValueError("%s overlaps %s at %04Xh" % (blob.name, used[a], a))
            used[a] = blob.name
            rom[a] = byte
    rom[ROM_SIZE - 1] = (-sum(rom[:ROM_SIZE - 1])) & 0xFF   # bytes sum to 0 mod 256, as on IBM ROMs
    assert sum(rom) & 0xFF == 0

    def addr_of(blob_name, lab):
        for blob in blobs:
            if blob.name == blob_name:
                return blob.labels[lab] if lab else blob.org
        raise KeyError(blob_name)

    table = []
    for lab, blob, fn in entries:
        off = blob.labels[lab]
        assert rom[off] == 0xE6 and rom[off + 1] == 0xEE
        table.append((off, fn))
    table.sort()
    assert sorted(fn for _, fn in table) == sorted(FUNCTIONS), "every function needs exactly one entry"

    offsets = {
        "RESET": addr_of("reset", None),
        "RESET_VECTOR": 0xFFF0,
        "INT08": addr_of("int08", None),
        "INT09": addr_of("int09", None),
        "INT10": addr_of("int10", None),
        "INT11": addr_of("int11", None),
        "INT12": addr_of("int12", None),
        "INT13": addr_of("int13", None),
        "INT14": addr_of("int14", None),
        "INT15": addr_of("int15", None),
        "INT16": addr_of("int16", None),
        "INT17": addr_of("int17", None),
        "INT19": addr_of("int19", None),
        "INT18": addr_of("int19", "int18"),
        "INT1A": addr_of("int1a", None),
        "INT05": addr_of("dummy", "int05"),
        "DUMMY_IRET": addr_of("dummy", "dummy_iret"),
        "DISKETTE_PARMS": addr_of("diskette_parms", None),
        "DPT_1200K": addr_of("diskette_types", "dpt_1200k"),
        "DPT_720K": addr_of("diskette_types", "dpt_720k"),
        "DPT_1440K": addr_of("diskette_types", "dpt_1440k"),
        "DPT_2880K": addr_of("diskette_types", "dpt_2880k"),
        "VIDEO_PARMS": addr_of("video_parms", None),
        "VIDEO_REGEN_LEN": addr_of("video_parms", None) + 64,
        "VIDEO_COLUMNS": addr_of("video_parms", None) + 72,
        "VIDEO_MODE_SET": addr_of("video_parms", None) + 80,
        "FONT8": addr_of("font8", None),
        "POST_LOOP": addr_of("post", None),
        "KBD_CALLBACK": addr_of("int09", "cb_kbd"),
        "INT16_CALLBACK": addr_of("int16", "cb_int16"),
        "CONFIG_TABLE": addr_of("int19", "config_table"),
        "INT70": addr_of("at_irq", "int70"),
        "INT71": addr_of("at_irq", "int71"),
        "INT75": addr_of("at_irq", "int75"),
        "EOI_SLAVE": addr_of("at_irq", "eoi_slave"),
        "EOI_MASTER": addr_of("at_irq", "eoi_master"),
    }

    # IVT template: everything -> dummy IRET, then the BIOS vectors. INT 1Fh (graphics font 80h-FFh) = 0000:0000.
    ivt = [(ROM_SEG, offsets["DUMMY_IRET"])] * 256
    for vec, key in [(0x05, "INT05"), (0x08, "INT08"), (0x09, "INT09"), (0x10, "INT10"), (0x11, "INT11"),
                     (0x12, "INT12"), (0x13, "INT13"), (0x14, "INT14"), (0x15, "INT15"), (0x16, "INT16"),
                     (0x17, "INT17"), (0x18, "INT18"), (0x19, "INT19"), (0x1A, "INT1A"), (0x1D, "VIDEO_PARMS"),
                     (0x1E, "DISKETTE_PARMS")]:
        ivt[vec] = (ROM_SEG, offsets[key])
    ivt[0x1F] = (0, 0)
    for vec, key in [(0x0A, "EOI_MASTER"), (0x70, "INT70"), (0x71, "INT71"), (0x72, "EOI_SLAVE"),
                     (0x73, "EOI_SLAVE"), (0x74, "EOI_SLAVE"), (0x75, "INT75"), (0x76, "EOI_SLAVE"),
                     (0x77, "EOI_SLAVE")]:
        ivt[vec] = (ROM_SEG, offsets[key])
    return rom, blobs, table, offsets, ivt


def emit_h(path, table, offsets):
    lines = []
    lines.append("/* rp2atu/bios_rom.h - GENERATED by tools/mkbios.py --at, do not edit. BIOS ROM layout. */")
    lines.append("#ifndef RP2ATU_BIOS_ROM_H")
    lines.append("#define RP2ATU_BIOS_ROM_H")
    lines.append("")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("#define BIOS_ROM_SEG 0x%04Xu" % ROM_SEG)
    for key, off in offsets.items():
        lines.append("#define BIOS_OFF_%s 0x%04Xu" % (key, off))
    lines.append("")
    lines.append("/* C callback functions, reached through OUT EEh,AL at the offsets in rp2at_bios_entries. */")
    lines.append("enum bios_fn {")
    for i, fn in enumerate(FUNCTIONS):
        lines.append("    BIOS_FN_%s = %d," % (fn, i))
    lines.append("    BIOS_FN_COUNT = %d" % len(FUNCTIONS))
    lines.append("};")
    lines.append("")
    lines.append("typedef struct {")
    lines.append("    uint16_t off; /* ROM offset of the OUT EEh,AL instruction (segment F000h) */")
    lines.append("    uint8_t fn;   /* enum bios_fn */")
    lines.append("} bios_rom_entry_t;")
    lines.append("")
    lines.append("#define BIOS_ROM_ENTRY_COUNT %du" % len(table))
    lines.append("extern const bios_rom_entry_t rp2at_bios_entries[BIOS_ROM_ENTRY_COUNT]; /* sorted by off */")
    lines.append("/* Interrupt vector table template: segment << 16 | offset for all 256 vectors. */")
    lines.append("extern const uint32_t rp2at_bios_ivt[256];")
    lines.append("/* The 64 KB ROM image at F000:0000 (also at FF0000h and EF0000h, see rp2atu/machine.h). */")
    lines.append("extern const uint8_t rp2at_bios_rom[65536];")
    lines.append("")
    lines.append("#endif")
    with open(path, "w", newline="") as f:
        f.write("\n".join(lines) + "\n")


def emit_c(path, rom, blobs, table, ivt):
    lines = []
    lines.append("/* bios_rom.c - GENERATED by tools/mkbios.py --at, do not edit. 64 KB BIOS ROM image (F000:0000) and")
    lines.append(" * its callback entry table. Listing of the code (offset, bytes, mnemonic):")
    for blob in blobs:
        if not any(it[0] in ("ins", "jmp8") for it in blob.items):
            continue
        lines.append(" *")
        lines.append(" * %s:" % blob.name)
        for a, code, text in blob.listing:
            if a:
                lines.append(" *   %s  %-20s %s" % (a, code, text))
            else:
                lines.append(" *   %s" % text)
    lines.append(" */")
    lines.append('#include "rp2atu/bios_rom.h"')
    lines.append("")
    lines.append("const bios_rom_entry_t rp2at_bios_entries[BIOS_ROM_ENTRY_COUNT] = {")
    for off, fn in table:
        lines.append("    {0x%04Xu, BIOS_FN_%s}," % (off, fn))
    lines.append("};")
    lines.append("")
    lines.append("const uint32_t rp2at_bios_ivt[256] = {")
    for i in range(0, 256, 4):
        lines.append("    " + " ".join("0x%04X%04Xu," % ivt[j] for j in range(i, i + 4)))
    lines.append("};")
    lines.append("")
    lines.append("const uint8_t rp2at_bios_rom[65536] = {")
    for i in range(0, ROM_SIZE, 16):
        lines.append("    " + " ".join("0x%02X," % x for x in rom[i:i + 16]))
    lines.append("};")
    with open(path, "w", newline="") as f:
        f.write("\n".join(lines) + "\n")


def self_test():
    """The self-check must reject a wrong encoding, a wrong length and a wrong mnemonic."""
    for text, code in [("MOV AL,20h", [0xB0, 0x21]), ("OUT 20h,AL", [0xE6, 0x20, 0x00]), ("CLI", [0xFB]),
                       ("INC WORD [006Ch]", [0xFF, 0x06, 0x6E, 0x00])]:
        bad = Blob("self_test", 0)
        bad.ins(text, *code)
        try:
            bad.assemble()
        except ValueError:
            continue
        raise AssertionError("self-check accepted '%s' = %s" % (text, code))


def main():
    self_test()
    args = sys.argv[1:]
    if len(args) != 3 or args[0] != "--at":
        sys.stderr.write("usage: mkbios.py --at <out_c> <out_h>\n")
        return 2
    rom, blobs, table, offsets, ivt = build()
    emit_h(args[2], table, offsets)
    emit_c(args[1], rom, blobs, table, ivt)
    return 0


if __name__ == "__main__":
    sys.exit(main())
