"""Tests for mkrelease.py (the release files) with small fake inputs: FreeDOS package archives, a boot floppy, UF2
files, a Pico SDK and a repository tree - no download, no firmware build."""
import hashlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile

import fat12
import fetch_third_party
import mkfloppy
import mkrelease
import mktestdisk

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.join(HERE, "..")
VERSION = "1.2.3"
FOLDER = "rp2at-uart-1.2.3-sources-and-licences/"
GPL2 = b"\t\t    GNU GENERAL PUBLIC LICENSE\n\t\t       Version 2, June 1991\n\nfake text\n"
# KERNEL.SYS of the package: a jump, the CONFIG block (size 6: SKIPCONFIGSECONDS at +2 = 2), filler
KERNEL = b"\xEB\x10" + b"CONFIG" + struct.pack("<H", 6) + bytes([0, 1, 2, 0, 1, 5]) + b"K" * 3000
GWBASIC = b"MZ" + b"G" * 4000
BINARIES = {("kernel.zip", "BIN/KERNL86.SYS"): KERNEL, ("freecom.zip", "BIN/COMMAND.COM"): b"C" * 5000,
            ("format.zip", "BIN/format.exe"): b"MZformat", ("kernel.zip", "BIN/SYS.COM"): b"sys" * 100,
            ("fdisk.zip", "BIN/FDISK.EXE"): b"MZfdisk", ("fdisk.zip", "BIN/FDISK.INI"): b"; ini\r\n",
            ("mem.zip", "BIN/MEM.EXE"): b"MZmem", ("edit.zip", "BIN/EDIT.EXE"): b"MZedit" * 50,
            ("chkdsk.zip", "BIN/CHKDSK.EXE"): b"MZchkdsk"}
PRINTF_C = (b"///////////////\r\n// \\author (c) Marco Paland (info@paland.com)\r\n//\r\n"
            b"// \\license The MIT License (MIT)\r\n//\r\n// Permission is hereby granted, free of charge\r\n//\r\n"
            b"// \\brief Tiny printf\r\n///////////////\r\n\r\n#include <stdio.h>\r\n")
USB_DESC_C = (b"/* adapted from the SDK */\n/*\n * This file is based on a file originally part of the\n *\n"
              b" * Copyright (c) 2019 Damien P. George\n *\n * Permission is hereby granted, free of charge\n */\n"
              b"\n#include <x.h>\n")
FONT_C = (b"/* Generated from a font - do not edit by hand.\n * Font: Some Font by Somebody,\n"
          b" * licensed under CC BY-SA 4.0 (tools/fonts/LICENSE).\n */\nconst x;\n")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def read(path):
    with open(path, "rb") as f:
        return f.read()


def package(name):
    """A fake package archive: its BIN/ files, SOURCE/, an LSM (and the GPL text in the kernel package)."""
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        for (pkg, member), data in sorted(BINARIES.items()):
            if pkg == name:
                z.writestr(member, data)
        z.writestr("SOURCE/%s/SOURCES.ZIP" % name[:-4].upper(), b"source of " + name.encode())
        z.writestr("APPINFO/%s.LSM" % name[:-4].upper(), b"Begin3\r\nVersion:  9.%d\r\nEnd\r\n" % len(name))
        if name == "kernel.zip":
            z.writestr("DOC/KERNEL/COPYING", GPL2)
    return buf.getvalue()


def library(name):
    """A fake library source archive (no BIN/, its LSM outside APPINFO/, as in dfp100s.zip)."""
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        z.writestr("SOURCE/LIB/LIB.C", b"/* library */\n")
        z.writestr("DOC/LIB/LIB.LSM", b"Begin3\r\nVersion:        7.7.7\r\nEnd\r\n")
    return buf.getvalue()


