"""Unit tests of mkdiagrams.py: stable output, every wire in picture and table, pull-ups and 3V3 ties present, pins =
firmware.

Run: python3 -m unittest test_mkdiagrams   (in tools/diagrams; ctest mkdiagrams_py)
"""
import contextlib
import io
import os
import re
import tempfile
import unittest
import xml.etree.ElementTree as ET

import mkdiagrams as mk

SVG_NS = "{http://www.w3.org/2000/svg}"
PORT_DIR = os.path.join(mk.HERE, "..", "..", "include", "rp2atu", "port")

# Pull-ups per diagram: wire key -> (value, shared with an earlier step)
EXPECTED_PULLUPS = {
    "wiring-minimal": {"cs1": ("10 kΩ", False)},
    "wiring-rtc": {"sda": ("4.7 kΩ", False), "scl": ("4.7 kΩ", False)},
    "wiring-nor": {"cs2": ("10 kΩ", False)},
}
# Chip pins tied straight to 3V3 (pin 3 = /WP, pin 7 = /HOLD of the memory chips)
EXPECTED_TIES = {
    "wiring-minimal": {("psram", "WP"), ("psram", "HOLD")},
    "wiring-rtc": set(),
    "wiring-nor": {("nor", "WP"), ("nor", "HOLD")},
}
# Crossings (drawn as hops): GND and 3V3 sit next to each other on the Zero, one crossing cannot be avoided
EXPECTED_HOPS = {"wiring-minimal": 1, "wiring-rtc": 1, "wiring-nor": 0}
# SOP-8 pin numbers of the memory chips (APS6404L and W25Qxx share the pin-out)
SOP8 = {"CS": 1, "SO": 2, "WP": 3, "GND": 4, "SI": 5, "SCLK": 6, "HOLD": 7, "VCC": 8}


def diagrams():
    return [make() for make in mk.DIAGRAMS]


def header_define(name, fn):
    with open(os.path.join(PORT_DIR, fn), encoding="utf-8") as f:
        m = re.search(r"#define\s+%s\s+(\d+)u?\b" % name, f.read())
    if not m:
        raise AssertionError("%s not found in %s" % (name, fn))
    return int(m.group(1))


def pullup_boxes(d, p):
    """Areas a pull-up symbol covers above its wire point (see mkdiagrams.svg_pullup): the resistor with its 3V3 bar
    and text, and the value label, each as (x0, y0, x1, y1)."""
    y = mk.pullup_y(d, p)
    return [(p.x - 10, y - 50, p.x + 10, y - 4), (p.x + 8, y - 25, p.x + 44, y - 11)]


def tie_box(d, t):
    """Area of a tie: from its 3V3 text left of the bar to the pin, as (x0, y0, x1, y1)."""
    bx, y = mk.tie_geometry(d, t)
    return (bx - 30, y - 10, d.pin(t.end).x - 6, y + 10)


def tie_rows(md):
    if "**Pins tied to 3V3**" not in md:
        return []
    part = md.split("**Pins tied to 3V3**", 1)[1].split("**Pull-up resistors**", 1)[0]
    return [[c.strip() for c in line.strip().strip("|").split("|")]
            for line in part.splitlines() if line.startswith("| ") and not line.startswith("| Chip pin")]


def table_rows(md):
    """Rows of the wire table: lists of cells."""
    return [[c.strip() for c in line.strip().strip("|").split("|")]
            for line in md.splitlines() if re.match(r"\| \d+ \|", line)]


def pullup_rows(md):
    part = md.split("**Pull-up resistors**", 1)[1].split("**Power**", 1)[0]
    return [[c.strip() for c in line.strip().strip("|").split("|")]
            for line in part.splitlines() if line.startswith("| ") and not line.startswith("| Line")]


