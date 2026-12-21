#!/usr/bin/env python3
"""uartctl.py - PC side of the rp2at-uart bench (run with `py`, needs pyserial).

  py tools/uartctl.py cmd "<bench command>"      one line to the bench (USB-CDC), prints the answer up to ok:/FAIL:
  py tools/uartctl.py bench --baud 921600[,..] [--kb 256] [--seed 1]
  py tools/uartctl.py bench --sweep              = --baud 921600,1500000,2000000
  py tools/uartctl.py keys [--s 30]              log the key sequences PuTTY sends
  py tools/uartctl.py cdc "<command>" [--timeout 1.5]
                                                 rp2atu (interactive firmware): one line to its CDC command console
                                                 (screen, reset, setup, keys <text>, help); prints what arrives -
                                                 "screen" up to its "screen end" line, else until --timeout s pass
  py tools/uartctl.py selftest                   no board needed

Ports are found by USB VID/PID (never hardcode COM numbers): bench console (CDC) 2E8A:000A, board CH340 1A86:7523.
--cdc COMx / --uart COMx override. Several matches -> abort and list them.
The pattern is the bench's xorshift32 stream (include/rp2atu/pattern.h).
"""
import argparse
import sys
import threading
import time

CDC_VIDPID = (0x2E8A, 0x000A)
UART_VIDPID = (0x1A86, 0x7523)
SWEEP = [921600, 1500000, 2000000]


# ---------------------------------------------------------------- pattern (same as ru_pat_*)
def pat_bytes(n, seed, state=None):
    """n bytes of the xorshift32 stream; returns (bytes, state). Seed 0 is 1."""
    x = (seed or 1) if state is None else state
    out = bytearray(n)
    for i in range(n):
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        out[i] = x & 0xFF
    return bytes(out), x


def count_diff(a, b):
    """Mismatching positions; a length difference counts as mismatches."""
    n = min(len(a), len(b))
    bad = sum(1 for i in range(n) if a[i] != b[i])
    return bad + abs(len(a) - len(b))


# ---------------------------------------------------------------- answer parsing
def parse_kv(line):
    """'ok: rx 1024 errors 0 overrun 0 framing 0 in 5000 us' -> {'rx': '1024', 'errors': '0', ...}
    (a key is a non-numeric token followed by a number)."""
    toks = line.split(None, 1)[1].replace(",", " ").split() if " " in line else []
    d = {}
    for i in range(len(toks) - 1):
        if not toks[i].isdigit() and toks[i + 1].isdigit():
            d[toks[i]] = toks[i + 1]
    return d


# ---------------------------------------------------------------- ports
def find_port(vid, pid, what, override):
    import serial.tools.list_ports as lp
    if override:
        return override
    found = [p for p in lp.comports() if p.vid == vid and p.pid == pid]
    if len(found) == 1:
        return found[0].device
    allp = "\n".join("  %s  %04X:%04X  %s" % (p.device, p.vid or 0, p.pid or 0, p.description) for p in lp.comports())
    if not found:
        sys.exit("no %s port (%04X:%04X) found; ports:\n%s" % (what, vid, pid, allp))
    sys.exit("several %s ports (%04X:%04X): %s; use the override option. Ports:\n%s"
             % (what, vid, pid, ", ".join(p.device for p in found), allp))


class Bench:
    """Line-oriented access to the bench console."""

    def __init__(self, port):
        import serial
        self.s = serial.Serial(port, 115200, timeout=0.2)
        self.buf = b""

    def start(self, line):
        self.s.reset_input_buffer()
        self.buf = b""
        self.s.write(line.encode("ascii") + b"\r")
        self.s.flush()

    def read_line(self, deadline):
        """Next complete line or None at the deadline."""
        while True:
            for sep in (b"\r\n", b"\n"):
                i = self.buf.find(sep)
                if i >= 0:
                    line = self.buf[:i].decode("latin-1")
                    self.buf = self.buf[i + len(sep):]
                    return line
            if time.time() > deadline:
                return None
            self.buf += self.s.read(256)

    def wait(self, pred, timeout, lines):
        end = time.time() + timeout
        while True:
            line = self.read_line(end)
            if line is None:
                return None
            lines.append(line)
            if pred(line):
                return line

    def finish(self, timeout, lines):
        """Reads up to the ok:/FAIL: line (None on timeout)."""
        return self.wait(lambda l: l.startswith("ok:") or l.startswith("FAIL:"), timeout, lines)

    def run(self, line, timeout=10.0):
        lines = []
        self.start(line)
        res = self.finish(timeout, lines)
        return res, lines


