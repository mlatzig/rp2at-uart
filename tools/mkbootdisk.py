"""mkbootdisk.py - the RP2AT-UART boot floppy (U2b task 1): FreeDOS 1.4, a few FreeDOS tools, GW-BASIC and the own
BASIC programs on a 720 KB (or 1.44 MB) FAT12 floppy, embedded as A: in the interactive firmware rp2atu.

usage: py mkbootdisk.py <freedos_144m_dir> <gwbasic_exe> <out_img> [--kb 720|1440] [--files DIR] [--basic DIR]
                        [--license FILE] [--version X.Y.Z] [--max-used-kb N]
       py mkbootdisk.py -h | --help

  <freedos_144m_dir>  the FreeDOS 1.4 floppy edition, 1.44 MB disks: x86BOOT.img and the install disks
                      x86DSK01.img ... x86DSK06.img (package archive, read with tools/fdextract.py); only read
  <gwbasic_exe>       the GW-BASIC binary of TK Chia's release (MIT); only read. CMake takes GWBASICA.EXE (the variant
                      with the TIMER function); on the floppy it is always BASIC\\GWBASIC.EXE
  <out_img>           the new image (replaced if it exists)
  --kb N              floppy size: 720 (default) or 1440
  --files DIR         the floppy's own text files (default test/dos/bootdisk next to tools/): AUTOEXEC.BAT,
                      GWBASIC.BAT, README.TXT, SOURCES.TXT, GWBASIC.TXT
  --basic DIR         the BASIC programs: every *.BAS there goes to BASIC\\ (default test/dos/basic)
  --license FILE      the project's licence text, stored as LICENSE\\RP2ATU.TXT (default LICENSE of the repository)
  --version X.Y.Z     the firmware version (CMake passes the project version): README.TXT must hold the line
                      "Firmware version X.Y.Z", else error
  --max-used-kb N     error if the files take more than N KB of the floppy (default 600)

The image is a fresh FAT12 floppy (tools/mkfloppy.py) with the boot code of the FreeDOS boot disk (its BPB replaced by
the one of the chosen format, volume label RP2AT-UART) and:
  KERNEL.SYS    FreeDOS kernel, CONFIG block patched as mktestdisk.py --fast-kernel (no F5/F8 prompt)
  COMMAND.COM   FreeCOM (FREEDOS\\BIN of the boot disk)
  FDCONFIG.SYS  FILES=20, BUFFERS=10 (mktestdisk.py; no SHELL line: the kernel starts \\COMMAND.COM /P)
  AUTOEXEC.BAT  @ECHO OFF, PATH A:\\;A:\\BIN, the welcome text (from --files)
  GWBASIC.BAT   CD \\BASIC, GWBASIC.EXE, CD \\ - so LOAD "KLOTZ" finds the programs (from --files)
  README.TXT    a short guide (from --files)
  BIN\\         FORMAT.EXE, SYS.COM, FDISK.EXE, FDISK.INI, MEM.EXE (boot disk), EDIT.EXE, CHKDSK.EXE (packages EDIT and
                CHKDSK of the install disks; no help or language files)
  BASIC\\       GWBASIC.EXE and the *.BAS files
  LICENSE\\     COPYING (the GPL-2 text of the FreeDOS packages), GWBASIC.TXT (MIT), SOURCES.TXT, RP2ATU.TXT
                (the project's MIT licence, from --license; it covers FDCONFIG.SYS, AUTOEXEC.BAT, GWBASIC.BAT,
                README.TXT, SOURCES.TXT and the *.BAS files)
Text files are written with CR LF line ends (the repository keeps LF). All files get one fixed time stamp, so the
image only changes with its inputs. The FreeDOS and GW-BASIC binaries keep their licences; the image is a build
product only (build directory, never committed).

Exit codes: 0 ok, 1 error (a file missing, a bad text file, the floppy too full), 2 usage, 77 a source is missing
(FreeDOS disks or the GW-BASIC binary; ctest SKIP_RETURN_CODE).
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fat12  # noqa: E402
import fdextract  # noqa: E402
import mkfloppy  # noqa: E402
import mktestdisk  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_FILES = os.path.join(HERE, "..", "test", "dos", "bootdisk")
DEFAULT_BASIC = os.path.join(HERE, "..", "test", "dos", "basic")
DEFAULT_LICENSE = os.path.join(HERE, "..", "LICENSE")
LABEL = "RP2AT-UART"
SIZES = (720, 1440)
MAX_USED_KB = 600
STAMP = (((2026 - 1980) << 9) | (12 << 5) | 20, 12 << 11)     # 2026-12-20 12:00:00, FAT date/time

# (name in BIN\, place: a path on the boot disk or an 8.3 name in the package archive)
BIN_FILES = (
    ("FORMAT.EXE", "FREEDOS\\BIN\\FORMAT.EXE"),
    ("SYS.COM", "FREEDOS\\BIN\\SYS.COM"),
    ("FDISK.EXE", "FREEDOS\\BIN\\FDISK.EXE"),
    ("FDISK.INI", "FREEDOS\\BIN\\FDISK.INI"),
    ("MEM.EXE", "FREEDOS\\BIN\\MEM.EXE"),
    ("EDIT.EXE", "EDIT.EXE"),
    ("CHKDSK.EXE", "CHKDSK.EXE"),
)
ROOT_TEXT = ("AUTOEXEC.BAT", "GWBASIC.BAT", "README.TXT")
LICENSE_TEXT = ("GWBASIC.TXT", "SOURCES.TXT")
AUTOEXEC_PATH = b"PATH A:\\;A:\\BIN\r\n"
VERSION_LINE = b"Firmware version "
GPL2_HEAD = (b"GNU GENERAL PUBLIC LICENSE", b"Version 2, June 1991")


class BootdiskError(Exception):
    pass


def text_crlf(data, what):
    """data (bytes) as DOS text: ASCII (printable, tab, form feed), every line ended by CR LF."""
    lines = data.replace(b"\r\n", b"\n").split(b"\n")
    if lines and lines[-1] == b"":
        lines.pop()
    for line in lines:
        bad = [c for c in line if not (0x20 <= c < 0x7F or c in (0x09, 0x0C))]
        if bad:
            raise BootdiskError("%s: not plain ASCII text (byte %02Xh)" % (what, bad[0]))
    return b"".join(line + b"\r\n" for line in lines)


def readme_version(readme):
    """The X.Y.Z of README.TXT's line "Firmware version X.Y.Z" (bytes, LF or CR LF), or None. Only the first word
    after "Firmware version " counts, so the line may go on ("Firmware version 1.0.0 (first release)"); the same rule
    as the configure check in cmake/version.cmake."""
    for line in readme.replace(b"\r\n", b"\n").split(b"\n"):
        if line.startswith(VERSION_LINE):
            words = line[len(VERSION_LINE):].split()
            return words[0].decode("ascii") if words else ""
    return None


def gpl2_text(fd):
    """The GPL-2 text of the FreeDOS packages: the first COPYING file of the archive that is the GPL version 2."""
    for data in fdextract.extract_all(fd.vols(), "COPYING"):
        head = [line.strip() for line in data.replace(b"\r", b"").split(b"\n")[:6] if line.strip()]
        if tuple(head[:2]) == GPL2_HEAD:
            return data
    raise BootdiskError("no GPL version 2 COPYING file in the FreeDOS package archive")


def boot_sector(fd_boot_sector, kb):
    """The FreeDOS boot sector with the BPB (bytes 11..35) of the kb format and the volume label LABEL."""
    fresh = mkfloppy.make_image(kb, LABEL)
    sec = bytearray(fd_boot_sector)
    sec[11:36] = fresh[11:36]
    if sec[38] in (0x28, 0x29):
        sec[43:54] = LABEL.ljust(11).encode("ascii")
    return bytes(sec)


def read_dir_files(dirname, names, what):
    out = []
    for name in names:
        path = os.path.join(dirname, name)
        if not os.path.isfile(path):
            raise BootdiskError("missing %s (%s)" % (path, what))
        with open(path, "rb") as f:
            out.append((name, text_crlf(f.read(), name)))
    return out


def basic_files(dirname):
    """[(8.3 name, CR LF text)] of every *.BAS in dirname, sorted by name."""
    if not os.path.isdir(dirname):
        raise BootdiskError("missing BASIC directory %s" % dirname)
    out = []
    for name in sorted(os.listdir(dirname)):
        if name.upper().endswith(".BAS") and os.path.isfile(os.path.join(dirname, name)):
            fat12._raw_name(name)      # 8.3 check
            with open(os.path.join(dirname, name), "rb") as f:
                out.append((name.upper(), text_crlf(f.read(), name)))
    if not out:
        raise BootdiskError("no *.BAS file in %s" % dirname)
    return out


def make_bootdisk(fd, gwbasic, files_dir=DEFAULT_FILES, basic_dir=DEFAULT_BASIC, kb=720, license_file=DEFAULT_LICENSE,
                  version=None):
    """The boot floppy image (bytes) from the FreeDOS floppy edition fd (fdextract.FreeDos) and GWBASIC.EXE (bytes);
    license_file goes to LICENSE\\RP2ATU.TXT; version (if given) must be the one README.TXT names."""
    if kb not in SIZES:
        raise BootdiskError("unsupported size %d KB (720 or 1440)" % kb)
    if gwbasic[:2] != b"MZ":
        raise BootdiskError("GWBASIC.EXE is not an EXE file")
    img = bytearray(mkfloppy.make_image(kb, LABEL))
    img[0:512] = boot_sector(fd.boot_img[0:512], kb)
    fs = fat12.Fat12(img)
    # the volume label entry (first root slot, written by mkfloppy without a date) gets the stamp too: CHKDSK reports
    # "invalid last write date" otherwise
    struct.pack_into("<HH", fs.img, fs.root_off + 22, STAMP[1], STAMP[0])

    def get(place):
        try:
            data = fd.get(place)
        except fdextract.ExtractError as e:
            raise BootdiskError(str(e))
        return data

    kernel = mktestdisk.patch_kernel_config(get("KERNEL.SYS"))
    command = fd.boot_file("COMMAND.COM") or get("FREEDOS\\BIN\\COMMAND.COM")
    texts = dict(read_dir_files(files_dir, ROOT_TEXT + LICENSE_TEXT, "boot floppy text"))
    if AUTOEXEC_PATH not in texts["AUTOEXEC.BAT"]:
        raise BootdiskError("AUTOEXEC.BAT lacks the line PATH A:\\;A:\\BIN")
    if version is not None and readme_version(texts["README.TXT"]) != version:
        raise BootdiskError("README.TXT lacks the line \"%s%s\" (it names %s) - update test/dos/bootdisk/README.TXT"
                            % (VERSION_LINE.decode("ascii"), version, readme_version(texts["README.TXT"])))
    if not os.path.isfile(license_file):
        raise BootdiskError("missing %s (the project's licence, LICENSE\\RP2ATU.TXT)" % license_file)
    with open(license_file, "rb") as f:
        project_license = text_crlf(f.read(), "LICENSE")
    root = [("KERNEL.SYS", kernel), ("COMMAND.COM", command), ("FDCONFIG.SYS", mktestdisk.fdconfig())]
    root += [(n, texts[n]) for n in ROOT_TEXT]
    for name, data in root:
        fs.add_file(name, data, mtime=STAMP)
    for d in ("BIN", "BASIC", "LICENSE"):
        fs.make_dir(d, mtime=STAMP)
    for name, place in BIN_FILES:
        fs.add_file("BIN\\" + name, get(place), mtime=STAMP)
    fs.add_file("BASIC\\GWBASIC.EXE", gwbasic, mtime=STAMP)
    for name, data in basic_files(basic_dir):
        fs.add_file("BASIC\\" + name, data, mtime=STAMP)
    fs.add_file("LICENSE\\COPYING", text_crlf(gpl2_text(fd), "COPYING"), mtime=STAMP)
    for name in LICENSE_TEXT:
        fs.add_file("LICENSE\\" + name, texts[name], mtime=STAMP)
    fs.add_file("LICENSE\\RP2ATU.TXT", project_license, mtime=STAMP)
    return fs.bytes()


def listing(img):
    """Text lines: every file with its size, then the used and free space (bytes, KB)."""
    fs = fat12.Fat12(img)
    lines = []

    def walk(first, prefix):
        for name, attr, cl, size in fs.entries(first):
            if name in (".", "..") or attr & 0x08:
                continue
            if attr & 0x10:
                lines.append("%-24s <DIR>" % (prefix + name + "\\"))
                walk(cl, prefix + name + "\\")
            else:
                lines.append("%-24s %8d" % (prefix + name, size))
    walk(None, "")
    free = sum(1 for n in range(2, fs.nclusters + 2) if fs._fat_get(n) == 0) * fs.spc * fs.bps
    total = fs.nclusters * fs.spc * fs.bps
    lines.append("used %d bytes (%d KB), free %d bytes (%d KB) of %d bytes" %
                 (total - free, (total - free + 1023) // 1024, free, free // 1024, total))
    return lines, total - free


def main(argv):
    args = list(argv[1:])
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    opts = {"--kb": "720", "--files": DEFAULT_FILES, "--basic": DEFAULT_BASIC, "--max-used-kb": str(MAX_USED_KB),
            "--license": DEFAULT_LICENSE, "--version": None}
    for opt in list(opts):
        while opt in args:
            i = args.index(opt)
            if i + 1 >= len(args):
                print("%s needs a value" % opt)
                return 2
            opts[opt] = args[i + 1]
            del args[i:i + 2]
    if len(args) != 3 or any(a.startswith("-") for a in args):
        print(__doc__)
        return 2
    if not opts["--kb"].isdigit() or int(opts["--kb"]) not in SIZES or not opts["--max-used-kb"].isdigit():
        print("--kb must be 720 or 1440, --max-used-kb a number")
        return 2
    disk_dir, gwbasic_path, out = args
    missing = fdextract.missing_disks(disk_dir)
    if missing:
        print("SKIP: FreeDOS disk(s) %s not found in %s (run tools/fetch_third_party.py)"
              % (", ".join(missing), disk_dir))
        return 77
    if not os.path.isfile(gwbasic_path):
        print("SKIP: %s not found (run tools/fetch_third_party.py)" % gwbasic_path)
        return 77
    with open(gwbasic_path, "rb") as f:
        gwbasic = f.read()
    try:
        img = make_bootdisk(fdextract.FreeDos(disk_dir), gwbasic, opts["--files"], opts["--basic"],
                            int(opts["--kb"]), opts["--license"], opts["--version"])
        lines, used = listing(img)
        if used > int(opts["--max-used-kb"]) * 1024:
            raise BootdiskError("the files take %d bytes, more than %s KB" % (used, opts["--max-used-kb"]))
    except (BootdiskError, ValueError, OSError) as e:
        print("mkbootdisk: %s" % e)
        return 1
    with open(out, "wb") as f:
        f.write(img)
    print("%s (%d KB):" % (out, int(opts["--kb"])))
    for line in lines:
        print("  " + line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
