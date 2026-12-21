"""pcprof_map.py - maps the "PROF <addr> <count>" lines of an rp2atu_test built with RP2ATU_PCPROF=ON (include/rp2atu/port/pcprof.h)
to functions of the ELF.

Usage: py tools/pcprof_map.py <log> <elf> [--nm <arm-none-eabi-nm>] [--top N] [--buckets FUNC]
  --top N         functions listed (default 40)
  --buckets FUNC  also list the buckets inside FUNC (hot spots, addresses for the disassembly)
A bucket is 8 bytes (RAM) or 16 bytes (flash) wide and counted for the function containing its start address.
"""
import argparse
import bisect
import collections
import re
import subprocess
import sys

DEFAULT_NM = "arm-none-eabi-nm"  # from PATH; --nm for another one


def load_symbols(nm, elf):
    out = subprocess.run([nm, "-n", "-S", elf], capture_output=True, text=True, check=True).stdout
    syms = []
    for line in out.splitlines():
        p = line.split()
        if len(p) == 4 and p[2] in "tTwW":
            syms.append((int(p[0], 16), int(p[1], 16), p[3]))
    syms.sort()
    return syms


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("log")
    ap.add_argument("elf")
    ap.add_argument("--nm", default=DEFAULT_NM)
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--buckets", action="append", default=[])
    a = ap.parse_args()
    syms = load_symbols(a.nm, a.elf)
    starts = [s[0] for s in syms]
    per = collections.Counter()
    buckets = collections.defaultdict(list)
    total = other = 0
    for line in open(a.log, encoding="utf-8", errors="replace"):
        m = re.search(r"PROF begin total (\d+) other (\d+)", line)
        if m:
            total, other = int(m.group(1)), int(m.group(2))
            continue
        m = re.search(r"PROF ([0-9a-f]{8}) (\d+)", line)
        if not m:
            continue
        addr, n = int(m.group(1), 16), int(m.group(2))
        i = bisect.bisect_right(starts, addr) - 1
        name = "?"
        if i >= 0 and addr < syms[i][0] + max(syms[i][1], 1):
            name = syms[i][2]
        elif i >= 0:
            name = syms[i][2] + "+?"
        per[name] += n
        buckets[name].append((addr, n))
    if total == 0:
        sys.exit("no 'PROF begin' line in " + a.log)
    print(f"samples {total}, outside RAM/flash code {other} ({100.0 * other / total:.1f} %)")
    for name, n in per.most_common(a.top):
        print(f"{100.0 * n / total:6.2f} %  {n:7d}  {name}")
    for f in a.buckets:
        print(f"-- buckets of {f}")
        for addr, n in sorted(buckets.get(f, []), key=lambda x: -x[1])[:40]:
            print(f"  {addr:08x} {n}")


if __name__ == "__main__":
    main()
