"""mkrelease.py - the files of a release (docs/development.md, "Making a release"): the two UF2 files under their
release names, the archive with the source code and the licence texts of everything inside the firmware, and
SHA256SUMS.txt.

usage: python3 tools/mkrelease.py --version X.Y.Z --uf2 FILE --hwcheck FILE --bootdisk IMG --sources DIR --sdk DIR
                                  --out DIR [--repo DIR]
       python3 tools/mkrelease.py -h | --help
       (Windows: py instead of python3; normally run by the build target "release" or "dist", cmake/release.cmake)

  --version X.Y.Z  the firmware version (the names of the files)
  --uf2 FILE       the interactive firmware rp2atu.uf2 (with the boot floppy as drive A:)
  --hwcheck FILE   the hardware check firmware bench.uf2
  --bootdisk IMG   the boot floppy bootdisk.img that rp2atu.uf2 embeds (it must be inside the UF2)
  --sources DIR    the FreeDOS 1.4 package archives (tools/fetch_third_party.py --sources puts them into
                   third_party/freedos-sources)
  --sdk DIR        the Pico SDK the firmware was built with (LICENSE.TXT, lib/tinyusb/LICENSE, the printf licence)
  --out DIR        where the release files go (created; earlier release files there are replaced)
  --repo DIR       the repository (default: the parent of tools/)

What it writes to --out:
  rp2at-uart-<ver>.uf2                        the firmware rp2atu (copied unchanged)
  rp2at-uart-<ver>-hwcheck.uf2                the firmware bench (copied unchanged)
  rp2at-uart-<ver>-sources-and-licences.zip   see below
  SHA256SUMS.txt                              SHA-256 of the three files (sha256sum format)

The archive (all entries below the folder rp2at-uart-<ver>-sources-and-licences/):
  README.txt                what the archive is for, which file on drive A: comes from which package, the kernel change
  SOURCES.TXT               the floppy's LICENSE\\SOURCES.TXT
  freedos/<package>.zip     the FreeDOS 1.4 package archives with the source code (GPL-2 section 3(a)), unchanged, and
                            dfp100s.zip (D-Flat+ 1.0.0, the library source EDIT's package lacks), unchanged
  tools/                    the scripts that build the floppy and patch the kernel (mkbootdisk.py, mktestdisk.py and
                            the modules they use)
  licences/                 the licence texts of every part of the firmware (GPL-2, GW-BASIC MIT, Pico SDK BSD-3,
                            TinyUSB MIT, printf MIT, USB descriptors MIT (src/hw/usb_desc.c), newlib
                            (tools/licences/COPYING.NEWLIB), font CC BY-SA 4.0 + note, RP2AT-UART MIT + NOTICE)
  THIRD_PARTY_NOTICES.md    the repository's third-party notices
  SHA256SUMS.txt            SHA-256 of every other entry
The archive is reproducible: entries sorted by name, one fixed time stamp, fixed attributes and compression; the same
inputs give the same bytes.

Checks before anything is written (each failure stops with exit code 1): every package archive has the SHA-256 that
tools/fetch_third_party.py pins; every FreeDOS file on the boot floppy is byte for byte the file of its package
(KERNEL.SYS after the CONFIG patch of tools/mktestdisk.py); every other file on the floppy is one of the project's own
files or GW-BASIC with its pinned SHA-256; the boot floppy is inside rp2atu.uf2; both UF2 files are RP2040 UF2 files.
The input files are only read, never run.

Exit codes: 0 ok, 1 error, 2 usage.
"""
import hashlib
import io
import os
import struct
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fat12  # noqa: E402
import fetch_third_party  # noqa: E402
import mkbootdisk  # noqa: E402
import mktestdisk  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_REPO = os.path.normpath(os.path.join(HERE, ".."))

ZIP_TIME = (2026, 1, 1, 0, 0, 0)        # the fixed time stamp of every archive entry (reproducible archive)
NAME = "rp2at-uart"

