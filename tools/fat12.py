"""fat12.py - minimal FAT12 floppy image reader/writer.

Reads files from any directory of a FAT12 image (8.3 names, no long names), adds or deletes files in the root or a
subdirectory and creates subdirectories (a full subdirectory grows by one cluster). Used by mktestdisk.py to read the
FreeDOS boot disk and to fill the image made by mkfloppy.py. Library only; run directly it lists a directory:

usage: py fat12.py <image> [DIR\\SUBDIR]
       py fat12.py add <image> <out> <NAME> <src> [<NAME> <src>]...
       py fat12.py cmp <image1> <PATH1> <image2> <PATH2>
       py fat12.py -h | --help

add (U5 task 5) writes a copy of image to out after these steps, in order, in the root directory: <src> = a file
(its data), "text:<text>" ("\\n" written as CR LF), "random:<bytes>" (reproducible pseudo-random data seeded by
NAME) or "-" (delete NAME - adding a big file after deleting a small one in front of others fragments it); cmp exits
0 when PATH1 in image1 and PATH2 in image2 hold the same bytes, else 1. The image name must not start with "-" (that
would be an unknown option) nor be "add" or "cmp".
"""
import struct
import sys
import time


def _raw_name(name):
    base, _, ext = name.upper().partition(".")
    if not base or len(base) > 8 or len(ext) > 3:
        raise ValueError("not an 8.3 name: %r" % name)
    return base.ljust(8).encode("ascii") + ext.ljust(3).encode("ascii")


def dos_datetime(t):
    """(date, time) in FAT directory format for a POSIX timestamp (local time, 1980..2107)."""
    lt = time.localtime(t)
    year = min(max(lt.tm_year, 1980), 2107)
    date = (year - 1980) << 9 | lt.tm_mon << 5 | lt.tm_mday
    tod = lt.tm_hour << 11 | lt.tm_min << 5 | lt.tm_sec // 2
    return date, tod


