"""hexfile.py - tiny file helper for the runner ctests (rp2at-uart U2 task 3: the --settings file; U3 task 4: NOR images).

    py tools/hexfile.py write FILE HEX     write the bytes HEX (e.g. 52324155...) to FILE
    py tools/hexfile.py check FILE HEX     exit 0 if FILE holds exactly the bytes HEX, else print both and exit 1
    py tools/hexfile.py absent FILE        exit 0 if FILE does not exist
    py tools/hexfile.py norfill FILE MB blank|foreign
                                           write a raw NOR image of MB megabytes: blank = all FFh, foreign = a fixed
                                           pseudo-random content without a C: header (a used chip)
    py tools/hexfile.py norcheck FILE MB blank|foreign
                                           exit 0 if FILE still holds exactly that content (nothing was written)
    py tools/hexfile.py norerased FILE MB  exit 0 if FILE is a C: store after "Erase C:": the header "R2AUHDD" in
                                           sector 0 and every byte from the data area (11000h) on FFh
    py tools/hexfile.py bversion IN OUT N  (U5 task 3) copy the drive B: region image IN (--bflash, 768 KB) to OUT with
                                           the version field of its "R2AUFDB" header set to N (CRC recomputed) - a
                                           B: of another format ("incompatible format")
    py tools/hexfile.py bheader FILE N     exit 0 if FILE has a valid "R2AUFDB" header of version N
"""
import os
import random
import struct
import sys
import zlib

DATA_BASE = 0x11000
B_SIZE = 0xC0000         # the B: region (include/rp2atu/flash_layout.h)
B_MAGIC = b'R2AUFDB\0'   # hdd_nor_hdr_t: magic[8], version u32, ...; crc u32 at 60 = CRC-32 of bytes 0..59
B_CRC_OFF = 60


def nor_content(mb, kind):
    size = mb << 20
    if kind == 'blank':
        return b'\xff' * size
    if kind == 'foreign':  # the same bytes for norfill and norcheck (same seed, same interpreter)
        return random.Random(20261220).randbytes(size)
    raise ValueError(kind)


def read(path):
    try:
        with open(path, 'rb') as f:
            return f.read()
    except OSError as e:
        print(f'hexfile: {path}: {e}')
        return None


def main(argv):
    if len(argv) == 4 and argv[1] == 'write':
        with open(argv[2], 'wb') as f:
            f.write(bytes.fromhex(argv[3]))
        return 0
    if len(argv) == 4 and argv[1] == 'check':
        want = bytes.fromhex(argv[3])
        got = read(argv[2])
        if got is None:
            return 1
        if got != want:
            print(f'hexfile: {argv[2]}: {got.hex()}, expected {want.hex()}')
            return 1
        return 0
    if len(argv) == 3 and argv[1] == 'absent':
        if os.path.exists(argv[2]):
            print(f'hexfile: {argv[2]} exists')
            return 1
        return 0
    if len(argv) == 5 and argv[1] in ('norfill', 'norcheck') and argv[4] in ('blank', 'foreign'):
        want = nor_content(int(argv[3]), argv[4])
        if argv[1] == 'norfill':
            with open(argv[2], 'wb') as f:
                f.write(want)
            return 0
        got = read(argv[2])
        if got is None:
            return 1
        if got != want:
            diff = next((i for i in range(min(len(got), len(want))) if got[i] != want[i]), min(len(got), len(want)))
            print(f'hexfile: {argv[2]}: differs from the {argv[4]} image at {diff:#x} (size {len(got)})')
            return 1
        print(f'hexfile: {argv[2]}: unchanged ({argv[4]})')
        return 0
    if len(argv) == 4 and argv[1] == 'norerased':
        got = read(argv[2])
        if got is None:
            return 1
        if len(got) != int(argv[3]) << 20:
            print(f'hexfile: {argv[2]}: size {len(got)}')
            return 1
        if got[:8] != b'R2AUHDD\x00':
            print(f'hexfile: {argv[2]}: no C: header ({got[:8].hex()})')
            return 1
        rest = got[DATA_BASE:]
        if rest.count(0xFF) != len(rest):
            bad = next(i for i, b in enumerate(rest) if b != 0xFF)
            print(f'hexfile: {argv[2]}: byte {DATA_BASE + bad:#x} is {rest[bad]:#04x}, not erased')
            return 1
        print(f'hexfile: {argv[2]}: header ok, data area erased')
        return 0
    if len(argv) == 5 and argv[1] == 'bversion' and argv[4].isdigit():
        img = read(argv[2])
        if img is None or len(img) != B_SIZE or img[:8] != B_MAGIC:
            print(f'hexfile: {argv[2]}: not a B: region image with a header')
            return 1
        img = bytearray(img)
        struct.pack_into('<I', img, 8, int(argv[4]))
        struct.pack_into('<I', img, B_CRC_OFF, zlib.crc32(bytes(img[:B_CRC_OFF])))
        with open(argv[3], 'wb') as f:
            f.write(img)
        return 0
    if len(argv) == 4 and argv[1] == 'bheader' and argv[3].isdigit():
        img = read(argv[2])
        if img is None or len(img) != B_SIZE or img[:8] != B_MAGIC:
            print(f'hexfile: {argv[2]}: not a B: region image with a header')
            return 1
        version, = struct.unpack_from('<I', img, 8)
        crc, = struct.unpack_from('<I', img, B_CRC_OFF)
        if crc != zlib.crc32(img[:B_CRC_OFF]) or version != int(argv[3]):
            print(f'hexfile: {argv[2]}: header version {version}, CRC {"ok" if crc == zlib.crc32(img[:B_CRC_OFF]) else "bad"}')
            return 1
        print(f'hexfile: {argv[2]}: B: header version {version}')
        return 0
    print(__doc__)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv))