# The FreeDOS files on drive A: and their packages: (path on A:, package archive, member, patched kernel).
# Members are compared without case (format.zip stores BIN/format.exe).
FLOPPY_FREEDOS = (
    ("KERNEL.SYS", "kernel.zip", "BIN/KERNL86.SYS", True),
    ("COMMAND.COM", "freecom.zip", "BIN/COMMAND.COM", False),
    ("BIN\\FORMAT.EXE", "format.zip", "BIN/FORMAT.EXE", False),
    ("BIN\\SYS.COM", "kernel.zip", "BIN/SYS.COM", False),
    ("BIN\\FDISK.EXE", "fdisk.zip", "BIN/FDISK.EXE", False),
    ("BIN\\FDISK.INI", "fdisk.zip", "BIN/FDISK.INI", False),
    ("BIN\\MEM.EXE", "mem.zip", "BIN/MEM.EXE", False),
    ("BIN\\EDIT.EXE", "edit.zip", "BIN/EDIT.EXE", False),
    ("BIN\\CHKDSK.EXE", "chkdsk.zip", "BIN/CHKDSK.EXE", False),
)
GWBASIC_ON_A = "BASIC\\GWBASIC.EXE"
# The project's own files on A: (written by tools/mkbootdisk.py from test/dos/bootdisk, test/dos/basic and LICENSE)
# and LICENCES_ON_A, which must be there (LICENSE\COPYING = the GPL-2 text of the kernel package)
LICENCES_ON_A = ("LICENSE\\COPYING", "LICENSE\\GWBASIC.TXT", "LICENSE\\SOURCES.TXT", "LICENSE\\RP2ATU.TXT")
OWN_ON_A = ("FDCONFIG.SYS", "AUTOEXEC.BAT", "GWBASIC.BAT", "README.TXT") + LICENCES_ON_A
GPL2_MEMBER = ("kernel.zip", "DOC/KERNEL/COPYING")
# Library sources that a package lacks, pinned in fetch_third_party.py next to the packages (not a file on A:):
# D-Flat+ 1.0.0, linked into EDIT
LIBRARY_SOURCES = ("dfp100s.zip",)
# The fields of the kernel's CONFIG block (tools/mktestdisk.py), by offset behind the size word
CONFIG_FIELDS = ("DLASORTBYDRIVENO", "INITDISKSHOWDRIVEASSIGNMENT", "SKIPCONFIGSECONDS", "FORCELBA",
                 "GLOBALENABLELBASUPPORT", "BOOTHARDDISKSECONDS")
FLOPPY_TOOLS = ("fat12.py", "fdextract.py", "mkbootdisk.py", "mkfloppy.py", "mktestdisk.py")
UF2_MAGIC = (0x0A324655, 0x9E5D5157, 0x0AB16F30)
UF2_FAMILY_RP2040 = 0xE48BFF56


class ReleaseError(Exception):
    pass


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read(path, what):
    if not os.path.isfile(path):
        raise ReleaseError("missing %s (%s)" % (path, what))
    with open(path, "rb") as f:
        return f.read()


def lf(data):
    """Text with LF line ends (the SDK's files are CR LF in some checkouts: the archive must not depend on that)."""
    return data.replace(b"\r\n", b"\n")


def source_pins():
    """{package archive name: {"url", "size", "sha256"}} from tools/fetch_third_party.py."""
    return {a["name"]: a for a in fetch_third_party.SOURCE_ARCHIVES}


def gwbasic_pin():
    """The SHA-256 of GWBASICA.EXE (the file stored on A: as BASIC\\GWBASIC.EXE) from tools/fetch_third_party.py."""
    for archive in fetch_third_party.ARCHIVES:
        for _member, dest, _size, digest in archive["extract"]:
            if dest.endswith("GWBASICA.EXE"):
                return digest
    raise ReleaseError("fetch_third_party.py pins no GWBASICA.EXE")