class Fat12:
    # FAT entry values: end of chain written / smallest value ending a chain (a FAT16 subclass would override them)
    EOC = 0xFFF
    EOC_MIN = 0xFF8

    def __init__(self, data):
        self.img = bytearray(data)
        (self.bps, self.spc, self.rsv, self.nfats, self.nroot, total, self.media, self.spf) = \
            struct.unpack_from("<HBHBHHBH", self.img, 11)
        self.total = total or struct.unpack_from("<I", self.img, 32)[0]
        self._free_hint = 2
        self.fat_off = self.rsv * self.bps
        self.root_off = (self.rsv + self.nfats * self.spf) * self.bps
        self.data_sec = self.rsv + self.nfats * self.spf + (self.nroot * 32 + self.bps - 1) // self.bps
        self.nclusters = (self.total - self.data_sec) // self.spc
        if self.bps != 512 or self.spc == 0 or not self._cluster_count_ok():
            raise ValueError("not a %s image with 512-byte sectors" % type(self).__name__.upper())

    def _cluster_count_ok(self):
        return self.nclusters < 4085

    def bytes(self):
        return bytes(self.img)

    def _fat_get(self, n):
        off = self.fat_off + n * 3 // 2
        v = self.img[off] | self.img[off + 1] << 8
        return v >> 4 if n & 1 else v & 0xFFF

    def _fat_set(self, n, val):
        for f in range(self.nfats):
            off = self.fat_off + f * self.spf * self.bps + n * 3 // 2
            v = self.img[off] | self.img[off + 1] << 8
            v = (v & 0x000F) | (val << 4) if n & 1 else (v & 0xF000) | val
            self.img[off] = v & 0xFF
            self.img[off + 1] = v >> 8

    def _cluster_off(self, n):
        return (self.data_sec + (n - 2) * self.spc) * self.bps

    def _chain(self, first):
        out = bytearray()
        n = first
        csize = self.spc * self.bps
        seen = 0
        while 2 <= n < self.EOC_MIN and seen <= self.nclusters:
            off = self._cluster_off(n)
            out += self.img[off:off + csize]
            n = self._fat_get(n)
            seen += 1
        return bytes(out)

    def entries(self, first=None):
        """Yields (name, attr, first cluster, size) of the root (first is None) or a subdirectory."""
        raw = self.img[self.root_off:self.root_off + self.nroot * 32] if first is None else self._chain(first)
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5 or e[11] == 0x0F:
                continue
            name = e[0:8].decode("latin-1").rstrip()
            ext = e[8:11].decode("latin-1").rstrip()
            yield (name + ("." + ext if ext else ""), e[11], struct.unpack_from("<H", e, 26)[0],
                   struct.unpack_from("<I", e, 28)[0])

    def find(self, path):
        """(attr, first cluster, size) of a file or directory, None if missing."""
        cur = None
        parts = path.upper().replace("/", "\\").strip("\\").split("\\")
        for i, part in enumerate(parts):
            for name, attr, first, size in self.entries(cur):
                if name == part:
                    if i == len(parts) - 1:
                        return attr, first, size
                    cur = first
                    break
            else:
                return None
        return None

    def read_file(self, path):
        r = self.find(path)
        if r is None or r[0] & 0x18:
            raise FileNotFoundError(path)
        return self._chain(r[1])[:r[2]]

    def _chain_clusters(self, first):
        """The cluster numbers of the chain starting at first."""
        out = []
        n = first
        while 2 <= n < self.EOC_MIN and len(out) <= self.nclusters:
            out.append(n)
            n = self._fat_get(n)
        return out

    def _dir_slots(self, parent):
        """Byte offsets of every 32-byte slot of the root (parent None) or the subdirectory at cluster parent."""
        if parent is None:
            return [self.root_off + i * 32 for i in range(self.nroot)]
        per = self.spc * self.bps // 32
        return [self._cluster_off(n) + i * 32 for n in self._chain_clusters(parent) for i in range(per)]

    def _split(self, path):
        """(first cluster of the parent directory or None for the root, 8.3 name) of path; the parent must exist."""
        parts = path.replace("/", "\\").strip("\\").split("\\")
        parent = None
        if len(parts) > 1:
            r = self.find("\\".join(parts[:-1]))
            if r is None or not r[0] & 0x10:
                raise FileNotFoundError("no such directory: %s" % "\\".join(parts[:-1]))
            parent = r[1]
        return parent, parts[-1]

    def _slot_of(self, parent, raw):
        for off in self._dir_slots(parent):
            if self.img[off] == 0:
                break
            if self.img[off] != 0xE5 and self.img[off:off + 11] == raw:
                return off
        return None

    def _root_slot(self, raw):
        return self._slot_of(None, raw)

    def _alloc_clusters(self, need):
        """need free clusters (from the start of the disk), chained and ended; their numbers."""
        # _free_hint: no cluster below it is free (keeps a big FAT16 disk with thousands of files fast)
        clusters = []
        n = self._free_hint
        while n < self.nclusters + 2 and len(clusters) < need:
            if self._fat_get(n) == 0:
                clusters.append(n)
            n += 1
        if len(clusters) < need:
            raise OSError("disk full")
        self._free_hint = n         # everything below n is in use now (taken before or just below)
        for i, n in enumerate(clusters):
            self._fat_set(n, clusters[i + 1] if i + 1 < len(clusters) else self.EOC)
        return clusters

    def _free_slot(self, parent):
        """A free slot in the directory; a full subdirectory grows by one zeroed cluster, a full root is an error."""
        for off in self._dir_slots(parent):
            if self.img[off] in (0x00, 0xE5):
                return off
        if parent is None:
            raise OSError("root directory full")
        last = self._chain_clusters(parent)[-1]
        n = self._alloc_clusters(1)[0]
        self._fat_set(last, n)
        off = self._cluster_off(n)
        self.img[off:off + self.spc * self.bps] = bytes(self.spc * self.bps)
        return off

    def _put_entry(self, slot, raw, attr, first, size, mtime):
        if isinstance(mtime, tuple):      # (date, time) already in FAT format (tree copies keep the original stamps)
            date, tod = mtime
        else:
            date, tod = dos_datetime(time.time() if mtime is None else mtime)
        e = bytearray(32)
        e[0:11] = raw
        e[11] = attr
        struct.pack_into("<HHHI", e, 22, tod, date, first, size)
        self.img[slot:slot + 32] = e

    def add_file(self, name, data, attr=0x20, mtime=None):
        """Adds a file to the root directory or, for a path "DIR\\NAME.EXT", to an existing subdirectory; data
        clusters are allocated from the start of the disk."""
        parent, base = self._split(name)
        raw = _raw_name(base)
        if self._slot_of(parent, raw) is not None:
            raise FileExistsError(name)
        slot = self._free_slot(parent)
        csize = self.spc * self.bps
        need = (len(data) + csize - 1) // csize
        clusters = self._alloc_clusters(need)
        for i, n in enumerate(clusters):
            off = self._cluster_off(n)
            self.img[off:off + csize] = data[i * csize:(i + 1) * csize].ljust(csize, b"\0")
        self._put_entry(slot, raw, attr, clusters[0] if clusters else 0, len(data), mtime)

    def make_dir(self, path, mtime=None):
        """Creates the subdirectory path (its parent must exist) with "." and ".."; returns its first cluster."""
        parent, base = self._split(path)
        raw = _raw_name(base)
        if self._slot_of(parent, raw) is not None:
            raise FileExistsError(path)
        slot = self._free_slot(parent)
        first = self._alloc_clusters(1)[0]
        off = self._cluster_off(first)
        self.img[off:off + self.spc * self.bps] = bytes(self.spc * self.bps)
        self._put_entry(off, b".          ", 0x10, first, 0, mtime)
        self._put_entry(off + 32, b"..         ", 0x10, parent or 0, 0, mtime)
        self._put_entry(slot, raw, 0x10, first, 0, mtime)
        return first

    def delete_file(self, name):
        """Deletes a file from the root directory or a subdirectory (frees its clusters)."""
        parent, base = self._split(name)
        off = self._slot_of(parent, _raw_name(base))
        if off is None:
            raise FileNotFoundError(name)
        n = struct.unpack_from("<H", self.img, off + 26)[0]
        while 2 <= n < self.EOC_MIN:
            nxt = self._fat_get(n)
            self._fat_set(n, 0)
            n = nxt
        self._free_hint = 2
        self.img[off] = 0xE5