class StableOutput(unittest.TestCase):
    def test_two_runs_identical(self):
        with tempfile.TemporaryDirectory() as a, tempfile.TemporaryDirectory() as b:
            names = mk.generate(a)
            self.assertEqual(names, mk.generate(b))
            self.assertEqual(len(names), 2 * len(mk.DIAGRAMS))
            for n in names:
                with open(os.path.join(a, n), "rb") as f:
                    x = f.read()
                with open(os.path.join(b, n), "rb") as f:
                    self.assertEqual(x, f.read(), n)
                self.assertNotIn(b"\r", x, n)
                self.assertTrue(x.endswith(b"\n"), n)
                x.decode("utf-8")

    def test_check_mode(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            mk.generate(d)
            self.assertEqual(mk.check(d), 0)
            with open(os.path.join(d, "wiring-rtc.svg"), "a", encoding="utf-8", newline="\n") as f:
                f.write(" ")
            self.assertEqual(mk.check(d), 1)
            mk.generate(d)
            with open(os.path.join(d, "wiring-old.md"), "w") as f:
                f.write("x\n")
            self.assertEqual(mk.check(d), 1)

    def test_check_missing_dir(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(mk.check(os.path.join(d, "nothing")), 1)
        self.assertIn("directory missing", out.getvalue())

    def test_doc_splice(self):
        blocks = mk.doc_blocks()
        names = [n for n, _ in blocks]
        self.assertEqual(names, [make().name for make in mk.DIAGRAMS])
        parts = ["# Guide", ""]
        for n in names:
            begin, end = mk.block_markers(n)
            parts += ["text before " + n, begin, "old table", end, "text after " + n]
        doc = "\n".join(parts) + "\n"
        new, missing = mk.splice_doc(doc, blocks)
        self.assertEqual(missing, [])
        self.assertNotIn("old table", new)
        for n, body in blocks:
            begin, end = mk.block_markers(n)
            self.assertIn(begin + "\n\n" + body + "\n" + end, new)
            self.assertIn("text before " + n, new)
            self.assertIn("text after " + n, new)
        self.assertEqual(mk.splice_doc(new, blocks), (new, []))   # stable
        _, missing = mk.splice_doc("no markers\n", blocks)
        self.assertEqual(missing, names)
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            mk.generate(d)
            path = os.path.join(d, "guide.md")
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(doc)
            self.assertEqual(mk.check(d, path), 1)
            self.assertEqual(mk.update_doc(path), [])
            self.assertEqual(mk.check(d, path), 0)
            self.assertEqual(mk.check(d, os.path.join(d, "missing.md")), 1)

    def test_shipped_guide_has_all_tables(self):
        # docs/hardware.md carries every pin table once (ctest diagrams_up_to_date checks that they are current)
        text = mk.read_text(mk.DEFAULT_DOC)
        for n, _ in mk.doc_blocks():
            for marker in mk.block_markers(n):
                self.assertEqual(text.count(marker), 1, marker)


class PictureAndTable(unittest.TestCase):
    def test_every_wire_in_svg_and_table(self):
        for d in diagrams():
            root = ET.fromstring(mk.render_svg(d).encode("utf-8"))
            paths = {p.get("id"): p for p in root.iter(SVG_NS + "path") if (p.get("id") or "").startswith("wire-")}
            self.assertEqual(sorted(paths), sorted("wire-" + w.key for w in d.wires), d.name)
            rows = table_rows(mk.render_md(d))
            self.assertEqual(len(rows), len(d.wires), d.name)
            for w, row in zip(d.wires, rows):
                p = paths["wire-" + w.key]
                self.assertEqual(p.get("stroke"), mk.COLOURS[w.colour])
                self.assertEqual(p.get("data-from"), "RP2040-Zero " + w.a[1])
                self.assertEqual(row[1], w.colour)
                self.assertEqual(row[2], w.a[1])
                self.assertEqual(row[4], "%s: %s" % (d.modules[w.b[0]].name, d.pin(w.b).label))
                # the pin labels of both ends are drawn
                texts = [t.text for t in root.iter(SVG_NS + "text")]
                self.assertIn(w.a[1], texts)
                self.assertIn(d.pin(w.b).label, texts)

    def test_colours_unique_per_diagram(self):
        for d in diagrams():
            by_net = {}
            for w in d.wires:
                by_net.setdefault(w.colour, set()).add(w.net)
            for colour, nets in by_net.items():
                self.assertEqual(len(nets), 1, "%s: colour %s used for %s" % (d.name, colour, nets))
            for w in d.wires:
                if w.net == "3V3":
                    self.assertEqual(w.colour, "red")
                elif w.net == "GND":
                    self.assertEqual(w.colour, "black")
                else:
                    self.assertNotIn(w.colour, ("red", "black"))

    def test_pullups_present(self):
        for d in diagrams():
            exp = EXPECTED_PULLUPS[d.name]
            got = {p.wire: (p.value, p.shared) for p in d.pullups}
            self.assertEqual(got, exp, d.name)
            root = ET.fromstring(mk.render_svg(d).encode("utf-8"))
            groups = {g.get("data-wire"): g for g in root.iter(SVG_NS + "g") if (g.get("id") or "").startswith("pullup-")}
            self.assertEqual(sorted(groups), sorted(exp), d.name)
            for key, (value, _) in exp.items():
                self.assertEqual(groups[key].get("data-value"), value)
                self.assertEqual(groups[key].get("data-to"), "3V3")
                self.assertIn(value, [t.text for t in groups[key].iter(SVG_NS + "text")])
            md = mk.render_md(d)
            rows = pullup_rows(md)
            self.assertEqual(len(rows), len(exp), d.name)
            for p, row in zip(d.pullups, rows):
                w = d.wire(p.wire)
                self.assertEqual(row[0], "%s (%s)" % (w.net, w.a[1]))
                self.assertTrue(row[1].startswith(p.value + " pull-up to 3V3"))
                self.assertTrue(row[2])
                self.assertRegex(row[3], r"^R[2-7]$")
            # the wire table's pull-up cell says where the resistor comes from
            for w, row in zip(d.wires, table_rows(md)):
                for p in d.pullups:
                    if p.wire == w.key:
                        self.assertIn("from step 1" if p.shared else "on the module, or add it", row[5])
            for w in d.wires:
                cell = table_rows(md)[d.wires.index(w)][5]
                self.assertEqual(cell != "-", w.key in exp, "%s/%s" % (d.name, w.key))
            self.assertIn("Many modules already have these resistors", md)
            self.assertIn("add them", md)

    def test_ties_present(self):
        for d in diagrams():
            exp = EXPECTED_TIES[d.name]
            self.assertEqual({t.end for t in d.ties}, exp, d.name)
            root = ET.fromstring(mk.render_svg(d).encode("utf-8"))
            groups = [g for g in root.iter(SVG_NS + "g") if (g.get("id") or "").startswith("tie-")]
            self.assertEqual(sorted(g.get("data-pin") for g in groups),
                             sorted("%s %s" % (d.modules[m].name, k) for m, k in exp), d.name)
            for g in groups:
                self.assertEqual(g.get("data-to"), "3V3")
                self.assertEqual([t.text for t in g.iter(SVG_NS + "text")], ["3V3"])
                for ln in g.iter(SVG_NS + "line"):
                    self.assertEqual(ln.get("stroke"), mk.COLOURS["red"])
            rows = tie_rows(mk.render_md(d))
            self.assertEqual(len(rows), len(exp), d.name)
            for t, row in zip(d.ties, rows):
                self.assertEqual(row[0], "%s: %s" % (d.modules[t.end[0]].name, d.pin(t.end).label))
                self.assertEqual(row[1], "3V3")
                self.assertTrue(row[2] and row[3])
            for t in d.ties:
                self.assertFalse(d.pin(t.end).nc)
                for w in d.wires:
                    self.assertNotEqual(w.b, t.end, "%s: %s is tied and wired" % (d.name, t.key))


class PinsMatchFirmware(unittest.TestCase):
    def test_gpio_numbers(self):
        cs1 = header_define("RU_BUS_PIN_CS1", "spi_bus.h")
        sck = header_define("RU_BUS_PIN_SCK", "spi_bus.h")
        mosi = header_define("RU_BUS_PIN_MOSI", "spi_bus.h")
        miso = header_define("RU_BUS_PIN_MISO", "spi_bus.h")
        cs2 = header_define("RU_BUS_PIN_CS2", "spi_bus.h")
        sda = header_define("RU_RTC_SDA_PIN", "rtc_i2c.h")
        scl = header_define("RU_RTC_SCL_PIN", "rtc_i2c.h")
        tx = header_define("UART_TERM_PIN_TX", "uart_term.h")
        rx = header_define("UART_TERM_PIN_RX", "uart_term.h")
        want = {"cs1": cs1, "sclk": sck, "mosi": mosi, "miso": miso, "cs2": cs2, "sda": sda, "scl": scl, "tx": tx,
                "rx": rx}
        seen = set()
        for d in diagrams():
            for w in d.wires:
                if w.key in want:
                    self.assertEqual(w.a, ("zero", "GP%d" % want[w.key]), "%s/%s" % (d.name, w.key))
                    seen.add(w.key)
                elif w.net == "3V3":
                    self.assertEqual(w.a, ("zero", "3V3"))
                elif w.net == "GND":
                    self.assertEqual(w.a, ("zero", "GND"))
                else:
                    self.fail("%s/%s: unknown wire" % (d.name, w.key))
        self.assertEqual(seen, set(want))

    def test_reserved_pins_unconnected(self):
        # GP5/GP6 are driven high by the firmware (reserved): no diagram wires anything to them
        reserved = ["GP%d" % header_define(n, "spi_bus.h") for n in ("RU_BUS_PIN_WP", "RU_BUS_PIN_HOLD")]
        self.assertEqual(reserved, ["GP5", "GP6"])
        for d in diagrams():
            for k in reserved:
                self.assertTrue(d.modules["zero"].pins[k].nc, "%s: %s" % (d.name, k))
            for w in d.wires:
                self.assertNotIn(w.a[1], reserved, "%s/%s" % (d.name, w.key))

    def test_uart_crossed_and_i2c_names(self):
        for d in diagrams():
            for w in d.wires:
                if w.key == "tx":
                    self.assertEqual(w.b[1], "RXD")
                if w.key == "rx":
                    self.assertEqual(w.b[1], "TXD")
                if w.key in ("sda", "scl"):
                    self.assertEqual(w.b[1], w.key.upper())

    def test_sop8_pin_numbers(self):
        for d in diagrams():
            for w in d.wires:
                m = d.modules[w.b[0]]
                if m.key not in ("psram", "nor"):
                    continue
                key = w.b[1]
                self.assertTrue(d.pin(w.b).label.endswith("(pin %d)" % SOP8[key]), "%s/%s" % (d.name, w.key))
            for t in d.ties:
                self.assertIn(t.end[1], ("WP", "HOLD"))
                self.assertTrue(d.pin(t.end).label.endswith("(pin %d)" % SOP8[t.end[1]]), "%s/%s" % (d.name, t.key))


class Geometry(unittest.TestCase):
    def test_wires_orthogonal_and_on_pins(self):
        for d in diagrams():
            for w in d.wires:
                pts = mk.wire_points(d, w)
                a, b = d.pin(w.a), d.pin(w.b)
                self.assertEqual(pts[0], (a.x, a.y))
                self.assertEqual(pts[-1], (b.x, b.y))
                for (x1, y1), (x2, y2) in mk.segments(pts):
                    self.assertTrue(x1 == x2 or y1 == y2, "%s/%s" % (d.name, w.key))
                    for x, y in ((x1, y1), (x2, y2)):
                        self.assertTrue(0 < x < d.width and 70 < y < d.height - 70, "%s/%s" % (d.name, w.key))
                self.assertFalse(a.nc or b.nc, "%s/%s ends on a pin drawn as not connected" % (d.name, w.key))

    def test_no_overlap_between_nets(self):
        for d in diagrams():
            segs = [(w, s) for w in d.wires for s in mk.segments(mk.wire_points(d, w))]
            for i, (w, ((x1, y1), (x2, y2))) in enumerate(segs):
                for o, ((u1, v1), (u2, v2)) in segs[i + 1:]:
                    if o.net == w.net:
                        continue
                    if y1 == y2 == v1 == v2:
                        lo, hi = max(min(x1, x2), min(u1, u2)), min(max(x1, x2), max(u1, u2))
                        self.assertGreaterEqual(lo, hi, "%s: %s and %s overlap" % (d.name, w.key, o.key))
                    if x1 == x2 == u1 == u2:
                        lo, hi = max(min(y1, y2), min(v1, v2)), min(max(y1, y2), max(v1, v2))
                        self.assertGreaterEqual(lo, hi, "%s: %s and %s overlap" % (d.name, w.key, o.key))

    def test_hops(self):
        for d in diagrams():
            n = sum(len(v) for v in mk.crossings(d).values())
            self.assertEqual(n, EXPECTED_HOPS[d.name], d.name)
            self.assertEqual(mk.render_svg(d).count(" A%d %d " % (mk.HOP_R, mk.HOP_R)), n, d.name)

    def test_pullups_clear_of_other_wires(self):
        for d in diagrams():
            for p in d.pullups:
                for x0, y0, x1, y1 in pullup_boxes(d, p):
                    for w in d.wires:
                        for (u1, v1), (u2, v2) in mk.segments(mk.wire_points(d, w)):
                            hit = (max(min(u1, u2), x0) <= min(max(u1, u2), x1) and
                                   max(min(v1, v2), y0) <= min(max(v1, v2), y1))
                            self.assertFalse(hit, "%s: pull-up %s touches wire %s" % (d.name, p.key, w.key))

    def test_ties_clear_of_wires_and_pullups(self):
        for d in diagrams():
            for t in d.ties:
                x0, y0, x1, y1 = tie_box(d, t)
                for w in d.wires:
                    for (u1, v1), (u2, v2) in mk.segments(mk.wire_points(d, w)):
                        hit = (max(min(u1, u2), x0) <= min(max(u1, u2), x1) and
                               max(min(v1, v2), y0) <= min(max(v1, v2), y1))
                        self.assertFalse(hit, "%s: tie %s touches wire %s" % (d.name, t.key, w.key))
                for p in d.pullups:
                    for a0, b0, a1, b1 in pullup_boxes(d, p):
                        hit = max(a0, x0) <= min(a1, x1) and max(b0, y0) <= min(b1, y1)
                        self.assertFalse(hit, "%s: tie %s touches pull-up %s" % (d.name, t.key, p.key))

    def test_white_background(self):
        for d in diagrams():
            root = ET.fromstring(mk.render_svg(d).encode("utf-8"))
            bg = [r for r in root.iter(SVG_NS + "rect")][0]
            self.assertEqual(bg.get("id"), "background")
            self.assertEqual(bg.get("fill"), "#ffffff")
            self.assertEqual((bg.get("width"), bg.get("height")), (str(d.width), str(d.height)))


if __name__ == "__main__":
    unittest.main()
