"""rtcfile.py - checks of the simulated DS3231's file (rp2atu_host --rtc, the ctests rtc_*; U6a task 2).

usage: py rtcfile.py time <file> <YYYY-MM-DD> <HH:MM> [<seconds-window>]
       py rtcfile.py same <file> <ref-file> [--no-seconds]
       py rtcfile.py osf  <file> set|clear

The file is the text form of ds3231_sim: 19 two-digit hex numbers, the registers 00h-12h (00 seconds, 01 minutes, 02 hours,
03 weekday, 04 date, 05 month (bit 7 = century), 06 year, 0E control (bit 7 = EOSC), 0F status (bit 7 = OSF)).
  time  the clock reads that date and HH:MM with a seconds value below the window (default 60), 24 h mode, OSF and
        EOSC clear (a write by rtclock clears both)
  same  all registers equal to the reference file (--no-seconds: but register 00h)
  osf   the OSF bit of register 0Fh is set / clear
Exit code 0 = ok, 1 = check failed, 2 = usage / unreadable file."""
import sys


def load(path):
    with open(path, "r", encoding="ascii") as f:
        words = f.read().split()
    if len(words) != 19:
        raise ValueError("%s: %d numbers, want 19" % (path, len(words)))
    return [int(w, 16) for w in words]


def bcd(v):
    return (v >> 4) * 10 + (v & 15)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    cmd = argv[1]
    try:
        regs = load(argv[2])
        if cmd == "time" and len(argv) in (5, 6):
            window = int(argv[5]) if len(argv) == 6 else 60
            century = 2000 + 100 * (regs[5] >> 7) + bcd(regs[6])
            got = "%04d-%02d-%02d %02d:%02d" % (century, bcd(regs[5] & 0x1F), bcd(regs[4]), bcd(regs[2] & 0x3F),
                                                 bcd(regs[1]))
            sec = bcd(regs[0])
            want = argv[3] + " " + argv[4]
            ok = got == want and sec < window and not regs[2] & 0x40 and not regs[0x0F] & 0x80 and not regs[0x0E] & 0x80
            print("rtcfile time: %s:%02d (OSF %d, EOSC %d) want %s -> %s" % (got, sec, regs[0x0F] >> 7, regs[0x0E] >> 7,
                                                                           want, "ok" if ok else "FAIL"))
            return 0 if ok else 1
        if cmd == "same" and len(argv) in (4, 5):
            ref = load(argv[3])
            if len(argv) == 5 and argv[4] == "--no-seconds":
                regs[0] = ref[0] = 0
            ok = regs == ref
            print("rtcfile same: %s -> %s" % (" ".join("%02X" % r for r in regs), "ok" if ok else "FAIL"))
            return 0 if ok else 1
        if cmd == "osf" and len(argv) == 4 and argv[3] in ("set", "clear"):
            ok = bool(regs[0x0F] & 0x80) == (argv[3] == "set")
            print("rtcfile osf: status %02X want %s -> %s" % (regs[0x0F], argv[3], "ok" if ok else "FAIL"))
            return 0 if ok else 1
    except (OSError, ValueError) as e:
        print("rtcfile: %s" % e)
        return 2
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