def floppy(changes=None, extra=()):
    """A fake boot floppy as mkbootdisk.py writes it (changes: {path: data} replaces files, extra: more files)."""
    files = {
        "KERNEL.SYS": mktestdisk.patch_kernel_config(KERNEL), "COMMAND.COM": BINARIES[("freecom.zip",
                                                                                        "BIN/COMMAND.COM")],
        "FDCONFIG.SYS": b"FILES=20\r\n", "AUTOEXEC.BAT": b"@ECHO OFF\r\n", "GWBASIC.BAT": b"GWBASIC\r\n",
        "README.TXT": b"Firmware version 1.2.3\r\n",
        "BIN\\FORMAT.EXE": BINARIES[("format.zip", "BIN/format.exe")], "BIN\\SYS.COM": BINARIES[("kernel.zip",
                                                                                                  "BIN/SYS.COM")],
        "BIN\\FDISK.EXE": BINARIES[("fdisk.zip", "BIN/FDISK.EXE")], "BIN\\FDISK.INI": BINARIES[("fdisk.zip",
                                                                                                  "BIN/FDISK.INI")],
        "BIN\\MEM.EXE": BINARIES[("mem.zip", "BIN/MEM.EXE")], "BIN\\EDIT.EXE": BINARIES[("edit.zip", "BIN/EDIT.EXE")],
        "BIN\\CHKDSK.EXE": BINARIES[("chkdsk.zip", "BIN/CHKDSK.EXE")],
        "BASIC\\GWBASIC.EXE": GWBASIC, "BASIC\\HELLO.BAS": b"10 PRINT 1\r\n",
        "LICENSE\\COPYING": GPL2, "LICENSE\\GWBASIC.TXT": b"MIT\r\n", "LICENSE\\SOURCES.TXT": b"src\r\n",
        "LICENSE\\RP2ATU.TXT": b"MIT\r\n",
    }
    files.update(changes or {})
    files.update(dict(extra))
    fs = fat12.Fat12(bytearray(mkfloppy.make_image(720, "TEST")))
    for d in ("BIN", "BASIC", "LICENSE"):
        fs.make_dir(d)
    for path, data in files.items():
        if data is not None:
            fs.add_file(path, data)
    return bytes(fs.bytes())


def uf2(payload, base=0x10000000, family=mkrelease.UF2_FAMILY_RP2040):
    """payload as UF2 blocks of 256 bytes."""
    chunks = [payload[i:i + 256] for i in range(0, len(payload), 256)]
    out = []
    for n, chunk in enumerate(chunks):
        block = struct.pack("<8I", 0x0A324655, 0x9E5D5157, 0x2000, base + 256 * n, 256, n, len(chunks), family)
        out.append(block + chunk.ljust(476, b"\0") + struct.pack("<I", 0x0AB16F30))
    return b"".join(out)


class Tree:
    """The fake inputs in a temporary directory."""

    def __init__(self, tmp):
        self.root = tmp
        self.sources = os.path.join(tmp, "sources")
        self.sdk = os.path.join(tmp, "sdk")
        self.repo = os.path.join(tmp, "repo")
        self.out = os.path.join(tmp, "out")
        names = sorted({pkg for pkg, _ in BINARIES})
        self.pins = {}
        os.makedirs(self.sources)
        for name in names + list(mkrelease.LIBRARY_SOURCES):
            data = package(name) if name in names else library(name)
            self.write(os.path.join(self.sources, name), data)
            self.pins[name] = {"name": name, "url": "https://example.org/" + name, "size": len(data),
                               "sha256": sha(data)}
        self.write(os.path.join(self.sdk, "LICENSE.TXT"), b"Copyright Raspberry Pi\r\nBSD 3\r\n")
        self.write(os.path.join(self.sdk, "lib", "tinyusb", "LICENSE"), b"The MIT License (MIT)\r\n")
        self.write(os.path.join(self.sdk, "src", "rp2_common", "pico_printf", "printf.c"), PRINTF_C)
        for parts, data in ((("LICENSE",), b"MIT License\n"), (("NOTICE",), b"notice\n"),
                            (("THIRD_PARTY_NOTICES.md",), b"# notices\n"),
                            (("test", "dos", "bootdisk", "SOURCES.TXT"), b"sources\n"),
                            (("test", "dos", "bootdisk", "GWBASIC.TXT"), b"MIT GW-BASIC\n"),
                            (("tools", "fonts", "LICENSE-oldschool-pc-fonts.txt"), b"CC BY-SA 4.0\n"),
                            (("tools", "data", "font_cp437_8x8.c"), FONT_C),
                            (("src", "hw", "usb_desc.c"), USB_DESC_C),
                            (("tools", "licences", "COPYING.NEWLIB"), b"newlib notices\n")):
            self.write(os.path.join(self.repo, *parts), data)
        for name in mkrelease.FLOPPY_TOOLS:
            self.write(os.path.join(self.repo, "tools", name), b"# " + name.encode() + b"\n")
        self.img = floppy()
        self.write(os.path.join(tmp, "bootdisk.img"), self.img)
        self.write(os.path.join(tmp, "rp2atu.uf2"), uf2(b"\x00" * 1000 + self.img + b"code"))
        self.write(os.path.join(tmp, "bench.uf2"), uf2(b"bench" * 300))

    @staticmethod
    def write(path, data):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)

    def path(self, name):
        return os.path.join(self.root, name)

    def release(self, out=None, **kw):
        args = dict(uf2=self.path("rp2atu.uf2"), hwcheck=self.path("bench.uf2"), bootdisk=self.path("bootdisk.img"),
                    sources_dir=self.sources, sdk=self.sdk, out=out or self.out, repo=self.repo, pins=self.pins,
                    gwbasic_sha256=sha(GWBASIC))
        args.update(kw)
        return mkrelease.make_release(VERSION, **args)


