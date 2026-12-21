"""fdextract.py - copy single files out of the FreeDOS 1.4 floppy edition (U2b task 1; self-contained, handles
streams that cross a volume file).

usage: py fdextract.py <freedos_144m_dir> <out_dir> NAME ...
       py fdextract.py -h | --help

  <freedos_144m_dir>  the FreeDOS 1.4 floppy edition, 1.44 MB disks: x86BOOT.img and the install disks
                      x86DSK01.img ... x86DSK06.img; only read
  <out_dir>           created if missing; every NAME is written there under its 8.3 file name
  NAME                a file of the boot disk (path, e.g. FREEDOS\\BIN\\FC.EXE) or, if the boot disk has no such file,
                      a file of the install disks' package archive (e.g. CHKDSK.EXE; the name must be unique there)

The install disks hold the packages as one "File Slicer" archive (FREEDOS.SAF, FREEDOS.001, ... spread over
x86DSK01-06.img). Every file of a package is stored as its name, a zero byte and a gzip stream, so a file is found by its
name and unpacked with zlib. A stream that does not end in its volume file continues in the next one: that volume
repeats the file's entry, the name and a zero byte, then the rest of the stream follows (no second gzip header). The
stream's part in the first volume ends right before the volume's end mark (two zero bytes and one non-zero byte, then
only zero bytes up to the end of the volume file). The gzip CRC-32 and length are checked by zlib, so a wrongly joined
stream is an error, never silently bad data. The archive is not changed.

Exit codes: 0 ok, 1 error (a file not found), 2 usage, 77 a FreeDOS disk image is missing (ctest SKIP_RETURN_CODE).
"""
import os
import re
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fat12  # noqa: E402

BOOT_DISK = "x86BOOT.img"
INSTALL_DISKS = ["x86DSK%02d.img" % i for i in range(1, 7)]


class ExtractError(Exception):
    pass


def missing_disks(disk_dir):
    """The names of the FreeDOS disk images (boot + install disks) missing in disk_dir."""
    return [d for d in [BOOT_DISK] + INSTALL_DISKS if not os.path.isfile(os.path.join(disk_dir, d))]


def _vol_key(name):
    ext = name.rsplit(".", 1)[-1]
    return (0, 0) if ext == "SAF" else (1, int(ext)) if ext.isdigit() else (2, ext)


def volumes(disk_dir):
    """[(name, data), ...] of every slicer volume file (FREEDOS.*) on the install disks, in archive order (SAF first)."""
    vols = []
    for disk in INSTALL_DISKS:
        with open(os.path.join(disk_dir, disk), "rb") as f:
            fs = fat12.Fat12(f.read())
        for name, attr, _first, _size in fs.entries():
            if not attr & 0x18 and name.startswith("FREEDOS."):
                vols.append((name, fs.read_file(name)))
    vols.sort(key=lambda v: _vol_key(v[0]))
    return vols


def _data_end(vol):
    """The end of the stream data in a volume file: before its end mark (00 00 xx, then only zero bytes)."""
    end = len(vol.rstrip(b"\0"))
    if end < 3 or vol[end - 3:end - 1] != b"\0\0":
        raise ExtractError("volume file without the expected end mark")
    return end - 3


def _name_matches(data, pos):
    """The name found at pos is a whole name (not the tail of a longer name)."""
    return pos == 0 or data[pos - 1] in (0, ord("\\"))


def _continuation(vol, name):
    """The offset of the continued stream of name in the next volume file (after "NAME\\0")."""
    for m in re.finditer(re.escape(name.encode()) + b"\x00", vol):
        if _name_matches(vol, m.start()) and vol[m.end():m.end() + 2] != b"\x1f\x8b":
            return m.end()
    raise ExtractError("%s: no continuation in the next volume file" % name)


def _unpack(vols, index, start, name):
    """The unpacked gzip stream starting at offset start of volume index; follows it into the next volume file."""
    vol_name, data = vols[index]
    d = zlib.decompressobj(16 + zlib.MAX_WBITS)
    try:
        out = d.decompress(data[start:])
        if d.eof:
            return out
    except zlib.error:
        pass                    # the end mark of the volume read as stream data: try the continuation below
    try:
        d = zlib.decompressobj(16 + zlib.MAX_WBITS)
        out = d.decompress(data[start:_data_end(data)])
        if d.eof:
            raise ExtractError("%s in %s: stream ends before the end mark" % (name, vol_name))
        if index + 1 >= len(vols):
            raise ExtractError("%s: stream continues after the last volume file" % name)
        vol_name, data = vols[index + 1]
        out += d.decompress(data[_continuation(data, name):])
        if not d.eof:
            raise ExtractError("%s: stream crosses more than two volume files (not supported)" % name)
        return out
    except zlib.error as e:
        raise ExtractError("%s in %s: %s" % (name, vol_name, e))


def extract_all(vols, name):
    """Every unpacked file called name (8.3, upper case) in the slicer archive, in archive order."""
    found = []
    pattern = re.compile(re.escape(name.encode()) + b"\x00\x1f\x8b")
    for index, (_vol, data) in enumerate(vols):
        for m in pattern.finditer(data):
            if _name_matches(data, m.start()):
                found.append(_unpack(vols, index, m.end() - 2, name))
    return found


def extract(vols, name):
    """The unpacked file name from the slicer archive (exactly one match)."""
    found = extract_all(vols, name)
    if len(found) != 1:
        raise ExtractError("%s: %d matches in the slicer archive, expected 1" % (name, len(found)))
    return found[0]


class FreeDos:
    """The FreeDOS 1.4 floppy edition in disk_dir: files of the boot disk and of the package archive."""

    def __init__(self, disk_dir):
        with open(os.path.join(disk_dir, BOOT_DISK), "rb") as f:
            self.boot_img = f.read()
        self.boot = fat12.Fat12(self.boot_img)
        self.disk_dir = disk_dir
        self._vols = None

    def vols(self):
        if self._vols is None:
            self._vols = volumes(self.disk_dir)
        return self._vols

    def boot_file(self, path):
        """A file of the boot disk, None if missing."""
        r = self.boot.find(path)
        if r is None or r[0] & 0x18:
            return None
        return self.boot.read_file(path)

    def get(self, name):
        """name from the boot disk (path) or, if missing there, from the archive (by its 8.3 name)."""
        data = self.boot_file(name)
        if data is not None:
            return data
        return extract(self.vols(), name.replace("/", "\\").split("\\")[-1].upper())


def main(argv):
    if "-h" in argv[1:] or "--help" in argv[1:]:
        print(__doc__)
        return 0
    if len(argv) < 4 or any(a.startswith("-") for a in argv[1:]):
        print(__doc__)
        return 2
    disk_dir, out_dir, names = argv[1], argv[2], argv[3:]
    missing = missing_disks(disk_dir)
    if missing:
        print("SKIP: missing %s in %s" % (", ".join(missing), disk_dir))
        return 77
    fd = FreeDos(disk_dir)
    os.makedirs(out_dir, exist_ok=True)
    for name in names:
        try:
            data = fd.get(name)
        except ExtractError as e:
            print("fdextract: %s" % e)
            return 1
        out = os.path.join(out_dir, name.replace("/", "\\").split("\\")[-1].upper())
        with open(out, "wb") as f:
            f.write(data)
        print("%s: %d bytes" % (out, len(data)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
