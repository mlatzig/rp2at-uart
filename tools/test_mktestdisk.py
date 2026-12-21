"""Tests for mktestdisk.py (H1 task 7), with a synthetic FreeDOS-like boot disk (no
external data needed): a boot sector with a recognisable marker, KERNEL.SYS in the root and COMMAND.COM in
FREEDOS\\BIN, as on the FreeDOS 1.4 floppy edition boot disk (x86BOOT.img)."""
import os
import struct
import subprocess
import sys
import tempfile
import unittest

import fat12
import mkfloppy
import mktestdisk

HERE = os.path.dirname(os.path.abspath(__file__))
BOOT_MARKER = b"FAKEBOOT-CODE"
AUTOEXEC_HEAD = b"@ECHO OFF\r\nPATH A:\\\r\n"


def _alloc(fs, data):
    """Allocates a cluster chain for data (at least one cluster); returns the first cluster."""
    csize = fs.spc * fs.bps
    need = max(1, (len(data) + csize - 1) // csize)
    clusters = [n for n in range(2, fs.nclusters + 2) if fs._fat_get(n) == 0][:need]
    for i, n in enumerate(clusters):
        fs._fat_set(n, clusters[i + 1] if i + 1 < len(clusters) else 0xFFF)
        off = fs._cluster_off(n)
        fs.img[off:off + csize] = data[i * csize:(i + 1) * csize].ljust(csize, b"\0")
    return clusters[0]


def _entry(name, attr, first, size):
    e = bytearray(32)
    e[0:11] = fat12._raw_name(name) if name not in (".", "..") else name.ljust(11).encode("ascii")
    e[11] = attr
    struct.pack_into("<HI", e, 26, first, size)
    return bytes(e)


def _mkdir_with_files(fs, parent_first, name, files):
    """Creates directory name (in the root if parent_first is None) holding files {name: data}; returns its cluster."""
    entries = [_entry(n, 0x20, _alloc(fs, d), len(d)) for n, d in files.items()]
    first = _alloc(fs, b"\0" * 512)
    raw = _entry(".", 0x10, first, 0) + _entry("..", 0x10, parent_first or 0, 0) + b"".join(entries)
    fs.img[fs._cluster_off(first):fs._cluster_off(first) + len(raw)] = raw
    if parent_first is None:
        slot = next(fs.root_off + i * 32 for i in range(fs.nroot) if fs.img[fs.root_off + i * 32] in (0, 0xE5))
        fs.img[slot:slot + 32] = _entry(name, 0x10, first, 0)
    return first


def fake_boot_disk(command_in_root=False, kernel=None):
    img = bytearray(mkfloppy.make_image(1440, "FD14-BOOT"))
    img[0x3E:0x3E + len(BOOT_MARKER)] = BOOT_MARKER
    fs = fat12.Fat12(img)
    fs.add_file("KERNEL.SYS", b"K" * 46485 if kernel is None else kernel)
    fs.add_file("FDCONFIG.SYS", b"MENU language menu\r\n")
    fs.add_file("FDAUTO.BAT", b"SETUP.BAT BOOT\r\n")
    fs.add_file("SETUP.BAT", b"@echo installer\r\n")
    bin_files = {"FC.EXE": b"F" * 14835, "MEM.EXE": b"M" * 15028}
    if command_in_root:
        fs.add_file("COMMAND.COM", b"R" * 3000)
    else:
        bin_files["COMMAND.COM"] = b"C" * 87772
    freedos = _mkdir_with_files(fs, None, "FREEDOS", {})
    bin_first = _mkdir_with_files(fs, freedos, "BIN", bin_files)
    # link BIN into FREEDOS
    off = fs._cluster_off(freedos) + 64
    fs.img[off:off + 32] = _entry("BIN", 0x10, bin_first, 0)
    return fs.bytes()


class MakeTestdiskTest(unittest.TestCase):
    def test_fake_disk_is_readable(self):
        fs = fat12.Fat12(fake_boot_disk())
        self.assertEqual(b"C" * 87772, fs.read_file("FREEDOS\\BIN\\COMMAND.COM"))

    def test_contains_boot_files_config_and_autoexec(self):
        fs = fat12.Fat12(mktestdisk.make_testdisk(fake_boot_disk()))
        names = sorted(n for n, attr, _f, _s in fs.entries() if not attr & 0x18)
        self.assertEqual(["AUTOEXEC.BAT", "COMMAND.COM", "FDCONFIG.SYS", "KERNEL.SYS"], names)
        self.assertEqual(b"K" * 46485, fs.read_file("KERNEL.SYS"))
        self.assertEqual(b"C" * 87772, fs.read_file("COMMAND.COM"))
        self.assertEqual(b"FILES=20\r\nBUFFERS=10\r\n", fs.read_file("FDCONFIG.SYS"))
        self.assertEqual(AUTOEXEC_HEAD + b"PCTEST /E9\r\n", fs.read_file("AUTOEXEC.BAT"))
        # no installer, no subdirectory, no menu
        self.assertIsNone(fs.find("FREEDOS"))
        self.assertIsNone(fs.find("SETUP.BAT"))
        self.assertIsNone(fs.find("FDAUTO.BAT"))

    def test_run_line(self):
        fs = fat12.Fat12(mktestdisk.make_testdisk(fake_boot_disk(), run="PCTEST /E9 /EXPECTFAIL"))
        self.assertEqual(AUTOEXEC_HEAD + b"PCTEST /E9 /EXPECTFAIL\r\n", fs.read_file("AUTOEXEC.BAT"))

    def test_several_run_lines_keep_their_order(self):
        fs = fat12.Fat12(mktestdisk.make_testdisk(fake_boot_disk(), run=["CPUBENCH /E9", "PCTEST /E9"]))
        self.assertEqual(AUTOEXEC_HEAD + b"CPUBENCH /E9\r\nPCTEST /E9\r\n", fs.read_file("AUTOEXEC.BAT"))

    def test_config_lines_appended_to_fdconfig(self):
        fs = fat12.Fat12(mktestdisk.make_testdisk(fake_boot_disk(), config=["DEVICE=STICK.SYS", "LASTDRIVE=Z"]))
        self.assertEqual(b"FILES=20\r\nBUFFERS=10\r\nDEVICE=STICK.SYS\r\nLASTDRIVE=Z\r\n",
                         fs.read_file("FDCONFIG.SYS"))
        with self.assertRaises(ValueError):
            mktestdisk.make_testdisk(fake_boot_disk(), config=["A\r\nB"])

    def test_run_line_must_be_one_printable_line(self):
        for bad in ("", "A\r\nB", "PCTEST\x1a"):
            with self.assertRaises(ValueError):
                mktestdisk.make_testdisk(fake_boot_disk(), run=bad)

    def test_kernel_first_and_boot_sector_kept(self):
        orig = fake_boot_disk()
        out = mktestdisk.make_testdisk(orig, kb=1440)
        self.assertEqual(1474560, len(out))
        self.assertEqual(orig[0:43], out[0:43])            # jump, OEM name, BPB
        self.assertEqual(orig[62:512], out[62:512])        # boot code, 55AAh
        self.assertEqual(b"TESTDISK   ", out[43:54])      # volume label in the extended BPB
        fs = fat12.Fat12(out)
        self.assertEqual(2, fs.find("KERNEL.SYS")[1])     # KERNEL.SYS contiguous from cluster 2
        labels = [n for n, attr, _f, _s in fs.entries() if attr & 0x08]
        self.assertEqual(["TESTDISK"], labels)

    def test_720k_default(self):
        """U5 task 3: 720 KB by default - the BPB of the 720 KB format, the boot code and the label as at 1.44 MB."""
        orig = fake_boot_disk()
        out = mktestdisk.make_testdisk(orig)
        self.assertEqual(737280, len(out))
        self.assertEqual(orig[0:11], out[0:11])            # jump, OEM name
        self.assertEqual(mkfloppy.make_image(720, "X")[11:36], out[11:36])   # BPB of 720 KB
        self.assertEqual(orig[36:43], out[36:43])
        self.assertEqual(orig[62:512], out[62:512])
        self.assertEqual(b"TESTDISK   ", out[43:54])
        fs = fat12.Fat12(out)
        self.assertEqual((112, 3, 0xF9), (fs.nroot, fs.spf, fs.media))
        self.assertEqual(2, fs.find("KERNEL.SYS")[1])
        self.assertEqual(b"C" * 87772, fs.read_file("COMMAND.COM"))
        with self.assertRaises(ValueError):
            mktestdisk.make_testdisk(orig, kb=360)

    def test_command_com_from_root_if_present(self):
        fs = fat12.Fat12(mktestdisk.make_testdisk(fake_boot_disk(command_in_root=True)))
        self.assertEqual(b"R" * 3000, fs.read_file("COMMAND.COM"))

    def test_from_boot_files(self):
        # more files from the boot disk (FREEDOS\\BIN or root)
        fs = fat12.Fat12(mktestdisk.make_testdisk(fake_boot_disk(), from_boot=["fc.exe", "MEM.EXE"]))
        self.assertEqual(b"F" * 14835, fs.read_file("FC.EXE"))
        self.assertEqual(b"M" * 15028, fs.read_file("MEM.EXE"))
        with self.assertRaises(FileNotFoundError):
            mktestdisk.make_testdisk(fake_boot_disk(), from_boot=["NOPE.EXE"])

    def test_added_files_in_root(self):
        fs = fat12.Fat12(mktestdisk.make_testdisk(fake_boot_disk(), [("pctest.com", b"\x90\xC3")]))
        self.assertEqual(b"\x90\xC3", fs.read_file("PCTEST.COM"))

    def test_added_file_must_not_replace_a_boot_file(self):
        with self.assertRaises(ValueError):
            mktestdisk.make_testdisk(fake_boot_disk(), [("COMMAND.COM", b"x")])

    def test_not_a_144_disk(self):
        with self.assertRaises(ValueError):
            mktestdisk.make_testdisk(mkfloppy.make_image(720, "SMALL"))


class CommandLineTest(unittest.TestCase):
    def run_tool(self, *args):
        return subprocess.run([sys.executable, os.path.join(HERE, "mktestdisk.py")] + list(args),
                              capture_output=True, text=True)

    def test_writes_image_with_run_line_and_added_files(self):
        with tempfile.TemporaryDirectory() as d:
            orig = os.path.join(d, "x86BOOT.img")
            fake = fake_boot_disk()
            with open(orig, "wb") as f:
                f.write(fake)
            add = os.path.join(d, "pctest.com")
            with open(add, "wb") as f:
                f.write(b"\xC3")
            out = os.path.join(d, "testdisk.img")
            r = self.run_tool(orig, out, "--run", "PCTEST /E9 /EXPECTFAIL", "--add", add)
            self.assertEqual(0, r.returncode, r.stdout + r.stderr)
            with open(out, "rb") as f:
                fs = fat12.Fat12(f.read())
            self.assertEqual(b"\xC3", fs.read_file("PCTEST.COM"))
            self.assertEqual(AUTOEXEC_HEAD + b"PCTEST /E9 /EXPECTFAIL\r\n", fs.read_file("AUTOEXEC.BAT"))
            r = self.run_tool(orig, out, "--run", "CPUBENCH /E9", "--run", "PCTEST /E9", "--add", add)
            self.assertEqual(0, r.returncode, r.stdout + r.stderr)
            with open(out, "rb") as f:
                fs = fat12.Fat12(f.read())
            self.assertEqual(AUTOEXEC_HEAD + b"CPUBENCH /E9\r\nPCTEST /E9\r\n", fs.read_file("AUTOEXEC.BAT"))
            r = self.run_tool(orig, out, "--config", "DEVICE=STICK.SYS", "--run", "STICKTST /E9", "--add", add)
            self.assertEqual(0, r.returncode, r.stdout + r.stderr)
            with open(out, "rb") as f:
                fs = fat12.Fat12(f.read())
            self.assertTrue(fs.read_file("FDCONFIG.SYS").endswith(b"BUFFERS=10\r\nDEVICE=STICK.SYS\r\n"))
            self.assertEqual(AUTOEXEC_HEAD + b"STICKTST /E9\r\n", fs.read_file("AUTOEXEC.BAT"))
            with open(orig, "rb") as f:
                self.assertEqual(fake, f.read())   # the original is only read

    def test_missing_original_exits_77(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "testdisk.img")
            r = self.run_tool(os.path.join(d, "missing.img"), out)
            self.assertEqual(77, r.returncode)
            self.assertFalse(os.path.exists(out))

    def test_missing_added_file_is_an_error(self):
        with tempfile.TemporaryDirectory() as d:
            orig = os.path.join(d, "x86BOOT.img")
            with open(orig, "wb") as f:
                f.write(fake_boot_disk())
            r = self.run_tool(orig, os.path.join(d, "testdisk.img"), "--add", os.path.join(d, "nope.com"))
            self.assertEqual(1, r.returncode)

    def test_usage_errors(self):
        self.assertEqual(2, self.run_tool().returncode)
        self.assertEqual(2, self.run_tool("a.img").returncode)
        self.assertEqual(2, self.run_tool("-x", "a.img", "b.img").returncode)
        self.assertEqual(2, self.run_tool("a.img", "b.img", "--run").returncode)
        self.assertEqual(2, self.run_tool("a.img", "b.img", "--add").returncode)
        self.assertEqual(2, self.run_tool("a.img", "b.img", "--config").returncode)
        self.assertEqual(2, self.run_tool("a.img", "b.img", "--kb", "360").returncode)
        self.assertEqual(0, self.run_tool("--help").returncode)


class FastKernelTest(unittest.TestCase):
    """--fast-kernel: the CONFIG block of KERNEL.SYS (signature + size word + fields) gets SKIPCONFIGSECONDS = -1."""

    # as in the real kernel 2043: jmp short, "CONFIG", size 6, DLASORT, SHOWDRIVE, SKIPCONFIGSECONDS (2), FORCELBA,
    # GLOBALENABLELBA, BootHarddiskSeconds
    BLOCK = b"CONFIG" + bytes([6, 0, 0, 1, 2, 0, 1, 7])

    def kernel(self, block=None, size=3000):
        k = bytearray(b"\x90" * size)
        k[0:2] = b"\xEB\x1B"
        blk = self.BLOCK if block is None else block
        k[2:2 + len(blk)] = blk
        return bytes(k)

    def test_patches_skipconfigseconds_and_boothd(self):
        out = mktestdisk.patch_kernel_config(self.kernel())
        self.assertEqual(b"CONFIG" + bytes([6, 0, 0, 1, 0xFF, 0, 1, 0]), out[2:16])
        self.assertEqual(self.kernel()[:2], out[:2])
        self.assertEqual(self.kernel()[16:], out[16:])      # nothing else changes

    def test_short_block_without_boothd_field(self):
        out = mktestdisk.patch_kernel_config(self.kernel(b"CONFIG" + bytes([5, 0, 0, 1, 2, 0, 1]) + b"\x77"))
        self.assertEqual(b"CONFIG" + bytes([5, 0, 0, 1, 0xFF, 0, 1, 0x77]), out[2:16])

    def test_no_signature_is_an_error(self):
        with self.assertRaises(ValueError):
            mktestdisk.patch_kernel_config(b"K" * 3000)

    def test_signature_with_bad_size_is_an_error(self):
        for size in (0, 2, 33, 0xFFFF):
            with self.assertRaises(ValueError, msg=str(size)):
                mktestdisk.patch_kernel_config(self.kernel(b"CONFIG" + size.to_bytes(2, "little") + b"\x00" * 8))

    def test_two_blocks_are_an_error(self):
        k = self.kernel() + self.BLOCK + b"\x00" * 8
        with self.assertRaises(ValueError):
            mktestdisk.patch_kernel_config(k)

    def test_make_testdisk_patches_only_the_kernel(self):
        boot = fake_boot_disk(kernel=self.kernel())
        fs = fat12.Fat12(mktestdisk.make_testdisk(boot, fast_kernel=True))
        self.assertEqual(mktestdisk.patch_kernel_config(self.kernel()), fs.read_file("KERNEL.SYS"))
        self.assertEqual(b"C" * 87772, fs.read_file("COMMAND.COM"))
        plain = fat12.Fat12(mktestdisk.make_testdisk(boot))
        self.assertEqual(self.kernel(), plain.read_file("KERNEL.SYS"))

    def test_make_testdisk_without_block_aborts(self):
        with self.assertRaises(ValueError):
            mktestdisk.make_testdisk(fake_boot_disk(), fast_kernel=True)

    def test_tool_option(self):
        with tempfile.TemporaryDirectory() as d:
            orig = os.path.join(d, "x86BOOT.img")
            with open(orig, "wb") as f:
                f.write(fake_boot_disk(kernel=self.kernel()))
            out = os.path.join(d, "t.img")
            tool = os.path.join(HERE, "mktestdisk.py")
            r = subprocess.run([sys.executable, tool, orig, out, "--fast-kernel"], capture_output=True, text=True)
            self.assertEqual(0, r.returncode, r.stdout + r.stderr)
            with open(out, "rb") as f:
                fs = fat12.Fat12(f.read())
            self.assertEqual(0xFF, fs.read_file("KERNEL.SYS")[2 + 6 + 2 + 2])
            with open(orig, "wb") as f:
                f.write(fake_boot_disk())
            plain = os.path.join(d, "p.img")
            r = subprocess.run([sys.executable, tool, orig, plain, "--fast-kernel"], capture_output=True, text=True)
            self.assertEqual(1, r.returncode)
            self.assertIn("CONFIG", r.stdout)
            self.assertFalse(os.path.exists(plain))


if __name__ == "__main__":
    unittest.main()
