"""Tests for mkbootdisk.py and fdextract.py (rp2at-uart U2b task 1) with a synthetic FreeDOS 1.4 floppy edition (no
external data needed): a boot disk with the files the boot floppy takes, and install disks holding a "File Slicer"
archive in which EDIT.EXE crosses from one volume file into the next."""
import gzip
import os
import struct
import subprocess
import sys
import tempfile
import unittest

import fat12
import fdextract
import mkbootdisk
import mkfloppy

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.join(HERE, "..")
BOOTDISK_FILES = os.path.join(REPO, "test", "dos", "bootdisk")
BASIC_FILES = os.path.join(REPO, "test", "dos", "basic")
FAKE_LICENSE = b"MIT License\n\nCopyright (c) 2026 Somebody\n\nPermission is hereby granted ...\n"
BOOT_MARKER = b"FAKEBOOT-CODE"
GPL2 = b"\t\t    GNU GENERAL PUBLIC LICENSE\n\t\t       Version 2, June 1991\n\n Copyright (C) 1989, 1991\n\x0c\nEnd\n"
OTHER_COPYING = b"\nExpress Software Public License\nVersion 1.0\n"
# KERNEL.SYS: a jump, the CONFIG block (size 6: SKIPCONFIGSECONDS at +2 = 2, BOOTHARDDISKSECONDS at +5 = 5), filler
KERNEL = b"\xEB\x10" + b"CONFIG" + struct.pack("<H", 6) + bytes([0, 1, 2, 0, 1, 5]) + b"K" * 4000
EDIT = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(20000))     # incompressible enough to fill a volume part
CHKDSK = b"MZ" + b"C" * 9000
GWBASIC = b"MZ" + b"G" * 5000
BIN_ON_BOOT = {"COMMAND.COM": b"F" * 8000, "FORMAT.EXE": b"MZ" + b"f" * 4000, "SYS.COM": b"s" * 1200,
               "FDISK.EXE": b"MZ" + b"d" * 3000, "FDISK.INI": b"; fdisk ini\r\n", "MEM.EXE": b"MZ" + b"m" * 1500}


def _gz(data):
    return gzip.compress(data, mtime=0)


def _entry(name, data):
    """A slicer entry: some header bytes, the name, a zero byte, the gzip stream."""
    return b"\x01\x00\x20\x00" + b"\x00" * 8 + name + b"\x00" + _gz(data)


def _volume(index, body):
    """A volume file: a header, the body, the end mark (00 00 40) and zero padding to 8 KB."""
    head = struct.pack("<HHHH", 1, 8, index, 3) + b"FreeDOS,8086,fake\x00"
    data = head + body + b"\x00\x00\x40"
    return data.ljust(max(8192, len(data) + 64), b"\x00")


def fake_freedos(dirname):
    """Writes x86BOOT.img and x86DSK01..06.img of a fake FreeDOS 1.4 floppy edition into dirname."""
    boot = bytearray(mkfloppy.make_image(1440, "FD14-BOOT"))
    boot[0x3E:0x3E + len(BOOT_MARKER)] = BOOT_MARKER
    fs = fat12.Fat12(boot)
    fs.add_file("KERNEL.SYS", KERNEL)
    fs.add_file("FDCONFIG.SYS", b"MENU language menu\r\n")
    fs.make_dir("FREEDOS")
    fs.make_dir("FREEDOS\\BIN")
    for name, data in BIN_ON_BOOT.items():
        fs.add_file("FREEDOS\\BIN\\" + name, data)
    with open(os.path.join(dirname, "x86BOOT.img"), "wb") as f:
        f.write(fs.bytes())
    # the archive: SAF with a non-GPL COPYING, 001 with CHKDSK and the start of EDIT, 002 with the rest of EDIT and the
    # GPL-2 COPYING
    edit_gz = _gz(EDIT)
    cut = len(edit_gz) // 2
    vol_saf = _volume(0, b"\x00" + _entry(b"COPYING", OTHER_COPYING))
    vol_1 = _volume(1, b"\x00" + _entry(b"CHKDSK.EXE", CHKDSK) + b"\x00\x00" + b"EDIT.EXE\x00" + edit_gz[:cut])
    vol_2 = _volume(2, b"\x00\x00\x00EDIT.EXE\x00" + edit_gz[cut:] + b"\x00" + _entry(b"COPYING", GPL2))
    vols = {1: [("FREEDOS.SAF", vol_saf)], 2: [("FREEDOS.001", vol_1)], 3: [("FREEDOS.002", vol_2)]}
    for disk in range(1, 7):
        img = fat12.Fat12(mkfloppy.make_image(1440, "FD14-DSK%d" % disk))
        for name, data in vols.get(disk, []):
            img.add_file(name, data)
        with open(os.path.join(dirname, "x86DSK%02d.img" % disk), "wb") as f:
            f.write(img.bytes())


class BootdiskTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.fd_dir = os.path.join(cls.tmp.name, "fd")
        os.makedirs(cls.fd_dir)
        fake_freedos(cls.fd_dir)
        cls.basic = os.path.join(cls.tmp.name, "basic")
        os.makedirs(cls.basic)
        with open(os.path.join(cls.basic, "hello.bas"), "wb") as f:
            f.write(b"10 PRINT \"HI\"\n20 END\n")
        with open(os.path.join(cls.basic, "NOTES.TXT"), "wb") as f:
            f.write(b"not a BASIC file\n")
        cls.lic = os.path.join(cls.tmp.name, "LICENSE")
        with open(cls.lic, "wb") as f:
            f.write(FAKE_LICENSE)
        cls.gw = os.path.join(cls.tmp.name, "GWBASIC.EXE")
        with open(cls.gw, "wb") as f:
            f.write(GWBASIC)
        cls.img = mkbootdisk.make_bootdisk(fdextract.FreeDos(cls.fd_dir), GWBASIC, basic_dir=cls.basic,
                                           license_file=cls.lic)
        cls.fs = fat12.Fat12(cls.img)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def names(self, path=None):
        first = None if path is None else self.fs.find(path)[1]
        return [n for n, attr, _c, _s in self.fs.entries(first) if n not in (".", "..") and not attr & 0x08]

    def test_file_list(self):
        self.assertEqual(["KERNEL.SYS", "COMMAND.COM", "FDCONFIG.SYS", "AUTOEXEC.BAT", "GWBASIC.BAT", "README.TXT",
                          "BIN", "BASIC", "LICENSE"], self.names())
        self.assertEqual(["FORMAT.EXE", "SYS.COM", "FDISK.EXE", "FDISK.INI", "MEM.EXE", "EDIT.EXE", "CHKDSK.EXE"],
                         self.names("BIN"))
        self.assertEqual(["GWBASIC.EXE", "HELLO.BAS"], self.names("BASIC"))
        self.assertEqual(["COPYING", "GWBASIC.TXT", "SOURCES.TXT", "RP2ATU.TXT"], self.names("LICENSE"))

    def test_binaries_unchanged(self):
        for name, data in BIN_ON_BOOT.items():
            self.assertEqual(data, self.fs.read_file(("" if name == "COMMAND.COM" else "BIN\\") + name))
        self.assertEqual(EDIT, self.fs.read_file("BIN\\EDIT.EXE"))      # joined over two volume files
        self.assertEqual(CHKDSK, self.fs.read_file("BIN\\CHKDSK.EXE"))
        self.assertEqual(GWBASIC, self.fs.read_file("BASIC\\GWBASIC.EXE"))

    def test_kernel_patched(self):
        k = self.fs.read_file("KERNEL.SYS")
        self.assertEqual(len(KERNEL), len(k))
        self.assertEqual(bytes([0, 1, 0xFF, 0, 1, 0]), k[10:16])

    def test_text_files_crlf(self):
        for path in ("FDCONFIG.SYS", "AUTOEXEC.BAT", "GWBASIC.BAT", "README.TXT", "BASIC\\HELLO.BAS",
                     "LICENSE\\COPYING", "LICENSE\\GWBASIC.TXT", "LICENSE\\SOURCES.TXT", "LICENSE\\RP2ATU.TXT"):
            data = self.fs.read_file(path)
            self.assertTrue(data.endswith(b"\r\n"), path)
            self.assertEqual(data.count(b"\n"), data.count(b"\r\n"), path)
            self.assertEqual(data.count(b"\r"), data.count(b"\r\n"), path)
        self.assertEqual(b"10 PRINT \"HI\"\r\n20 END\r\n", self.fs.read_file("BASIC\\HELLO.BAS"))
        self.assertEqual(b"FILES=20\r\nBUFFERS=10\r\n", self.fs.read_file("FDCONFIG.SYS"))
        auto = self.fs.read_file("AUTOEXEC.BAT")
        self.assertTrue(auto.startswith(b"@ECHO OFF\r\nPATH A:\\;A:\\BIN\r\n"))
        self.assertIn(b"Type GWBASIC to start BASIC, then LOAD \"KLOTZ\" and RUN", auto)
        self.assertLessEqual(auto.count(b"ECHO"), 11)    # @ECHO OFF + at most 10 lines of text

    def test_project_licence_on_the_floppy(self):
        """LICENSE\\RP2ATU.TXT = the given licence file as DOS text; by default the repository's MIT LICENSE."""
        self.assertEqual(mkbootdisk.text_crlf(FAKE_LICENSE, "x"), self.fs.read_file("LICENSE\\RP2ATU.TXT"))
        img = mkbootdisk.make_bootdisk(fdextract.FreeDos(self.fd_dir), GWBASIC, basic_dir=self.basic)
        text = fat12.Fat12(img).read_file("LICENSE\\RP2ATU.TXT")
        with open(os.path.join(REPO, "LICENSE"), "rb") as f:
            self.assertEqual(mkbootdisk.text_crlf(f.read(), "LICENSE"), text)
        self.assertTrue(text.startswith(b"MIT License\r\n"))
        self.assertIn(b"\r\nCopyright (c) 2026 ", text)

    def test_missing_licence_is_an_error(self):
        with self.assertRaises(mkbootdisk.BootdiskError):
            mkbootdisk.make_bootdisk(fdextract.FreeDos(self.fd_dir), GWBASIC, basic_dir=self.basic,
                                     license_file=os.path.join(self.tmp.name, "NOLICENSE"))

    def test_floppy_texts(self):
        """The real texts: every own file points to LICENSE\\RP2ATU.TXT, nothing is left open or announced."""
        def read(*parts):
            with open(os.path.join(*parts), "rb") as f:
                return f.read()
        readme = read(BOOTDISK_FILES, "README.TXT")
        self.assertNotIn(b"coming with a later firmware", readme)
        self.assertIn(b"LICENSE\\RP2ATU.TXT", readme)
        self.assertIn(b"drive B:", readme)
        self.assertIsNotNone(mkbootdisk.readme_version(readme))
        self.assertIn(b"LICENSE\\RP2ATU.TXT", read(BOOTDISK_FILES, "SOURCES.TXT"))
        for name in ("HELLO.BAS", "KLOTZ.BAS"):
            text = read(BASIC_FILES, name)
            self.assertIn(b"REM Part of RP2AT-UART, MIT licence (LICENSE\\RP2ATU.TXT)", text, name)
            self.assertNotIn(b"to be decided", text, name)

    def test_version_must_match_readme(self):
        """--version: README.TXT must carry the line 'Firmware version <version>' (the CMake project version)."""
        with open(os.path.join(BOOTDISK_FILES, "README.TXT"), "rb") as f:
            version = mkbootdisk.readme_version(f.read())
        fd = fdextract.FreeDos(self.fd_dir)
        img = mkbootdisk.make_bootdisk(fd, GWBASIC, basic_dir=self.basic, license_file=self.lic, version=version)
        self.assertEqual(self.img, img)          # the check only, no change of the image
        for wrong in ("9.9.9", version + "1", version[:-1]):
            with self.assertRaises(mkbootdisk.BootdiskError):
                mkbootdisk.make_bootdisk(fd, GWBASIC, basic_dir=self.basic, license_file=self.lic, version=wrong)
        self.assertEqual("1.2.3", mkbootdisk.readme_version(b"Title\r\nFirmware version 1.2.3\r\n"))
        # only the first word counts: more text on the line is allowed, a line without a word names no version
        self.assertEqual("1.2.3", mkbootdisk.readme_version(b"Firmware version  1.2.3 (first release)\n"))
        self.assertEqual("", mkbootdisk.readme_version(b"Firmware version \n"))
        self.assertIsNone(mkbootdisk.readme_version(b"Title\nno version here\n"))

    def test_gpl2_copying_chosen(self):
        self.assertEqual(mkbootdisk.text_crlf(GPL2, "x"), self.fs.read_file("LICENSE\\COPYING"))

    def test_boot_sector_and_format(self):
        self.assertEqual(737280, len(self.img))
        self.assertEqual(BOOT_MARKER, self.img[0x3E:0x3E + len(BOOT_MARKER)])
        self.assertEqual((2, 112, 1440, 0xF9, 3, 9, 2), struct.unpack_from("<BxxxHHBHHH", self.img, 13))
        self.assertEqual(b"RP2AT-UART ", self.img[43:54])
        root = self.fs.root_off
        self.assertEqual(b"RP2AT-UART ", self.img[root:root + 11])
        date, tod = struct.unpack_from("<HH", self.img, root + 24)[0], struct.unpack_from("<H", self.img, root + 22)[0]
        self.assertEqual(mkbootdisk.STAMP, (date, tod))       # CHKDSK wants a valid date on the label too

    def test_deterministic(self):
        again = mkbootdisk.make_bootdisk(fdextract.FreeDos(self.fd_dir), GWBASIC, basic_dir=self.basic,
                                         license_file=self.lic)
        self.assertEqual(self.img, again)

    def test_1440(self):
        img = mkbootdisk.make_bootdisk(fdextract.FreeDos(self.fd_dir), GWBASIC, basic_dir=self.basic, kb=1440)
        self.assertEqual(1474560, len(img))
        self.assertEqual(EDIT, fat12.Fat12(img).read_file("BIN\\EDIT.EXE"))

    def test_listing(self):
        lines, used = mkbootdisk.listing(self.img)
        self.assertTrue(any(line.startswith("BIN\\EDIT.EXE") and line.endswith(" %d" % len(EDIT)) for line in lines))
        self.assertTrue(lines[-1].startswith("used %d bytes" % used))

    def test_bad_text_rejected(self):
        with self.assertRaises(mkbootdisk.BootdiskError):
            mkbootdisk.text_crlf(b"caf\xe9\n", "x")

    def test_broken_continuation_is_an_error(self):
        vols = fdextract.volumes(self.fd_dir)
        name, data = vols[2]
        at = data.index(b"EDIT.EXE\x00")
        broken = data[:at + 9] + bytes([data[at + 9] ^ 0xFF]) + data[at + 10:]
        with self.assertRaises(fdextract.ExtractError):
            fdextract.extract(vols[:2] + [(name, broken)], "EDIT.EXE")
        with self.assertRaises(fdextract.ExtractError):
            fdextract.extract(vols[:2], "EDIT.EXE")            # the next volume file is missing

    def test_duplicate_name_is_an_error(self):
        with self.assertRaises(fdextract.ExtractError):
            fdextract.extract(fdextract.volumes(self.fd_dir), "COPYING")
        self.assertEqual(2, len(fdextract.extract_all(fdextract.volumes(self.fd_dir), "COPYING")))

    def run_tool(self, *args):
        return subprocess.run([sys.executable, os.path.join(HERE, "mkbootdisk.py")] + list(args),
                              capture_output=True, text=True)

    def test_cli_ok_and_listing(self):
        out = os.path.join(self.tmp.name, "out.img")
        r = self.run_tool(self.fd_dir, self.gw, out, "--basic", self.basic, "--license", self.lic)
        self.assertEqual(0, r.returncode, r.stdout)
        self.assertIn("LICENSE\\RP2ATU.TXT", r.stdout)
        self.assertIn("BIN\\CHKDSK.EXE", r.stdout)
        self.assertIn("free", r.stdout)
        with open(out, "rb") as f:
            self.assertEqual(self.img, f.read())

    def test_cli_missing_sources_skip(self):
        out = os.path.join(self.tmp.name, "skip.img")
        r = self.run_tool(os.path.join(self.tmp.name, "nowhere"), self.gw, out)
        self.assertEqual(77, r.returncode, r.stdout)
        r = self.run_tool(self.fd_dir, os.path.join(self.tmp.name, "NOGW.EXE"), out)
        self.assertEqual(77, r.returncode, r.stdout)
        self.assertFalse(os.path.exists(out))

    def test_cli_too_full_and_usage(self):
        out = os.path.join(self.tmp.name, "full.img")
        r = self.run_tool(self.fd_dir, self.gw, out, "--basic", self.basic, "--max-used-kb", "10")
        self.assertEqual(1, r.returncode, r.stdout)
        self.assertFalse(os.path.exists(out))
        self.assertEqual(2, self.run_tool(self.fd_dir, self.gw, out, "--kb", "360").returncode)
        self.assertEqual(2, self.run_tool(self.fd_dir, self.gw).returncode)

    def test_cli_version_and_licence_errors(self):
        out = os.path.join(self.tmp.name, "ver.img")
        r = self.run_tool(self.fd_dir, self.gw, out, "--basic", self.basic, "--version", "9.9.9")
        self.assertEqual(1, r.returncode, r.stdout)
        self.assertIn("Firmware version 9.9.9", r.stdout)
        r = self.run_tool(self.fd_dir, self.gw, out, "--basic", self.basic, "--license",
                          os.path.join(self.tmp.name, "NOLICENSE"))
        self.assertEqual(1, r.returncode, r.stdout)
        self.assertFalse(os.path.exists(out))
        self.assertEqual(2, self.run_tool(self.fd_dir, self.gw, out, "--version").returncode)


if __name__ == "__main__":
    unittest.main()