# ---------------------------------------------------------------- bench
class Reader(threading.Thread):
    """Reads n bytes (or until the deadline) from the CH340 port in its own thread."""

    def __init__(self, ser, n, timeout):
        super().__init__(daemon=True)
        self.ser, self.n, self.end = ser, n, time.time() + timeout
        self.data = bytearray()
        self.t_last = None

    def run(self):
        while len(self.data) < self.n and time.time() < self.end:
            chunk = self.ser.read(min(self.n - len(self.data), 65536))
            if chunk:
                self.data += chunk
                self.t_last = time.time()


def read_exact(ser, n, timeout):
    data = bytearray()
    end = time.time() + timeout
    while len(data) < n and time.time() < end:
        chunk = ser.read(min(n - len(data), 65536))
        if chunk:
            data += chunk
    return bytes(data)


HDR = "%-9s %-9s %5s %9s %9s %7s  %s" % ("baud", "direction", "KB", "time s", "KB/s", "errors", "note")


def print_row(row):
    baud, d, kb, t, e, note = row
    rate = "n/a" if e == -1 or not t else "%.1f" % (kb / t)
    print("%-9d %-9s %5d %9.3f %9s %7s  %s" % (baud, d, kb, t, rate, e, note), flush=True)


def do_bench(args):
    import serial
    b = Bench(find_port(*CDC_VIDPID, "bench console", args.cdc))
    uport = find_port(*UART_VIDPID, "CH340", args.uart)
    ser = serial.Serial(uport, 115200, timeout=0.2, write_timeout=5, rtscts=False, dsrdtr=False, xonxoff=False)
    if args.rxbuf:
        try:
            ser.set_buffer_size(rx_size=1 << 20, tx_size=1 << 20)
        except Exception as e:
            print("set_buffer_size failed: %s" % e, flush=True)
    n = args.kb * 1024
    ok_all = True
    print(HDR, flush=True)

    def emit(row, good):
        nonlocal ok_all
        print_row(row)
        ok_all &= good

    for baud in args.bauds:
        res, _ = b.run("u baud %d" % baud)
        if not res or not res.startswith("ok:"):
            print("baud %d: bench refused: %s" % (baud, res), flush=True)
            ok_all = False
            continue
        dev = res.split("deviation", 1)[-1].strip()
        try:
            ser.baudrate = baud
        except Exception as e:  # driver may refuse the rate
            print("baud %d: CH340 port refused: %s" % (baud, e), flush=True)
            ok_all = False
            continue
        est = n * 10.0 / baud
        print("== %d baud (Pico deviation %s), %d KB, rxbuf %s" % (baud, dev, args.kb, "1 MB" if args.rxbuf else "default"),
              flush=True)

        # Pico -> PC (reader thread)
        want, _ = pat_bytes(n, args.seed)
        ser.reset_input_buffer()
        rd = Reader(ser, n, est * 2 + 3)
        rd.start()
        b.start("u tx %d %d" % (n, args.seed))
        t0 = time.time()
        rd.join(est * 2 + 5)
        got = bytes(rd.data)
        t1 = rd.t_last or time.time()
        lines = []
        r = b.finish(5, lines)
        good_r = bool(r and r.startswith("ok:"))
        us = int(parse_kv(r).get("in", 0)) if good_r else 0
        bad = count_diff(got, want)
        note = "" if good_r else "no ok"
        if len(got) != n:
            note = ("LOSS: got %d of %d bytes " % (len(got), n)) + note
        emit((baud, "Pico->PC", args.kb, us / 1e6 if us else (t1 - t0), bad, note.strip()), bad == 0 and good_r)

        # PC -> Pico: arm first, then send
        tmo = int((est * 3 + 3) * 1000)
        lines = []
        b.start("u rx %d %d %d" % (n, args.seed, tmo))
        armed = b.wait(lambda l: l.strip() == "armed" or l.startswith("FAIL:"), 5, lines)
        if armed is None or armed.startswith("FAIL:"):
            emit((baud, "PC->Pico", args.kb, 0, -1, "not armed: %s" % armed), False)
            continue
        try:
            for off in range(0, n, 4096):  # chunks: a single write would hit write_timeout for big sizes
                ser.write(want[off:off + 4096])
            ser.flush()
        except Exception as e:
            print("write failed: %s" % e, flush=True)
        r = b.finish(est * 3 + 6, lines)
        if r and r.startswith("ok:"):
            kv = parse_kv(r)
            hard = int(kv["errors"]) + int(kv["lost"])
            note = "err %s lost %s | notes: ovr %s frm %s | %s" % (
                kv["errors"], kv["lost"], kv["overrun"], kv["framing"], r.split(" us", 1)[-1].strip())
            emit((baud, "PC->Pico", args.kb, int(kv["in"]) / 1e6, hard, note), hard == 0)
        else:
            emit((baud, "PC->Pico", args.kb, 0, -1, str(r)), False)

        # echo round trip in 4 KB blocks; first short/wrong block aborts the row
        secs = int(est * 2 + 5)
        lines = []
        b.start("u echo %d" % secs)
        armed = b.wait(lambda l: l.strip() == "armed" or l.startswith("FAIL:"), 5, lines)
        if armed is None or armed.startswith("FAIL:"):
            emit((baud, "echo", args.kb, 0, -1, "not armed: %s" % armed), False)
            continue
        ser.reset_input_buffer()
        state = None
        bad = 0
        loss = None
        t0 = time.time()
        row_end = t0 + est * 4 + 10
        sent = 0
        while sent < n:
            m = min(4096, n - sent)
            blk, state = pat_bytes(m, args.seed, state)
            try:
                ser.write(blk)
            except Exception as e:
                loss = "write failed: %s" % e
                break
            back = read_exact(ser, m, m * 10.0 / baud * 3 + 0.5)
            d = count_diff(back, blk)
            if d:
                bad += d
                loss = "LOSS at block offset %d (got %d of %d bytes, %d wrong)" % (sent, len(back), m, d)
                break
            sent += m
            if time.time() > row_end:
                loss = "row deadline at %d bytes" % sent
                break
        t1 = time.time()
        # Pico ends 500 ms after the last byte; if nothing was echoed yet it keeps going until <secs>
        r = b.finish(secs + 5 if (not loss or sent == 0) else 5, lines)
        ser.reset_input_buffer()
        good_r = bool(r and r.startswith("ok:"))
        note = (loss + "; " if loss else "") + (r if r else "no ok")
        emit((baud, "echo", args.kb, t1 - t0, -1 if loss else bad, note),
             bad == 0 and not loss and good_r)

    print("RESULT:", "OK" if ok_all else "ERRORS", flush=True)
    return 0 if ok_all else 1