def load_packages(sources_dir, pins):
    """{name: bytes} of the package archives in sources_dir, each checked against its pinned SHA-256."""
    out = {}
    for name in sorted(pins):
        data = read(os.path.join(sources_dir, name), "FreeDOS package archive - run tools/fetch_third_party.py "
                                                     "--sources")
        if len(data) != pins[name]["size"] or sha256(data) != pins[name]["sha256"]:
            raise ReleaseError("%s: size or SHA-256 differs from the value pinned in tools/fetch_third_party.py"
                               % name)
        out[name] = data
    return out


def package_member(packages, package, member):
    """A member of a package archive (name compared without case), or ReleaseError."""
    z = zipfile.ZipFile(io.BytesIO(packages[package]))
    for info in z.infolist():
        if info.filename.upper() == member.upper():
            return z.read(info)
    raise ReleaseError("%s has no %s" % (package, member))


def package_version(packages, package):
    """The version line of the package's APPINFO/*.LSM, else of any *.LSM in it ("?" if none)."""
    z = zipfile.ZipFile(io.BytesIO(packages[package]))
    lsm = [i for i in z.infolist() if i.filename.upper().endswith(".LSM")]
    lsm.sort(key=lambda i: not i.filename.upper().startswith("APPINFO/"))
    for info in lsm:
        for line in z.read(info).decode("latin-1").splitlines():
            key, _, value = line.partition(":")
            if key.strip().lower() == "version":
                return value.strip()
    return "?"


def floppy_files(img):
    """{path on A: (upper case, backslashes): bytes} of every file of the FAT12 image (volume label skipped)."""
    fs = fat12.Fat12(img)
    out = {}

    def walk(first, prefix):
        for name, attr, cluster, _size in fs.entries(first):
            if name in (".", "..") or attr & 0x08:
                continue
            if attr & 0x10:
                walk(cluster, prefix + name + "\\")
            else:
                out[prefix + name] = fs.read_file(prefix + name)
    walk(None, "")
    return out


def kernel_change(original, patched):
    """The bytes the CONFIG patch changed: [(offset, field name, old, new)]."""
    if len(original) != len(patched):
        raise ReleaseError("KERNEL.SYS on A: has another size than the package's kernel")
    base = original.find(mktestdisk.CONFIG_SIG) + len(mktestdisk.CONFIG_SIG) + 2
    out = []
    for i in range(len(original)):
        if original[i] != patched[i]:
            k = i - base
            field = CONFIG_FIELDS[k] if 0 <= k < len(CONFIG_FIELDS) else "?"
            out.append((i, field, original[i], patched[i]))
    return out


def verify_floppy(img, packages, gwbasic_sha256):
    """Every file of the boot floppy has a known source. Returns the rows of the FreeDOS files:
    [(path on A:, size, SHA-256, package, member)] and the kernel change [(offset, field, old, new)]."""
    files = floppy_files(img)
    rows = []
    change = []
    for path, package, member, patched in FLOPPY_FREEDOS:
        if path not in files:
            raise ReleaseError("the boot floppy has no %s" % path)
        on_a = files.pop(path)
        orig = package_member(packages, package, member)
        want = mktestdisk.patch_kernel_config(orig) if patched else orig
        if want != on_a:
            raise ReleaseError("%s on the boot floppy differs from %s in %s%s" % (
                path, member, package, " (after the CONFIG patch)" if patched else ""))
        if patched:
            change = kernel_change(orig, on_a)
        rows.append((path, len(on_a), sha256(on_a), package, member))
    if GWBASIC_ON_A not in files:
        raise ReleaseError("the boot floppy has no %s" % GWBASIC_ON_A)
    if sha256(files.pop(GWBASIC_ON_A)) != gwbasic_sha256:
        raise ReleaseError("%s differs from the pinned GW-BASIC (GWBASICA.EXE)" % GWBASIC_ON_A)
    for path in LICENCES_ON_A:                   # the licence texts must travel with the programs (GPL-2 section 1)
        if path not in files:
            raise ReleaseError("the boot floppy has no %s (licence text)" % path)
    gpl = package_member(packages, *GPL2_MEMBER).replace(b"\r\n", b"\n")
    if files["LICENSE\\COPYING"].replace(b"\r\n", b"\n") != gpl:
        raise ReleaseError("LICENSE\\COPYING on the boot floppy is not the GPL-2 text of %s %s" % GPL2_MEMBER)
    for path in OWN_ON_A:
        files.pop(path, None)
    unknown = sorted(p for p in files if not (p.startswith("BASIC\\") and p.endswith(".BAS")))
    if unknown:
        raise ReleaseError("files on the boot floppy without a known source: %s" % ", ".join(unknown))
    return rows, change