def main(argv):
    if "-h" in argv[1:] or "--help" in argv[1:]:
        print(__doc__)
        return 0
    if len(argv) >= 6 and len(argv) % 2 == 0 and argv[1] == "add":
        with open(argv[2], "rb") as f:
            fs = Fat12(f.read())
        for name, src in zip(argv[4::2], argv[5::2]):
            if src == "-":
                fs.delete_file(name)
                continue
            if src.startswith("text:"):
                data = src[5:].replace("\\n", "\r\n").encode("latin-1")
            elif src.startswith("random:"):
                import random
                rnd = random.Random(name)
                data = bytes(rnd.getrandbits(8) for _ in range(int(src[7:])))
            else:
                with open(src, "rb") as f:
                    data = f.read()
            fs.add_file(name, data)
        with open(argv[3], "wb") as f:
            f.write(fs.bytes())
        return 0
    if len(argv) == 6 and argv[1] == "cmp":
        datas = []
        for img, path in ((argv[2], argv[3]), (argv[4], argv[5])):
            with open(img, "rb") as f:
                datas.append(Fat12(f.read()).read_file(path))
        if datas[0] != datas[1]:
            print("%s:%s (%d bytes) and %s:%s (%d bytes) differ" % (argv[2], argv[3], len(datas[0]), argv[4], argv[5],
                                                                  len(datas[1])))
            return 1
        print("%s: %d bytes, equal" % (argv[3], len(datas[0])))
        return 0
    if len(argv) not in (2, 3):
        print(__doc__)
        return 2
    if argv[1].startswith("-"):
        print("unknown option %s (image names must not start with '-'; -h for help)" % argv[1])
        return 2
    with open(argv[1], "rb") as f:
        fs = Fat12(f.read())
    first = None
    if len(argv) == 3:
        r = fs.find(argv[2])
        if r is None or not r[0] & 0x10:
            print("no such directory: %s" % argv[2])
            return 1
        first = r[1]
    for name, attr, _, size in fs.entries(first):
        print("%-12s %02X %8d" % (name, attr, size))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