def do_cmd(args):
    b = Bench(find_port(*CDC_VIDPID, "bench console", args.cdc))
    res, lines = b.run(args.line, args.timeout)
    for l in lines:
        print(l)
    if res is None:
        print("(timeout, no ok:/FAIL: line)")
        return 2
    return 0 if res.startswith("ok:") else 1


# ---------------------------------------------------------------- keys
def do_keys(args):
    """Runs `v keys <s>` on the bench and prints the key packets live (the CH340 port stays free for PuTTY)."""
    b = Bench(find_port(*CDC_VIDPID, "bench console", args.cdc))
    b.start("v keys %d" % args.s)
    end = time.time() + args.s + 5.0
    while True:
        line = b.read_line(end)
        if line is None:
            print("(timeout, no ok:/FAIL: line)")
            return 2
        print(line)
        if line.startswith("ok:") or line.startswith("FAIL:"):
            return 0 if line.startswith("ok:") else 1


# ---------------------------------------------------------------- rp2atu CDC command console
def do_cdc(args):
    """One command to the rp2atu CDC console (the port is opened with DTR set - the firmware's stdio needs it for its
    output). "screen": prints only the begin line, the 25 rows and the end line (exit 2 if "screen end" does not come
    within 5 s); every other command: everything that arrives within --timeout seconds (console lines included)."""
    import serial
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    port = find_port(*CDC_VIDPID, "rp2atu console", args.cdc)
    s = serial.Serial(port, 115200, timeout=0.1)  # never 1200 baud: that is the SDK's reset-to-BOOTSEL request
    s.dtr = True
    is_screen = args.line.strip().lower() == "screen"
    s.write(args.line.encode("ascii") + b"\r")
    s.flush()
    end = time.time() + (5.0 if is_screen else args.timeout)
    buf = b""
    in_screen = False
    while time.time() < end:
        buf += s.read(4096)
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            line = raw.rstrip(b"\r").decode("utf-8", errors="replace")
            if not is_screen:
                print(line)
                continue
            if line.startswith("RP2ATU: screen begin"):
                in_screen = True
            if in_screen:
                print(line)
            if in_screen and line == "RP2ATU: screen end":
                return 0
    if buf and not is_screen:
        print(buf.decode("utf-8", errors="replace"))
    if is_screen:
        print("(timeout, no \"RP2ATU: screen end\" line)")
        return 2
    return 0