class MkReleaseTest(unittest.TestCase):

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.t = Tree(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def out_file(self, name, out=None):
        return read(os.path.join(out or self.t.out, name))

    def test_release_files(self):
        done = self.t.release()
        names = ["rp2at-uart-1.2.3-hwcheck.uf2", "rp2at-uart-1.2.3-sources-and-licences.zip", "rp2at-uart-1.2.3.uf2"]
        self.assertEqual(names, [n for n, _ in done])
        self.assertEqual(sorted(names + ["SHA256SUMS.txt"]), sorted(os.listdir(self.t.out)))
        self.assertEqual(self.out_file("rp2at-uart-1.2.3.uf2"), read(self.t.path("rp2atu.uf2")))
        self.assertEqual(self.out_file("rp2at-uart-1.2.3-hwcheck.uf2"), read(self.t.path("bench.uf2")))
        sums = "".join("%s  %s\n" % (sha(self.out_file(n)), n) for n in names).encode()
        self.assertEqual(sums, self.out_file("SHA256SUMS.txt"))

    def test_zip_content(self):
        self.t.release()
        z = zipfile.ZipFile(io.BytesIO(self.out_file("rp2at-uart-1.2.3-sources-and-licences.zip")))
        names = z.namelist()
        self.assertEqual(sorted(names), names)
        self.assertTrue(all(n.startswith(FOLDER) for n in names))
        inner = [n[len(FOLDER):] for n in names]
        for want in ["README.txt", "SOURCES.TXT", "SHA256SUMS.txt", "THIRD_PARTY_NOTICES.md",
                     "licences/COPYING-GPL-2.txt", "licences/GW-BASIC-MIT.txt", "licences/pico-sdk-LICENSE.TXT",
                     "licences/tinyusb-LICENSE.txt", "licences/pico-printf-MIT.txt", "licences/font-CC-BY-SA-4.0.txt",
                     "licences/font-NOTE.txt", "licences/rp2at-uart-LICENSE.txt", "licences/rp2at-uart-NOTICE.txt",
                     "licences/newlib-COPYING.NEWLIB", "licences/usb-descriptors-MIT.txt"]:
            self.assertIn(want, inner)
        for name in self.t.pins:                       # package archives: unchanged, stored
            info = z.getinfo(FOLDER + "freedos/" + name)
            self.assertEqual(zipfile.ZIP_STORED, info.compress_type)
            self.assertEqual(read(os.path.join(self.t.sources, name)), z.read(info))
        for name in mkrelease.FLOPPY_TOOLS:
            self.assertIn("tools/" + name, inner)
        self.assertEqual(len(self.t.pins) + len(mkrelease.FLOPPY_TOOLS) + 15, len(names))
        for info in z.infolist():
            self.assertEqual(mkrelease.ZIP_TIME, info.date_time)
        self.assertEqual(GPL2, z.read(FOLDER + "licences/COPYING-GPL-2.txt"))
        self.assertEqual(b"Copyright Raspberry Pi\nBSD 3\n", z.read(FOLDER + "licences/pico-sdk-LICENSE.TXT"))
        printf = z.read(FOLDER + "licences/pico-printf-MIT.txt")
        self.assertIn(b"(c) Marco Paland", printf)
        self.assertIn(b"Permission is hereby granted", printf)
        self.assertNotIn(b"brief", printf)
        self.assertNotIn(b"////", printf)
        self.assertIn(b"Font: Some Font by Somebody", z.read(FOLDER + "licences/font-NOTE.txt"))
        usb = z.read(FOLDER + "licences/usb-descriptors-MIT.txt")
        self.assertIn(b"\nCopyright (c) 2019 Damien P. George\n", usb)
        self.assertIn(b"Permission is hereby granted", usb)
        self.assertNotIn(b"adapted from the SDK", usb)
        self.assertNotIn(b"*/", usb)
        # the inner SHA256SUMS.txt covers every other entry
        listed = {}
        for line in z.read(FOLDER + "SHA256SUMS.txt").decode().splitlines():
            digest, name = line.split("  ", 1)
            listed[name] = digest
        self.assertEqual(sorted(n for n in inner if n != "SHA256SUMS.txt"), sorted(listed))
        for name, digest in listed.items():
            self.assertEqual(digest, sha(z.read(FOLDER + name)), name)

    def test_readme(self):
        self.t.release()
        z = zipfile.ZipFile(io.BytesIO(self.out_file("rp2at-uart-1.2.3-sources-and-licences.zip")))
        readme = z.read(FOLDER + "README.txt").decode("ascii")
        self.assertIn("offset 0000Ch  SKIPCONFIGSECONDS           02h -> FFh", readme)
        self.assertIn("tag v1.2.3", readme)
        self.assertIn("2026-12-20", readme)
        for path, package, member, _ in mkrelease.FLOPPY_FREEDOS:
            self.assertRegex(readme, r"\n  %s +\d+  %s +%s " % (path.replace("\\", "\\\\"), package, member))
        self.assertIn("https://example.org/kernel.zip", readme)
        self.assertIn("version 9.10", readme)          # from APPINFO/*.LSM
        self.assertIn("dfp100s.zip  version 7.7.7", readme)    # library source: LSM outside APPINFO/
        self.assertIn("EDIT and the D-Flat+ library", readme)
        self.assertIn("cannot be confirmed", readme)
        self.assertIn("dtoolslib", readme)                  # DTOOL is part of D-Flat+ (dfp100s.zip)
        self.assertNotIn("No source of the DTOOL", readme)
        self.assertIn("FD14-FloppyEdition.zip", readme)     # the floppy is not built from the archive alone
        self.assertIn("newlib-COPYING.NEWLIB", readme)
        self.assertIn("usb-descriptors-MIT.txt", readme)
        self.assertIn("GWB26A05.ZIP contains no licence file", readme)

    def test_reproducible(self):
        self.t.release()
        again = os.path.join(self.tmp.name, "again")
        self.t.release(out=again)
        for name in os.listdir(self.t.out):
            self.assertEqual(self.out_file(name), self.out_file(name, again), name)
        entries = {"b.txt": b"2", "a.zip": b"1", "c/d.txt": b"3"}
        reverse = dict(reversed(list(entries.items())))
        self.assertEqual(mkrelease.make_zip(entries, "x"), mkrelease.make_zip(reverse, "x"))

    def test_old_release_files_replaced(self):
        os.makedirs(self.t.out)
        for name in ("rp2at-uart-0.9.0.uf2", "rp2at-uart-0.9.0-sources-and-licences.zip", "keep.txt"):
            Tree.write(os.path.join(self.t.out, name), b"old")
        self.t.release()
        self.assertIn("keep.txt", os.listdir(self.t.out))
        self.assertNotIn("rp2at-uart-0.9.0.uf2", os.listdir(self.t.out))
        self.assertNotIn("rp2at-uart-0.9.0-sources-and-licences.zip", os.listdir(self.t.out))

    def bad_floppy(self, img, text):
        Tree.write(self.t.path("bootdisk.img"), img)
        Tree.write(self.t.path("rp2atu.uf2"), uf2(img))
        with self.assertRaisesRegex(mkrelease.ReleaseError, text):
            self.t.release()
        self.assertFalse(os.path.exists(self.t.out))      # nothing written

    def test_floppy_binary_differs(self):
        self.bad_floppy(floppy({"BIN\\EDIT.EXE": b"MZother"}), r"BIN\\EDIT.EXE .* differs from BIN/EDIT.EXE")

    def test_floppy_kernel_unpatched(self):
        self.bad_floppy(floppy({"KERNEL.SYS": KERNEL}), r"KERNEL.SYS .*after the CONFIG patch")

    def test_floppy_file_missing(self):
        self.bad_floppy(floppy({"BIN\\SYS.COM": None}), r"no BIN\\SYS.COM")

    def test_floppy_unknown_file(self):
        self.bad_floppy(floppy(extra=[("BIN\\FC.EXE", b"MZfc")]), r"without a known source: BIN\\FC.EXE")

    def test_floppy_licence_missing(self):
        packages = mkrelease.load_packages(self.t.sources, self.t.pins)       # verify_floppy directly: no files
        for path in mkrelease.LICENCES_ON_A:
            with self.assertRaisesRegex(mkrelease.ReleaseError, r"no %s \(licence text\)" % path.replace("\\", "\\\\")):
                mkrelease.verify_floppy(floppy({path: None}), packages, sha(GWBASIC))

    def test_floppy_gpl_text_differs(self):
        self.bad_floppy(floppy({"LICENSE\\COPYING": b"some other licence\r\n"}), r"not the GPL-2 text")

    def test_floppy_wrong_gwbasic(self):
        self.bad_floppy(floppy({"BASIC\\GWBASIC.EXE": b"MZother"}), r"pinned GW-BASIC")

    def test_package_pin_mismatch(self):
        self.t.pins["mem.zip"] = dict(self.t.pins["mem.zip"], sha256="0" * 64)
        with self.assertRaisesRegex(mkrelease.ReleaseError, "mem.zip: size or SHA-256"):
            self.t.release()

    def test_package_missing(self):
        os.remove(os.path.join(self.t.sources, "edit.zip"))
        with self.assertRaisesRegex(mkrelease.ReleaseError, "fetch_third_party.py --sources"):
            self.t.release()

    def test_uf2_checks(self):
        Tree.write(self.t.path("rp2atu.uf2"), uf2(b"no floppy here" * 100))
        with self.assertRaisesRegex(mkrelease.ReleaseError, "does not contain the boot floppy"):
            self.t.release()
        Tree.write(self.t.path("rp2atu.uf2"), uf2(self.t.img))
        Tree.write(self.t.path("bench.uf2"), b"not a uf2")
        with self.assertRaisesRegex(mkrelease.ReleaseError, "is not a UF2 file"):
            self.t.release()
        Tree.write(self.t.path("bench.uf2"), uf2(b"x" * 600, family=0xE48BFF59))
        with self.assertRaisesRegex(mkrelease.ReleaseError, "not for the RP2040"):
            self.t.release()

    def test_missing_licence(self):
        os.remove(os.path.join(self.t.sdk, "lib", "tinyusb", "LICENSE"))
        with self.assertRaisesRegex(mkrelease.ReleaseError, "TinyUSB licence"):
            self.t.release()

    def test_usb_desc_notice_missing(self):
        Tree.write(os.path.join(self.t.repo, "src", "hw", "usb_desc.c"), b"/* no notice */\n")
        with self.assertRaisesRegex(mkrelease.ReleaseError, "usb_desc.c"):
            self.t.release()

    def test_real_tables(self):
        """The floppy table names only packages that fetch_third_party.py pins, GW-BASIC is pinned too, and the
        real font file carries its attribution."""
        pinned = {a["name"] for a in fetch_third_party.SOURCE_ARCHIVES}
        self.assertEqual(pinned, {pkg for _, pkg, _, _ in mkrelease.FLOPPY_FREEDOS} | set(mkrelease.LIBRARY_SOURCES))
        self.assertEqual(64, len(mkrelease.gwbasic_pin()))
        with open(os.path.join(REPO, "tools", "data", "font_cp437_8x8.c"), "rb") as f:
            note = mkrelease.font_note(f.read())
        self.assertIn(b"VileR", note)
        self.assertIn(b"CC BY-SA 4.0", note)
        with open(os.path.join(REPO, "src", "hw", "usb_desc.c"), "rb") as f:
            usb = mkrelease.usb_desc_licence(f.read())
        self.assertIn(b"Copyright (c) 2020 Raspberry Pi (Trading) Ltd.", usb)
        self.assertIn(b"THE SOFTWARE.\n", usb)

    def test_cli(self):
        script = os.path.join(HERE, "mkrelease.py")

        def run(*args):
            return subprocess.run([sys.executable, script] + list(args), capture_output=True, text=True)
        self.assertEqual(0, run("--help").returncode)
        self.assertEqual(2, run().returncode)
        self.assertEqual(2, run("--version", "1.2").returncode)
        args = ["--version", VERSION, "--uf2", self.t.path("rp2atu.uf2"), "--hwcheck", self.t.path("bench.uf2"),
                "--bootdisk", self.t.path("bootdisk.img"), "--sources", self.t.sources, "--sdk", self.t.sdk,
                "--out", self.t.out, "--repo", self.t.repo]
        self.assertEqual(2, run(*args[:-2], "--bogus", "x").returncode)
        r = run(*args)                    # the real pins: the fake package archives do not match
        self.assertEqual(1, r.returncode)
        self.assertIn("mkrelease: error:", r.stdout)
        self.assertNotIn("Traceback", r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
