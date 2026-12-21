"""mkfloppy.py - creates an empty, DOS-formatted (FAT12) floppy image (used by
mktestdisk.py and runnable on its own for scratch disks for rp2atu_host).

usage: py mkfloppy.py <image> [360|720|1200|1440] [--label NAME]
       py mkfloppy.py -h | --help

The image name must not start with "-" (that would be an unknown option).

The image has a DOS 3.3-style boot sector (BPB of the standard format; the boot code only prints "Not a system
disk" and waits for a key, then INT 19h), two empty FATs and an empty root directory - what FORMAT leaves on a
non-system disk. Existing files are not overwritten.
"""
import os
import struct
import sys

# size KB -> (sectors per track, heads, cylinders, media byte, sectors per cluster, root entries, sectors per FAT)
FORMATS = {
    360: (9, 2, 40, 0xFD, 2, 112, 2),
    720: (9, 2, 80, 0xF9, 2, 112, 3),
    1200: (15, 2, 80, 0xF9, 1, 224, 7),
    1440: (18, 2, 80, 0xF0, 1, 224, 9),
}

# Boot code at 7C3Eh: print the message with INT 10h AH=0Eh, wait for a key, INT 19h.
MESSAGE = b"\r\nNot a system disk - press a key to retry\r\n\0"
CODE = bytes([
    0xFA,                    # CLI
    0x31, 0xC0,              # XOR AX,AX
    0x8E, 0xD8,              # MOV DS,AX
    0x8E, 0xD0,              # MOV SS,AX
    0xBC, 0x00, 0x7C,        # MOV SP,7C00h
    0xFB,                    # STI
    0xBE, 0x00, 0x00,        # MOV SI,msg (patched below)
    0xAC,                    # next: LODSB
    0x08, 0xC0,              # OR AL,AL
    0x74, 0x09,              # JZ done
    0xB4, 0x0E,              # MOV AH,0Eh
    0xBB, 0x07, 0x00,        # MOV BX,0007h
    0xCD, 0x10,              # INT 10h
    0xEB, 0xF2,              # JMP next
    0x31, 0xC0,              # done: XOR AX,AX
    0xCD, 0x16,              # INT 16h
    0xCD, 0x19,              # INT 19h
])


def make_image(size_kb, label):
    spt, heads, cyls, media, spc, root, spf = FORMATS[size_kb]
    total = spt * heads * cyls
    img = bytearray(total * 512)
    boot = bytearray(512)
    boot[0:3] = bytes([0xEB, 0x3C, 0x90])
    boot[3:11] = b"RP2ATU  "
    struct.pack_into("<HBHBHHBHHHII", boot, 11, 512, spc, 1, 2, root, total, media, spf, spt, heads, 0, 0)
    struct.pack_into("<BBBI", boot, 36, 0, 0, 0x29, 0x20261025)
    boot[43:54] = label.ljust(11)[:11].encode("ascii")
    boot[54:62] = b"FAT12   "
    code = bytearray(CODE)
    msg_addr = 0x7C3E + len(code)
    struct.pack_into("<H", code, 12, msg_addr)
    boot[0x3E:0x3E + len(code)] = code
    boot[0x3E + len(code):0x3E + len(code) + len(MESSAGE)] = MESSAGE
    boot[510:512] = b"\x55\xAA"
    img[0:512] = boot
    for fat in range(2):
        off = (1 + fat * spf) * 512
        img[off:off + 3] = bytes([media, 0xFF, 0xFF])
    if label.strip() != "NO NAME":
        root_off = (1 + 2 * spf) * 512
        entry = bytearray(32)
        entry[0:11] = label.ljust(11)[:11].encode("ascii")
        entry[11] = 0x08  # volume label
        img[root_off:root_off + 32] = entry
    return bytes(img)


def main(argv):
    args = [a for a in argv[1:]]
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    label = "NO NAME"
    if "--label" in args:
        i = args.index("--label")
        if i + 1 >= len(args):
            print("--label needs a name")
            return 2
        label = args[i + 1].upper()
        del args[i:i + 2]
        if not label or len(label) > 11 or any(not (0x20 < ord(c) < 0x7F) or c in '"*+,./:;<=>?[\\]|' for c in label):
            print("invalid label %r (1-11 ASCII characters, no blanks or \"*+,./:;<=>?[\\]|)" % label)
            return 2
    if not args or len(args) > 2:
        print(__doc__)
        return 2
    bad = [a for a in args if a.startswith("-")]
    if bad:
        print("unknown option %s (image names must not start with '-'; -h for help)" % bad[0])
        return 2
    path = args[0]
    size = int(args[1]) if len(args) == 2 and args[1].isdigit() else (1440 if len(args) == 1 else -1)
    if size not in FORMATS:
        print("unsupported size %d (360, 720, 1200, 1440)" % size)
        return 2
    if os.path.exists(path):
        print("%s exists, not overwritten" % path)
        return 1
    with open(path, "wb") as f:
        f.write(make_image(size, label))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