# ---------------------------------------------------------------- selftest
def do_selftest(_args):
    fails = 0

    def check(name, cond):
        nonlocal fails
        print("%-40s %s" % (name, "ok" if cond else "FAIL"))
        fails += 0 if cond else 1

    check("seed 1 first byte 0x21", pat_bytes(1, 1)[0] == b"\x21")
    check("seed 0 == seed 1", pat_bytes(16, 0)[0] == pat_bytes(16, 1)[0])
    a, st = pat_bytes(10, 5)
    b2, _ = pat_bytes(10, 5, st)
    check("stream continues across blocks", a + b2 == pat_bytes(20, 5)[0])
    d = bytearray(pat_bytes(300, 7)[0])
    d[10] ^= 1
    d[299] ^= 0x80
    check("count_diff", count_diff(bytes(d), pat_bytes(300, 7)[0]) == 2)
    check("count_diff length", count_diff(b"abc", b"ab") == 1)
    kv = parse_kv("ok: rx 1024 errors 0 overrun 2 framing 3 in 5000 us")
    check("parse_kv rx", kv["rx"] == "1024" and kv["overrun"] == "2" and kv["in"] == "5000")
    check("parse_kv echo", parse_kv("ok: echo 4096 bytes, overrun 0 lost 2")["lost"] == "2")
    print("selftest:", "OK" if not fails else "%d FAILED" % fails)
    return 1 if fails else 0


def main():
    sys.stdout.reconfigure(line_buffering=True)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cdc", help="bench console port (default: by VID/PID 2E8A:000A)")
    ap.add_argument("--uart", help="CH340 port (default: by VID/PID 1A86:7523)")
    sub = ap.add_subparsers(dest="sub", required=True)
    c = sub.add_parser("cmd")
    c.add_argument("line")
    c.add_argument("--timeout", type=float, default=30.0)
    c.set_defaults(fn=do_cmd)
    bp = sub.add_parser("bench")
    bp.add_argument("--baud", help="comma separated list, e.g. 921600,2000000")
    bp.add_argument("--sweep", action="store_true", help="921600,1500000,2000000")
    bp.add_argument("--kb", type=int, default=256)
    bp.add_argument("--seed", type=int, default=1)
    bp.add_argument("--rxbuf", action=argparse.BooleanOptionalAction, default=True,
                    help="1 MB driver buffers on the CH340 port (default on, --no-rxbuf = driver default)")
    bp.set_defaults(fn=do_bench)
    st = sub.add_parser("selftest")
    st.set_defaults(fn=do_selftest)
    kp = sub.add_parser("keys")
    kp.add_argument("--s", type=int, default=30, help="seconds to log (default 30)")
    kp.set_defaults(fn=do_keys)
    cp = sub.add_parser("cdc")
    cp.add_argument("line", help='e.g. "screen", "setup", "keys dir{ENTER}"')
    cp.add_argument("--timeout", type=float, default=1.5, help="seconds to print the reply (not for screen)")
    cp.set_defaults(fn=do_cdc)
    args = ap.parse_args()
    if args.sub == "bench":
        if args.sweep:
            args.bauds = SWEEP
        elif args.baud:
            args.bauds = [int(x) for x in args.baud.split(",")]
        else:
            ap.error("bench needs --baud <list> or --sweep")
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
