"""mktestdisk.py - the RP2AT-UART test floppy (H1 task 7).

usage: py mktestdisk.py <freedos_boot_img> <out_img> [--kb 720|1440] [--config "LINE" ...] [--run "COMMAND LINE" ...]
                         [--from-boot NAME ...] [--fast-kernel] [--add FILE ...]
       py mktestdisk.py -h | --help

  <freedos_boot_img>  FreeDOS 1.4 floppy edition boot disk (x86BOOT.img, 1.44 MB); only read
  <out_img>           the new image (replaced if it exists)
  --kb N              its size: 720 (default since U5 task 3 - the test firmware with its embedded floppy must end
                      below the drive B: region of the program flash) or 1440
  --config "LINE"     a line appended to FDCONFIG.SYS (e.g. "DEVICE=STICK.SYS"); may be given several times
  --run "LINE"        a command AUTOEXEC.BAT runs (default one line, "PCTEST /E9"); may be given several times,
                      the lines run in that order (e.g. --run "CPUBENCH /E9" --run "PCTEST /E9")
  --from-boot NAME    one more file copied from the original boot disk (FREEDOS\\BIN\\NAME or the root, e.g.
                      FORMAT.EXE or SYS.COM for a DOS installation); may be given several times
  --fast-kernel       patch the CONFIG block of KERNEL.SYS (found by its "CONFIG" signature): SKIPCONFIGSECONDS = -1
                      (no F5/F8 prompt at all) and BootHarddiskSeconds = 0; aborts if the block is not found
  --add FILE ...      more files for the root directory (8.3 names; the name is upper-cased), e.g. PCTEST.COM

The image is a fresh FAT12 floppy (tools/mkfloppy.py) of that size with the original boot sector (FreeDOS boot code;
the BPB of the chosen format, the volume label TESTDISK) and, in this order, in the root directory:
  KERNEL.SYS    from the original root (first, so it starts at cluster 2)
  COMMAND.COM   FreeCOM, from the original root or, as on the 1.4 boot disk, from FREEDOS\\BIN (read with
                tools/fat12.py, which follows subdirectories)
  FDCONFIG.SYS  FILES=20, BUFFERS=10 (no SWITCHES line: every one costs ~80 ms; without --fast-kernel pass --config "SWITCHES=/F" to avoid the 2 s F5/F8 pause) - no language menu;
                no SHELL line, so the kernel starts \\COMMAND.COM /P; then the --config lines
  AUTOEXEC.BAT  @ECHO OFF, PATH A:\\, then the --run line - no installer, nothing interactive
  the --add files

The test program ends the host runner (and the test build) with "[exit N]" on port E9h; after it DOS just shows
its prompt. The FreeDOS files keep their licences (GPL); the image is a build product only (build directory, never
committed).

Exit codes: 0 ok, 1 error (file missing on the boot disk or for --add, name clash, disk full), 2 usage,
77 the original boot disk is missing (ctest SKIP_RETURN_CODE).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fat12  # noqa: E402
import mkfloppy  # noqa: E402

LABEL = b"TESTDISK   "
SIZES = (720, 1440)
DEFAULT_RUN = "PCTEST /E9"
# (name on the test disk, places on the original boot disk, tried in this order)
FROM_BOOT = (
    ("KERNEL.SYS", ("KERNEL.SYS",)),
    ("COMMAND.COM", ("COMMAND.COM", "FREEDOS\\BIN\\COMMAND.COM")),
)
FDCONFIG = (b"FILES=20\r\n"
            b"BUFFERS=10\r\n")
AUTOEXEC_HEAD = (b"@ECHO OFF\r\n"
                 b"PATH A:\\\r\n")

# The FreeDOS kernel's CONFIG block (kernel/kernel.asm, right behind the first jump):
#   "CONFIG" (6 bytes), a word = the size of the field area, then the fields
#   +0 DLASORTBYDRIVENO, +1 INITDISKSHOWDRIVEASSIGNMENT, +2 SKIPCONFIGSECONDS (signed; -1 = no prompt),
#   +3 FORCELBA, +4 GLOBALENABLELBASUPPORT, +5 BOOTHARDDISKSECONDS (kernel 2043: size 6)
CONFIG_SIG = b"CONFIG"
CONFIG_SKIP = 2
CONFIG_BOOTHD = 5
CONFIG_SIZE_MAX = 32


def patch_kernel_config(kernel):
    """KERNEL.SYS (bytes) with SKIPCONFIGSECONDS = -1 and (if the block has the field) BootHarddiskSeconds = 0.
    The block is found by its signature: "CONFIG" followed by a size word of 3..32 (the field area must at least reach
    SKIPCONFIGSECONDS) that fits into the file; exactly one such place must exist, else ValueError (no blind patching)."""
    hits = []
    pos = kernel.find(CONFIG_SIG)
    while pos >= 0:
        at = pos + len(CONFIG_SIG)
        if at + 2 <= len(kernel):
            size = kernel[at] | kernel[at + 1] << 8
            if CONFIG_SKIP < size <= CONFIG_SIZE_MAX and at + 2 + size <= len(kernel):
                hits.append((at + 2, size))
        pos = kernel.find(CONFIG_SIG, pos + 1)
    if len(hits) != 1:
        raise ValueError("KERNEL.SYS: %s CONFIG block (signature + size word) found, expected exactly one - "
                         "refusing to patch (--fast-kernel)" % ("no" if not hits else "%d" % len(hits)))
    base, size = hits[0]
    out = bytearray(kernel)
    out[base + CONFIG_SKIP] = 0xFF
    if size > CONFIG_BOOTHD:
        out[base + CONFIG_BOOTHD] = 0
    return bytes(out)


def _lines(lines, what):
    """The lines (each one line of printable ASCII) as bytes, each ended by CR LF."""
    body = b""
    for line in lines:
        if not line or any(c in line for c in "\r\n") or not all(0x20 <= ord(c) < 0x7F for c in line):
            raise ValueError("%s needs one line of printable ASCII: %r" % (what, line))
        body += line.encode("ascii") + b"\r\n"
    return body


def fdconfig(config=()):
    """FDCONFIG.SYS (bytes): the fixed lines, then the config lines in order."""
    return FDCONFIG + _lines(config, "--config")


def autoexec(run):
    """AUTOEXEC.BAT (bytes) running the command line run (ASCII, one line) or the list of lines, in order."""
    lines = [run] if isinstance(run, str) else list(run)
    if not lines:
        raise ValueError("--run needs at least one line")
    return AUTOEXEC_HEAD + _lines(lines, "--run")


def _from_boot(orig, places):
    for path in places:
        r = orig.find(path)
        if r is not None and not r[0] & 0x18:
            return orig.read_file(path)
    raise FileNotFoundError("none of %s on the boot disk" % ", ".join(places))


def make_testdisk(boot_img, add=(), run=DEFAULT_RUN, config=(), from_boot=(), fast_kernel=False, kb=720):
    """The test disk image (bytes, kb = 720 or 1440 KB) from the original boot disk image (bytes), extra files
    [(name, data), ...], the command line(s) AUTOEXEC.BAT runs, the lines appended to FDCONFIG.SYS and the names of
    more files to take from the boot disk (fast_kernel: patch_kernel_config; FREEDOS\\BIN or root)."""
    if kb not in SIZES:
        raise ValueError("unsupported size %d KB (720 or 1440)" % kb)
    orig = fat12.Fat12(boot_img)
    if len(boot_img) != 1474560 or (orig.nroot, orig.spf, orig.media) != (224, 9, 0xF0):
        raise ValueError("not a 1.44 MB boot disk with the standard format")
    img = bytearray(mkfloppy.make_image(kb, LABEL.decode().strip()))
    fresh_bpb = bytes(img[11:36])
    img[0:512] = boot_img[0:512]
    img[11:36] = fresh_bpb      # the BPB of the chosen format (the FreeDOS boot code reads it)
    if img[38] in (0x28, 0x29):
        img[43:54] = LABEL
    fs = fat12.Fat12(img)
    files = [(name, _from_boot(orig, places)) for name, places in FROM_BOOT]
    if fast_kernel:
        files = [(n, patch_kernel_config(d) if n == "KERNEL.SYS" else d) for n, d in files]
    files += [("FDCONFIG.SYS", fdconfig(config)), ("AUTOEXEC.BAT", autoexec(run))]
    for name in from_boot:
        name = name.upper()
        files.append((name, _from_boot(orig, (name, "FREEDOS\\BIN\\" + name))))
    taken = {n for n, _ in files}
    for name, data in add:
        name = name.upper()
        if name in taken:
            raise ValueError("%s is already on the test disk" % name)
        taken.add(name)
        files.append((name, data))
    for name, data in files:
        fs.add_file(name, data)
    return fs.bytes()


def main(argv):
    args = list(argv[1:])
    if "-h" in args or "--help" in args:
        print(__doc__)
        return 0
    add_paths = []
    if "--add" in args:
        i = args.index("--add")
        add_paths = args[i + 1:]
        del args[i:]
        if not add_paths:
            print("--add needs at least one file")
            return 2
    config = []
    while "--config" in args:
        i = args.index("--config")
        if i + 1 >= len(args):
            print("--config needs a line")
            return 2
        config.append(args[i + 1])
        del args[i:i + 2]
    kb = 720
    if "--kb" in args:
        i = args.index("--kb")
        if i + 1 >= len(args) or not args[i + 1].isdigit() or int(args[i + 1]) not in SIZES:
            print("--kb must be 720 or 1440")
            return 2
        kb = int(args[i + 1])
        del args[i:i + 2]
    fast_kernel = "--fast-kernel" in args
    if fast_kernel:
        args.remove("--fast-kernel")
    from_boot = []
    while "--from-boot" in args:
        i = args.index("--from-boot")
        if i + 1 >= len(args):
            print("--from-boot needs a file name")
            return 2
        from_boot.append(args[i + 1])
        del args[i:i + 2]
    run = []
    while "--run" in args:
        i = args.index("--run")
        if i + 1 >= len(args):
            print("--run needs a command line")
            return 2
        run.append(args[i + 1])
        del args[i:i + 2]
    run = run or [DEFAULT_RUN]
    if len(args) != 2 or any(a.startswith("-") for a in args + add_paths):
        print(__doc__)
        return 2
    boot, out = args
    if not os.path.isfile(boot):
        print("SKIP: FreeDOS boot disk %s not found (run tools/fetch_third_party.py)" % boot)
        return 77
    add = []
    for path in add_paths:
        if not os.path.isfile(path):
            print("missing %s" % path)
            return 1
        with open(path, "rb") as f:
            add.append((os.path.basename(path), f.read()))
    with open(boot, "rb") as f:
        boot_img = f.read()
    try:
        data = make_testdisk(boot_img, add, run, config, from_boot, fast_kernel, kb)
    except (ValueError, OSError) as e:
        print("mktestdisk: %s" % e)
        return 1
    with open(out, "wb") as f:
        f.write(data)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