def uf2_payload(data, what):
    """The flash bytes of a UF2 file (gaps filled with FFh) - checks the block magics and the RP2040 family."""
    if not data or len(data) % 512:
        raise ReleaseError("%s is not a UF2 file (size %d)" % (what, len(data)))
    blocks = {}
    for off in range(0, len(data), 512):
        m0, m1, flags, addr, size, _no, _count, family = struct.unpack_from("<8I", data, off)
        if (m0, m1, struct.unpack_from("<I", data, off + 508)[0]) != UF2_MAGIC:
            raise ReleaseError("%s: block %d is not a UF2 block" % (what, off // 512))
        if not flags & 0x2000 or family != UF2_FAMILY_RP2040:
            raise ReleaseError("%s: block %d is not for the RP2040" % (what, off // 512))
        if size > 476:
            raise ReleaseError("%s: block %d has a bad size" % (what, off // 512))
        blocks[addr] = data[off + 32:off + 32 + size]
    start = min(blocks)
    end = max(a + len(b) for a, b in blocks.items())
    flat = bytearray(b"\xff" * (end - start))
    for addr, chunk in blocks.items():
        flat[addr - start:addr - start + len(chunk)] = chunk
    return bytes(flat)


def change_date():
    """The date of the kernel change: the fixed file date of every file on the boot floppy (mkbootdisk.STAMP)."""
    date = mkbootdisk.STAMP[0]
    return "%04d-%02d-%02d" % (1980 + (date >> 9), (date >> 5) & 15, date & 31)


def readme_text(version, pins, packages, rows, change):
    """README.txt of the archive (ASCII, LF)."""
    out = []
    w = out.append
    w("RP2AT-UART %s - source code and licences of the third-party parts" % version)
    w("=" * len(out[0]))
    w("")
    w("This archive belongs to the release files of RP2AT-UART %s:" % version)
    w("  %s-%s.uf2           the firmware (boot floppy A: inside)" % (NAME, version))
    w("  %s-%s-hwcheck.uf2   the hardware check firmware" % (NAME, version))
    w("The firmware's own source code is the repository at the tag v%s (MIT licence, licences/)." % version)
    w("")
    w("The firmware rp2at-uart-%s.uf2 embeds a boot floppy (drive A:) with programs of FreeDOS 1.4 (GNU" % version)
    w("General Public License version 2) and GW-BASIC (MIT licence). As required by section 3(a) of the GPL")
    w("version 2, this archive holds the corresponding source code of the FreeDOS programs as FreeDOS")
    w("publishes it: the FreeDOS 1.4 package archives in freedos/, unchanged, as downloaded from the FreeDOS")
    w("repository. Each package holds the program files and their source code (SOURCE/...), its licence")
    w("information is in APPINFO/*.LSM. For EDIT the package lacks the source of the library it links;")
    w("see \"EDIT and the D-Flat+ library\" below.")
    w("")
    w("FreeDOS package archives (freedos/)")
    w("-----------------------------------")
    for name in sorted(pins):
        w("  %-12s version %s" % (name, package_version(packages, name)))
        w("               %s" % pins[name]["url"])
        w("               SHA-256 %s" % pins[name]["sha256"])
    w("")
    w("FreeDOS files on drive A: and their packages")
    w("--------------------------------------------")
    w("Every file below was compared byte for byte with the file of its package when this archive was made")
    w("(tools/mkrelease.py). KERNEL.SYS is the package's file with the change described below.")
    w("")
    w("  %-16s %7s  %-12s %-18s %s" % ("file on A:", "bytes", "package", "member", "SHA-256 on A:"))
    for path, size, digest, package, member in rows:
        w("  %-16s %7d  %-12s %-18s %s" % (path, size, package, member, digest))
    w("")
    w("The binaries come from the FreeDOS 1.4 floppy edition (FD14-FloppyEdition.zip, see SOURCES.TXT): the")
    w("boot disk and, for EDIT and CHKDSK, the package archive on its install disks. They are the same files")
    w("as in the packages above. The kernel package also holds SYS.COM; FDISK.INI comes from the FDISK package.")
    w("")
    w("EDIT and the D-Flat+ library")
    w("----------------------------")
    w("edit.zip holds the source of EDIT 0.9b itself, but its makefile (SOURCE/EDIT/EDIT.MAK) links the")
    w("D-Flat+ library (DFLATP*.LIB) and its tools library (DTOOL0*.LIB), whose source is not in the")
    w("package; the FreeDOS 1.4 repository has no package with it. This archive therefore adds")
    w("freedos/dfp100s.zip, D-Flat+ 1.0.0 from")
    w("https://www.ibiblio.org/pub/micro/pc-stuff/freedos/files/devel/libs/dflat/, the closest upstream")
    w("release of the library's source (unchanged; licence in its DOC/DFLATP/: GPL, or a special LGPL). It")
    w("holds the source of both libraries: DFLATP via the target dflatp and the DTOOL libraries via the")
    w("target dtoolslib of SOURCE/DFLATP/DFLATP.MAK. EDIT 0.9b is dated 2008-04-09 and D-Flat+ 1.0.0")
    w("2008-09-04, so the exact library version linked into EDIT 0.9b cannot be confirmed.")
    w("")
    w("The change to the FreeDOS kernel (GPL version 2, section 2(a))")
    w("--------------------------------------------------------------")
    w("KERNEL.SYS on drive A: is BIN/KERNL86.SYS of kernel.zip with a changed default in its built-in")
    w("configuration block (\"CONFIG\" followed by a size word and the fields, see kernel/kernel.asm in the")
    w("kernel source). The program code is not changed:")
    for off, field, old, new in change:
        w("  offset %05Xh  %-27s %02Xh -> %02Xh" % (off, field, old, new))
    w("SKIPCONFIGSECONDS = FFh (-1) turns off the F5/F8 prompt at boot (no 2 s wait); a BOOTHARDDISKSECONDS")
    w("field would be set to 0, the kernel of FreeDOS 1.4 has none. Changed by the RP2AT-UART project on")
    w("%s (the file date of KERNEL.SYS on A:) with the function patch_kernel_config() of" % change_date())
    w("tools/mktestdisk.py (in tools/ of this archive); tools/mkbootdisk.py builds the whole floppy from the")
    w("FreeDOS 1.4 floppy edition, GW-BASIC and the project's own files (repository, tag v%s," % version)
    w("test/dos/bootdisk/).")
    w("")
    w("GW-BASIC (BASIC\\GWBASIC.EXE on drive A:)")
    w("----------------------------------------")
    w("TK Chia's build of Microsoft's GW-BASIC source release, MIT licence (licences/GW-BASIC-MIT.txt).")
    w("Source code: https://codeberg.org/tkchia/GW-BASIC (release 20261005), see SOURCES.TXT.")
    w("The binary archive GWB26A05.ZIP contains no licence file, so licences/GW-BASIC-MIT.txt is the")
    w("project's test/dos/bootdisk/GWBASIC.TXT (on the floppy LICENSE\\GWBASIC.TXT): the MIT text of the")
    w("source's LICENSE (Copyright (c) Microsoft Corporation) plus the copyright line \"(C) Copyright")
    w("D. Spinellis, S. Gros, T.K. Chia 2020--2022\" that the source (OEM.ASM) and the program show.")
    w("")
    w("Other third-party parts of the firmware")
    w("---------------------------------------")
    w("  Raspberry Pi Pico SDK 2.3.1          BSD 3-Clause   licences/pico-sdk-LICENSE.TXT")
    w("  TinyUSB (part of the SDK)            MIT            licences/tinyusb-LICENSE.txt")
    w("  printf of the SDK (Marco Paland)     MIT            licences/pico-printf-MIT.txt")
    w("  USB descriptors (Raspberry Pi and    MIT            licences/usb-descriptors-MIT.txt")
    w("  Damien P. George, src/hw/usb_desc.c)")
    w("  C library (newlib) of the Arm GNU    BSD-style      licences/newlib-COPYING.NEWLIB")
    w("  Toolchain (libgcc: GCC Runtime       (several)")
    w("  Library Exception, no notice needed)")
    w("  8x8 font of the BIOS (VileR, The     CC BY-SA 4.0   licences/font-CC-BY-SA-4.0.txt,")
    w("  Ultimate Oldschool PC Font Pack)                    licences/font-NOTE.txt")
    w("  RP2AT-UART itself                    MIT            licences/rp2at-uart-LICENSE.txt,")
    w("                                                      licences/rp2at-uart-NOTICE.txt")
    w("THIRD_PARTY_NOTICES.md is the repository's list of all third-party material.")
    w("")
    w("Rebuilding the floppy")
    w("---------------------")
    w("The floppy itself is not built from this archive: tools/mkbootdisk.py needs the FreeDOS 1.4 floppy")
    w("edition (FD14-FloppyEdition.zip) and GW-BASIC (GWB26A05.ZIP), which tools/fetch_third_party.py of")
    w("the repository (tag v%s) downloads and verifies (URLs and SHA-256 in SOURCES.TXT). Only the" % version)
    w("source archives of freedos/ (fetch_third_party.py --sources) can be taken from here, with")
    w("--from <the unpacked archive>, if the FreeDOS repository has changed. SHA256SUMS.txt lists the")
    w("SHA-256 of every file in this archive.")
    return ("\n".join(out) + "\n").encode("ascii")


def font_note(font_c):
    """The attribution of the BIOS font: the first comment of tools/data/font_cp437_8x8.c, as plain text."""
    text = font_c.decode("utf-8")
    if not text.startswith("/*") or "*/" not in text:
        raise ReleaseError("tools/data/font_cp437_8x8.c does not start with its licence comment")
    lines = [line.strip().lstrip("/*").strip() for line in text[2:text.index("*/")].splitlines()]
    note = " ".join(line for line in lines if line)
    if "Font:" not in note or "CC BY-SA 4.0" not in note:
        raise ReleaseError("tools/data/font_cp437_8x8.c: no font attribution in its first comment")
    note = note[note.index("Font:"):]
    return ("The 8x8 font in the BIOS ROM of RP2AT-UART (from tools/data/font_cp437_8x8.c of the repository;\n"
            "the licence text is font-CC-BY-SA-4.0.txt):\n\n" + note + "\n").encode("ascii")


def printf_licence(printf_c):
    """The MIT notice at the top of the SDK's pico_printf/printf.c (Marco Paland), as plain text."""
    lines = []
    for line in lf(printf_c).decode("latin-1").split("\n"):
        if not line.startswith("//"):
            break
        body = line[2:]
        if body and body.strip("/") == "":         # a ruler line of slashes
            continue
        lines.append(body[1:] if body.startswith(" ") else body)
    text = "\n".join(lines)
    if "Marco Paland" not in text or "Permission is hereby granted" not in text:
        raise ReleaseError("pico_printf/printf.c: no MIT notice by Marco Paland at the top")
    end = text.index("\\brief") if "\\brief" in text else len(text)
    return ("The printf implementation of the Pico SDK (src/rp2_common/pico_printf/printf.c):\n\n"
            + text[:end].rstrip() + "\n").encode("latin-1")


def usb_desc_licence(usb_desc_c):
    """The MIT notice of src/hw/usb_desc.c (the Pico SDK's USB descriptors, Raspberry Pi and Damien P. George): the
    second comment block of the file, as plain text."""
    text = lf(usb_desc_c).decode("utf-8")
    start = text.find("/*\n * This file is based on")
    end = text.find("*/", start)
    if start < 0 or end < 0:
        raise ReleaseError("src/hw/usb_desc.c: no MIT notice block")
    lines = [line[3:] if line.startswith(" * ") else line.lstrip(" *") for line in text[start + 3:end].split("\n")]
    notice = "\n".join(lines).strip("\n")
    if "Damien P. George" not in notice or "Permission is hereby granted" not in notice:
        raise ReleaseError("src/hw/usb_desc.c: no MIT notice by Damien P. George")
    return ("The USB descriptors of the firmware (src/hw/usb_desc.c of the repository, from the Pico SDK's\n"
            "src/rp2_common/pico_stdio_usb/stdio_usb_descriptors.c):\n\n" + notice + "\n").encode("ascii")


def collect(version, bootdisk, sources_dir, sdk, repo, pins=None, gwbasic_sha256=None):
    """{name in the archive: bytes} - everything but SHA256SUMS.txt, after the checks."""
    pins = source_pins() if pins is None else pins
    gwbasic_sha256 = gwbasic_pin() if gwbasic_sha256 is None else gwbasic_sha256
    packages = load_packages(sources_dir, pins)
    rows, change = verify_floppy(bootdisk, packages, gwbasic_sha256)

    def repo_file(*parts):
        return read(os.path.join(repo, *parts), "repository file")

    entries = {
        "README.txt": readme_text(version, pins, packages, rows, change),
        "SOURCES.TXT": repo_file("test", "dos", "bootdisk", "SOURCES.TXT"),
        "THIRD_PARTY_NOTICES.md": repo_file("THIRD_PARTY_NOTICES.md"),
        "licences/COPYING-GPL-2.txt": package_member(packages, *GPL2_MEMBER),
        "licences/GW-BASIC-MIT.txt": repo_file("test", "dos", "bootdisk", "GWBASIC.TXT"),
        "licences/pico-sdk-LICENSE.TXT": lf(read(os.path.join(sdk, "LICENSE.TXT"), "Pico SDK licence")),
        "licences/tinyusb-LICENSE.txt": lf(read(os.path.join(sdk, "lib", "tinyusb", "LICENSE"), "TinyUSB licence")),
        "licences/pico-printf-MIT.txt": printf_licence(read(os.path.join(sdk, "src", "rp2_common", "pico_printf",
                                                                         "printf.c"), "Pico SDK printf")),
        "licences/usb-descriptors-MIT.txt": usb_desc_licence(repo_file("src", "hw", "usb_desc.c")),
        "licences/font-CC-BY-SA-4.0.txt": repo_file("tools", "fonts", "LICENSE-oldschool-pc-fonts.txt"),
        "licences/font-NOTE.txt": font_note(repo_file("tools", "data", "font_cp437_8x8.c")),
        "licences/newlib-COPYING.NEWLIB": repo_file("tools", "licences", "COPYING.NEWLIB"),
        "licences/rp2at-uart-LICENSE.txt": repo_file("LICENSE"),
        "licences/rp2at-uart-NOTICE.txt": repo_file("NOTICE"),
    }
    if b"GNU GENERAL PUBLIC LICENSE" not in entries["licences/COPYING-GPL-2.txt"] or \
            b"Version 2, June 1991" not in entries["licences/COPYING-GPL-2.txt"]:
        raise ReleaseError("%s %s is not the GPL version 2" % GPL2_MEMBER)
    for name in sorted(packages):
        entries["freedos/" + name] = packages[name]
    for name in FLOPPY_TOOLS:
        entries["tools/" + name] = repo_file("tools", name)
    return entries


def sha256sums(files):
    """sha256sum format for {name: bytes}, sorted by name."""
    return "".join("%s  %s\n" % (sha256(files[n]), n) for n in sorted(files)).encode("ascii")


def make_zip(entries, folder):
    """The archive (bytes): every entry below folder/, sorted, fixed time stamp and attributes; package archives
    stored, everything else deflated."""
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for name in sorted(entries):
            info = zipfile.ZipInfo(folder + "/" + name, date_time=ZIP_TIME)
            info.create_system = 3                      # Unix: the attributes below mean the same everywhere
            info.external_attr = 0o100644 << 16
            if name.lower().endswith(".zip"):
                info.compress_type = zipfile.ZIP_STORED
                z.writestr(info, entries[name])
            else:
                info.compress_type = zipfile.ZIP_DEFLATED
                z.writestr(info, entries[name], compresslevel=9)
    return buf.getvalue()


def release_names(version):
    return {"uf2": "%s-%s.uf2" % (NAME, version), "hwcheck": "%s-%s-hwcheck.uf2" % (NAME, version),
            "zip": "%s-%s-sources-and-licences.zip" % (NAME, version), "sums": "SHA256SUMS.txt"}


def make_release(version, uf2, hwcheck, bootdisk, sources_dir, sdk, out, repo=DEFAULT_REPO, pins=None,
                 gwbasic_sha256=None):
    """Checks the inputs and writes the release files to out. Returns [(file name, SHA-256)] of the three files."""
    names = release_names(version)
    uf2_data = read(uf2, "firmware rp2atu")
    hw_data = read(hwcheck, "firmware bench")
    img = read(bootdisk, "boot floppy")
    if img not in uf2_payload(uf2_data, uf2):
        raise ReleaseError("%s does not contain the boot floppy %s" % (uf2, bootdisk))
    uf2_payload(hw_data, hwcheck)
    entries = collect(version, img, sources_dir, sdk, repo, pins, gwbasic_sha256)
    entries["SHA256SUMS.txt"] = sha256sums(entries)
    zip_data = make_zip(entries, names["zip"][:-len(".zip")])
    files = {names["uf2"]: uf2_data, names["hwcheck"]: hw_data, names["zip"]: zip_data}
    os.makedirs(out, exist_ok=True)
    for name in os.listdir(out):                     # earlier release files (also of another version)
        if (name.startswith(NAME + "-") and name.endswith((".uf2", ".zip"))) or name == names["sums"]:
            os.remove(os.path.join(out, name))
    for name, data in sorted(files.items()):
        with open(os.path.join(out, name), "wb") as f:
            f.write(data)
    with open(os.path.join(out, names["sums"]), "wb") as f:
        f.write(sha256sums(files))
    return [(n, sha256(files[n])) for n in sorted(files)]


OPTIONS = ("--version", "--uf2", "--hwcheck", "--bootdisk", "--sources", "--sdk", "--out", "--repo")


def main(argv):
    args = list(argv[1:])
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    opts = {"--repo": DEFAULT_REPO}
    while args:
        opt = args.pop(0)
        if opt not in OPTIONS or not args:
            print(__doc__)
            return 2
        opts[opt] = args.pop(0)
    if any(o not in opts for o in OPTIONS) or not all(p.isdigit() for p in opts["--version"].split(".")) \
            or opts["--version"].count(".") != 2:
        print(__doc__)
        return 2
    try:
        done = make_release(opts["--version"], opts["--uf2"], opts["--hwcheck"], opts["--bootdisk"],
                            opts["--sources"], opts["--sdk"], opts["--out"], opts["--repo"])
    except (ReleaseError, ValueError, OSError, zipfile.BadZipFile) as e:
        print("mkrelease: error: %s" % e)
        return 1
    print("release files in %s:" % opts["--out"])
    for name, digest in done:
        print("  %s  %s" % (digest, name))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
