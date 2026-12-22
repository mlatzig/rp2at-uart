#!/usr/bin/env python3
"""mkdiagrams.py - wiring diagrams (SVG) and pin tables (Markdown) for the RP2AT-UART build guide.

One data model per diagram (modules with pins, wires pin to pin, pull-up resistors, notes) produces both the picture
and the table, so the two cannot drift apart. Python 3 standard library only; the SVG is written as text. The output is
deterministic (fixed order, no time stamps), so the generated files can live in the repository and a test can compare.

Usage:
  mkdiagrams.py [--out DIR] [--doc FILE]   write wiring-*.svg and wiring-*.md into DIR (default: docs/images of the
                                           repository) and copy the tables into FILE (default: docs/hardware.md)
  mkdiagrams.py --check DIR [--doc FILE]   generate into a temporary directory and compare with DIR and the tables
                                           in FILE; exit 1 on any difference ('--doc -' = files only)

In docs/hardware.md each table sits between the lines "<!-- wiring-<name>: begin (generated ...) -->" and
"<!-- wiring-<name>: end -->"; the script replaces what is between them and leaves the rest of the guide alone.

Diagrams (the pin numbers follow the firmware: include/rp2atu/port/spi_bus.h, rtc_i2c.h, uart_term.h):
  wiring-minimal  RP2040-Zero + 8 MB PSRAM (1-bit SPI) + USB-serial adapter (UART0)
  wiring-rtc      option: DS3231 real-time clock module on I2C1
  wiring-nor      option: SPI NOR flash (drive C:) on the shared 1-bit SPI bus
"""
import argparse
import os
import sys
import tempfile
from xml.sax.saxutils import escape

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_OUT = os.path.normpath(os.path.join(HERE, "..", "..", "docs", "images"))
DEFAULT_DOC = os.path.normpath(os.path.join(HERE, "..", "..", "docs", "hardware.md"))

# ---------------------------------------------------------------------------------------------------------------------
# Colours. Every wire colour has a name for the table; red and black are reserved for 3V3 and GND.

COLOURS = {
    "red": "#d32f2f",
    "black": "#212121",
    "orange": "#ef6c00",
    "gold": "#c79100",
    "green": "#2e7d32",
    "blue": "#1565c0",
    "purple": "#7b1fa2",
    "brown": "#6d4c41",
    "pink": "#f06292",
    "teal": "#00897b",
    "magenta": "#ad1457",
    "navy": "#283593",
    "olive": "#9e9d24",
}
GREY = "#9e9e9e"
TEXT = "#212121"
TEXT_SOFT = "#555555"
PIN_GOLD = "#c9a227"
HOP_R = 6
FONT = "Segoe UI, Helvetica, Arial, sans-serif"


def num(v):
    """Coordinates as text: integers without a decimal point, everything else with one decimal (byte-stable)."""
    if abs(v - round(v)) < 1e-9:
        return str(int(round(v)))
    return "%.1f" % v


# ---------------------------------------------------------------------------------------------------------------------
# Data model


class Pin:
    def __init__(self, key, label, x, y, side, nc=False):
        self.key = key          # name used by wires ("GP1", "VCC", ...)
        self.label = label      # text next to the pin
        self.x = x
        self.y = y
        self.side = side        # "left", "right", "top", "bottom": the block edge the pin sits on
        self.nc = nc            # drawn as "not connected"


class Module:
    def __init__(self, key, name, title, lines, x, y, w, h, fill, pins, dark=False, title_y=None):
        self.key = key          # id in the model ("zero", "psram", ...)
        self.name = name        # name in the table ("PSRAM", ...)
        self.title = title
        self.lines = lines      # smaller text lines under the title
        self.x, self.y, self.w, self.h = x, y, w, h
        self.fill = fill
        self.dark = dark
        self.pins = {p.key: p for p in pins}
        self.pin_order = [p.key for p in pins]
        self.title_y = title_y


class Wire:
    def __init__(self, key, net, colour, a, b, route, signal, note=""):
        self.key = key
        self.net = net          # electrical net ("3V3", "GND", "CS1", ...): only wires of different nets may cross
        self.colour = colour    # key of COLOURS
        self.a = a              # (module key, pin key) - the RP2040-Zero end
        self.b = b              # (module key, pin key) - the module end
        self.route = route      # waypoints: ("x", value) = go horizontally to x, ("y", value) = vertically to y
        self.signal = signal    # signal text in the table
        self.note = note


class Pullup:
    def __init__(self, key, wire, x, value, board_ref, shared=False, why=""):
        self.key = key
        self.wire = wire        # key of the wire it sits on (on a horizontal segment, drawn upwards)
        self.x = x
        self.value = value
        self.board_ref = board_ref
        self.shared = shared    # already fitted in an earlier step (drawn grey)
        self.why = why


class Tie:
    def __init__(self, key, end, why, board):
        self.key = key
        self.end = end          # (module key, pin key) of a chip pin on the left edge of its block
        self.why = why
        self.board = board      # how the author's board does it


TIE_LEN = 30               # length of the short red 3V3 tie drawn at a chip pin


class Diagram:
    def __init__(self, name, heading, title, subtitle, width, height, modules, wires, pullups, legend, md_intro,
                 md_unconnected, md_pullups, md_power, md_checks, ties=()):
        self.name = name
        self.heading = heading
        self.title = title
        self.subtitle = subtitle
        self.width = width
        self.height = height
        self.modules = {m.key: m for m in modules}
        self.module_order = [m.key for m in modules]
        self.wires = wires
        self.pullups = pullups
        self.legend = legend
        self.md_intro = md_intro
        self.md_unconnected = md_unconnected
        self.md_pullups = md_pullups
        self.md_power = md_power
        self.md_checks = md_checks
        self.ties = list(ties)

    def pin(self, end):
        return self.modules[end[0]].pins[end[1]]

    def wire(self, key):
        for w in self.wires:
            if w.key == key:
                return w
        raise KeyError(key)


# ---------------------------------------------------------------------------------------------------------------------
# Building blocks

ZX, ZY = 280, 150          # top left corner of the RP2040-Zero block
ZW, ZH = 220, 346          # its size
ZPITCH = 32                # pin pitch on the long sides (drawing, not to scale)
ZBPITCH = 40               # pin pitch on the bottom row


def zero_module(used):
    """The Waveshare RP2040-Zero seen from the top, USB-C at the top: right side GP0-GP8 (top to bottom), bottom row
    GP13 ... GP9 (left to right), left side 5V, GND, 3V3, GP29-GP26, GP15, GP14 (top to bottom)."""
    pins = []
    right = ["GP%d" % i for i in range(9)]
    left = ["5V", "GND", "3V3", "GP29", "GP28", "GP27", "GP26", "GP15", "GP14"]
    bottom = ["GP13", "GP12", "GP11", "GP10", "GP9"]
    for i, k in enumerate(right):
        pins.append(Pin(k, k, ZX + ZW, ZY + 40 + ZPITCH * i, "right", nc=k not in used))
    for i, k in enumerate(left):
        pins.append(Pin(k, k, ZX, ZY + 40 + ZPITCH * i, "left", nc=k not in used))
    cx = ZX + ZW // 2
    for i, k in enumerate(bottom):
        pins.append(Pin(k, k, cx + ZBPITCH * (i - 2), ZY + ZH, "bottom", nc=k not in used))
    return Module("zero", "RP2040-Zero", "RP2040-Zero", ["top view", "USB-C: power + firmware"],
                  ZX, ZY, ZW, ZH, "#263238", pins, dark=True, title_y=ZY + 140)


def left_pins(pin_defs, x):
    """Pins on the left edge of a module: pin_defs = [(key, label, y), ...]."""
    return [Pin(k, lab, x, y, "left") for k, lab, y in pin_defs]


def top_pins(pin_defs, y, nc=()):
    return [Pin(k, lab, x, y, "top", nc=k in nc) for k, lab, x in pin_defs]


# ---------------------------------------------------------------------------------------------------------------------
# The three diagrams

LEGEND_COMMON = [
    "Red wire = 3V3 (3.3 V), black wire = GND. Every other colour is one signal wire; the table lists every wire.",
    "A wire that hops over another one is not connected to it. A dot on a wire is a connection.",
]
LEGEND_PULLUP = ("Resistor with a red 3V3 bar = pull-up resistor from that wire to 3V3. Many modules already have it "
                 "- see the table.")
LEGEND_TIE = ("Short red line with a 3V3 bar at a chip pin = connect that pin straight to 3V3, without a resistor "
              "(for example to the 3V3 row of the breadboard).")

CAP_100NF = ("A 100 nF capacitor between VCC and GND, close to the chip (many modules already have one; "
             "otherwise add it).")

CHIP_CHECK_COMMON = (
    "The pin order differs from module to module: follow the names, not the positions. Typical names: "
    "CS = CE = CE# = /CS, SCLK = CLK = SCK, SI = DI = SIO0 = IO0 (MOSI, data into the chip), "
    "SO = DO = SIO1 = IO1 (MISO, data out of the chip), /WP = WP = SIO2 = IO2 (pin 3), "
    "/HOLD = HOLD = SIO3 = IO3 (pin 7). The pin numbers in the table are the pins of the SOP-8 chip.")


def diagram_minimal():
    zero = zero_module({"GND", "3V3", "GP1", "GP2", "GP3", "GP4", "GP12", "GP13"})
    px = 760
    psram = Module(
        "psram", "PSRAM", "8 MB PSRAM", ["APS6404L-3SQR (SOP-8)", "on a breadboard adapter", "or a PSRAM module",
                                         "100 nF from VCC to GND", "at the chip"],
        px, 135, 220, 530, "#e3f2fd",
        left_pins([("VCC", "VCC (pin 8)", 160), ("GND", "GND / VSS (pin 4)", 190),
                   ("CS", "CS / CE# (pin 1)", 222), ("SCLK", "SCLK (pin 6)", 282),
                   ("SI", "SI / SIO0 (pin 5)", 342), ("SO", "SO / SIO1 (pin 2)", 402),
                   ("WP", "SIO2 (pin 3)", 462), ("HOLD", "SIO3 (pin 7)", 522)], px),
        title_y=560)
    uart = Module(
        "uart", "USB-serial adapter", "USB-serial adapter (CH340)", ["set to 3.3 V", "USB to your computer (terminal)"],
        200, 600, 300, 100, "#f3e5f5",
        top_pins([("GND", "GND", 260), ("TXD", "TXD", 310), ("RXD", "RXD", 350), ("VCC", "VCC: not connected", 430)],
                 600, nc=("VCC",)),
        title_y=650)
    wires = [
        Wire("vcc", "3V3", "red", ("zero", "3V3"), ("psram", "VCC"),
             [("x", 245), ("y", 110), ("x", 748), ("y", 160)], "3.3 V supply"),
        Wire("gnd", "GND", "black", ("zero", "GND"), ("psram", "GND"),
             [("x", 262), ("y", 128), ("x", 735), ("y", 190)], "ground"),
        Wire("cs1", "CS1", "orange", ("zero", "GP1"), ("psram", "CS"), [], "CS (chip select, active low)"),
        Wire("sclk", "SCLK", "gold", ("zero", "GP2"), ("psram", "SCLK"), [("x", 700), ("y", 282)], "SCLK (clock)"),
        Wire("mosi", "MOSI", "green", ("zero", "GP3"), ("psram", "SI"), [("x", 680), ("y", 342)],
             "MOSI (data from the Zero to the chip)"),
        Wire("miso", "MISO", "blue", ("zero", "GP4"), ("psram", "SO"), [("x", 660), ("y", 402)],
             "MISO (data from the chip to the Zero)"),
        Wire("tx", "TX", "teal", ("zero", "GP12"), ("uart", "RXD"), [], "UART0 TX: Zero sends -> adapter RXD"),
        Wire("rx", "RX", "magenta", ("zero", "GP13"), ("uart", "TXD"), [], "UART0 RX: Zero receives <- adapter TXD"),
        Wire("gnd_uart", "GND", "black", ("zero", "GND"), ("uart", "GND"),
             [("x", 230), ("y", 570), ("x", 260)], "ground (common with the Zero)"),
    ]
    pullups = [
        Pullup("pu_cs1", "cs1", 712, "10 kΩ", "R3",
               why="keeps the PSRAM switched off while the Zero starts and while the other chip on the bus talks"),
    ]
    ties = [
        Tie("tie_wp", ("psram", "WP"), "not used in 1-bit SPI mode; tied high so that it does not float",
            "pin 3 on GP5, 10 kΩ R6 to 3V3"),
        Tie("tie_hold", ("psram", "HOLD"), "not used in 1-bit SPI mode; tied high so that it does not float",
            "pin 7 on GP6, 10 kΩ R2 to 3V3"),
    ]
    return Diagram(
        "wiring-minimal", "Diagram 1: minimal set-up (RP2040-Zero, PSRAM, USB-serial adapter)",
        "Step 1 - minimal set-up", "RP2040-Zero + 8 MB PSRAM (1-bit SPI) + USB-serial adapter (UART0)",
        1000, 810, [zero, psram, uart], wires, pullups, LEGEND_COMMON + [LEGEND_PULLUP, LEGEND_TIE],
        md_intro="This is all the emulated PC needs: the Zero, the 8 MB PSRAM (its memory) and a USB-serial adapter for "
                 "the terminal. Without a NOR flash it runs with drives A: and B: only.",
        md_unconnected="Not connected: GP5 and GP6 of the Zero (reserved - the firmware drives them high), the adapter's "
                       "VCC / 5V / 3V3 pin, DTR, RTS and CTS; the Zero's 5V pin.",
        md_pullups=[
            "CS must be high while the Zero starts, otherwise the PSRAM may listen to the bus by mistake. "
            "SCLK, MOSI and MISO need no pull-up.",
        ],
        md_power=[
            "The Zero gets its power from its USB-C socket (the same cable is used to load the firmware).",
            "The Zero's 3V3 pin feeds the PSRAM. The pull-up resistor and pins 3 and 7 of the chip go to the same 3V3.",
            CAP_100NF,
            "All GND pins are connected together (Zero, PSRAM, adapter).",
            "Do not connect the adapter's VCC, 5V or 3V3 pin: the adapter gets its power from your computer.",
        ],
        md_checks=[
            ("PSRAM module",
             "A 3.3 V part without a voltage regulator or level shifter on the module. " + CHIP_CHECK_COMMON +
             " Tested: APS6404L-3SQR. Pin-compatible ESP-PSRAM64H and LY68L6400: not tested. "
             "Check whether the module already has the pull-up (10 kΩ on CS) and the 100 nF capacitor "
             "- otherwise add them. If the module already connects pins 3 and 7 to VCC, leave them as they are."),
            ("USB-serial adapter",
             "Any CH340 adapter (CH340G, CH340C, CH340E) with a 3.3 V / 5 V jumper or switch: set it to 3.3 V. "
             "TXD and RXD are named from the adapter's point of view: the adapter's TXD goes to the Zero's RX (GP13), "
             "its RXD to the Zero's TX (GP12) - the lines cross. DTR, RTS and CTS stay unconnected."),
        ], ties=ties)


def diagram_rtc():
    zero = zero_module({"GND", "3V3", "GP10", "GP11"})
    rtc = Module(
        "rtc", "DS3231 module", "DS3231 real-time clock module", ["the common board with a coin cell holder"],
        490, 620, 310, 100, "#e8f5e9",
        top_pins([("32K", "32K", 520), ("SQW", "SQW", 570), ("SCL", "SCL", 620), ("SDA", "SDA", 670),
                  ("VCC", "VCC", 720), ("GND", "GND", 770)], 620, nc=("32K", "SQW")),
        title_y=670)
    wires = [
        Wire("vcc", "3V3", "red", ("zero", "3V3"), ("rtc", "VCC"),
             [("x", 262), ("y", 128), ("x", 860), ("y", 560), ("x", 720)], "3.3 V supply"),
        Wire("gnd", "GND", "black", ("zero", "GND"), ("rtc", "GND"),
             [("x", 245), ("y", 110), ("x", 880), ("y", 605), ("x", 770)], "ground"),
        Wire("sda", "SDA", "navy", ("zero", "GP10"), ("rtc", "SDA"), [("y", 525), ("x", 670)], "SDA (I²C1 data)"),
        Wire("scl", "SCL", "olive", ("zero", "GP11"), ("rtc", "SCL"), [("y", 590), ("x", 620)], "SCL (I²C1 clock)"),
    ]
    pullups = [
        Pullup("pu_sda", "sda", 645, "4.7 kΩ", "R5", why="I²C lines are only pulled low; the resistor pulls them high"),
        Pullup("pu_scl", "scl", 560, "4.7 kΩ", "R4", why="I²C lines are only pulled low; the resistor pulls them high"),
    ]
    return Diagram(
        "wiring-rtc", "Diagram A: real-time clock (DS3231 module)",
        "Option - real-time clock", "DS3231 module on I²C1 (in addition to step 1, which is not drawn here)",
        1000, 810, [zero, rtc], wires, pullups, LEGEND_COMMON + [LEGEND_PULLUP],
        md_intro="Optional. With a DS3231 module the emulated PC keeps date and time while the power is off (set them once with "
                 "DOS DATE and TIME). Add these wires to the minimal set-up; nothing of step 1 changes.",
        md_unconnected="Not connected: 32K and SQW of the module (and its second header, if it has one).",
        md_pullups=[
            "I²C devices only pull the lines low; the pull-up resistors pull them back high. The common DS3231 "
            "module already has them: then add nothing. The firmware also switches on the Zero's internal pull-ups, "
            "but those are too weak on their own.",
        ],
        md_power=[
            "The module's VCC goes to the Zero's 3V3 pin, GND to GND.",
        ],
        md_checks=[
            ("DS3231 module",
             "Pins 32K, SQW, SCL, SDA, VCC, GND (some modules have a second header with the same signals: use either). "
             "Check whether the module has pull-ups on SDA and SCL (usually 4.7 kΩ) - otherwise add them. "
             "Battery: many modules have a charging circuit for a rechargeable LIR2032; at 3.3 V it does not charge. "
             "Use a CR2032 instead and remove the charging path on the module (a resistor or diode next to the "
             "cell holder), because a CR2032 must never be charged."),
        ])


def diagram_nor():
    zero = zero_module({"GND", "3V3", "GP2", "GP3", "GP4", "GP7"})
    px = 760
    nor = Module(
        "nor", "NOR flash", "SPI NOR flash", ["W25Q32 / W25Q64 / W25Q128", "4 / 8 / 16 MB (SOP-8)",
                                              "100 nF from VCC to GND", "at the chip"],
        px, 135, 220, 540, "#fff3e0",
        left_pins([("VCC", "VCC (pin 8)", 160), ("GND", "GND (pin 4)", 190),
                   ("SCLK", "CLK (pin 6)", 254), ("SI", "DI / IO0 (pin 5)", 314),
                   ("SO", "DO / IO1 (pin 2)", 374), ("WP", "/WP / IO2 (pin 3)", 434),
                   ("HOLD", "/HOLD / IO3 (pin 7)", 494), ("CS", "/CS (pin 1)", 554)], px),
        title_y=600)
    shared = "shared with the PSRAM: second wire on the same Zero pin"
    wires = [
        Wire("vcc", "3V3", "red", ("zero", "3V3"), ("nor", "VCC"),
             [("x", 245), ("y", 110), ("x", 748), ("y", 160)], "3.3 V supply"),
        Wire("gnd", "GND", "black", ("zero", "GND"), ("nor", "GND"),
             [("x", 262), ("y", 128), ("x", 735), ("y", 190)], "ground"),
        Wire("sclk", "SCLK", "gold", ("zero", "GP2"), ("nor", "SCLK"), [], "SCLK (clock)", note=shared),
        Wire("mosi", "MOSI", "green", ("zero", "GP3"), ("nor", "SI"), [("x", 700), ("y", 314)],
             "MOSI (data from the Zero to the chip)", note=shared),
        Wire("miso", "MISO", "blue", ("zero", "GP4"), ("nor", "SO"), [("x", 680), ("y", 374)],
             "MISO (data from the chip to the Zero)", note=shared),
        Wire("cs2", "CS2", "pink", ("zero", "GP7"), ("nor", "CS"), [("x", 620), ("y", 554)],
             "CS2 (chip select of the NOR, active low)", note="new line, only to the NOR"),
    ]
    pullups = [
        Pullup("pu_cs2", "cs2", 660, "10 kΩ", "R7",
               why="keeps the NOR switched off while the Zero starts and while the PSRAM talks"),
    ]
    ties = [
        Tie("tie_wp", ("nor", "WP"), "write protect, active low: a low level blocks writes to the status registers",
            "pin 3 on GP5, 10 kΩ R6 to 3V3"),
        Tie("tie_hold", ("nor", "HOLD"), "hold, active low: a low level pauses the chip",
            "pin 7 on GP6, 10 kΩ R2 to 3V3"),
    ]
    return Diagram(
        "wiring-nor", "Diagram B: hard disk C: (SPI NOR flash)",
        "Option - hard disk C:",
        "SPI NOR flash on the shared 1-bit SPI bus (the PSRAM of step 1 stays connected, not drawn)",
        1000, 810, [zero, nor], wires, pullups,
        LEGEND_COMMON + [LEGEND_PULLUP, LEGEND_TIE,
                         "GP2-GP4 now carry two wires each: one to the PSRAM (step 1), one to the NOR flash "
                         "(on a breadboard: the same row)."],
        md_intro="Optional. A NOR flash chip holds hard disk C: (W25Q32 = 4 MB, W25Q64 = 8 MB, W25Q128 = 16 MB). It "
                 "sits on the same bus as the PSRAM: SCLK, MOSI and MISO go to both chips, only the chip select is "
                 "separate (GP7). Keep the PSRAM wiring of step 1 as it is.",
        md_unconnected="Nothing else; GP1 (CS of the PSRAM) does not go to the NOR flash, GP5 and GP6 stay "
                       "unconnected.",
        md_pullups=[
            "CS2 needs its own 10 kΩ pull-up to 3V3 (keeps the NOR switched off while the Zero starts and while the "
            "PSRAM talks).",
        ],
        md_power=[
            "The module's VCC goes to the Zero's 3V3 pin, GND to GND (both chips share them). Pins 3 and 7 of the "
            "chip go to the same 3V3.",
            CAP_100NF,
        ],
        md_checks=[
            ("NOR flash module",
             "A 3.3 V part without a voltage regulator or level shifter on the module. " + CHIP_CHECK_COMMON +
             " Modules that already tie /WP and /HOLD to VCC are fine as they are. Tested: W25Q128FV."),
        ], ties=ties)


DIAGRAMS = [diagram_minimal, diagram_rtc, diagram_nor]


# ---------------------------------------------------------------------------------------------------------------------
# Geometry


def wire_points(d, w):
    """Polyline of a wire: start pin, waypoints, end pin. Every step is horizontal or vertical."""
    a, b = d.pin(w.a), d.pin(w.b)
    pts = [(a.x, a.y)]
    x, y = a.x, a.y
    for axis, v in w.route:
        if axis == "x":
            x = v
        else:
            y = v
        pts.append((x, y))
    if x != b.x and y != b.y:
        raise ValueError("%s/%s: route does not end in line with the end pin" % (d.name, w.key))
    pts.append((b.x, b.y))
    # drop zero-length steps
    out = [pts[0]]
    for p in pts[1:]:
        if p != out[-1]:
            out.append(p)
    return out


def segments(pts):
    return [(pts[i], pts[i + 1]) for i in range(len(pts) - 1)]


def crossings(d):
    """{wire key: [(segment index, x)]}: points where a horizontal segment crosses a vertical one of another net
    (strictly inside both). The horizontal segment gets the hop."""
    geo = {w.key: segments(wire_points(d, w)) for w in d.wires}
    out = {w.key: [] for w in d.wires}
    for w in d.wires:
        for i, ((x1, y1), (x2, y2)) in enumerate(geo[w.key]):
            if y1 != y2:
                continue
            lo, hi = min(x1, x2), max(x1, x2)
            for o in d.wires:
                if o.net == w.net:
                    continue
                for (u1, v1), (u2, v2) in geo[o.key]:
                    if u1 != u2:
                        continue
                    if lo < u1 < hi and min(v1, v2) < y1 < max(v1, v2):
                        out[w.key].append((i, u1))
    return out


def pullup_y(d, p):
    """y of the horizontal wire segment the pull-up sits on."""
    w = d.wire(p.wire)
    for (x1, y1), (x2, y2) in segments(wire_points(d, w)):
        if y1 == y2 and min(x1, x2) < p.x < max(x1, x2):
            return y1
    raise ValueError("%s/%s: pull-up not on a horizontal segment of %s" % (d.name, p.key, p.wire))


def tie_geometry(d, t):
    """(x of the 3V3 bar, y) of a tie: the red line runs TIE_LEN from the pin to the left."""
    p = d.pin(t.end)
    if p.side != "left":
        raise ValueError("%s/%s: ties are drawn on left-edge pins only" % (d.name, t.key))
    return p.x - TIE_LEN, p.y


# ---------------------------------------------------------------------------------------------------------------------
# SVG


def text(x, y, s, size=12, anchor="start", fill=TEXT, weight=None):
    w = ' font-weight="%s"' % weight if weight else ""
    return '<text x="%s" y="%s" font-size="%s" text-anchor="%s" fill="%s"%s>%s</text>' % (
        num(x), num(y), num(size), anchor, fill, w, escape(s))


def wire_path(pts, hops):
    """SVG path data; hops = [(segment index, x)] on horizontal segments, drawn as a half circle over the other wire."""
    by_seg = {}
    for i, x in hops:
        by_seg.setdefault(i, []).append(x)
    d = ["M%s %s" % (num(pts[0][0]), num(pts[0][1]))]
    for i, ((x1, y1), (x2, y2)) in enumerate(segments(pts)):
        if i in by_seg:
            forward = x2 > x1
            for cx in sorted(by_seg[i], reverse=not forward):
                s = 1 if forward else -1
                d.append("L%s %s" % (num(cx - s * HOP_R), num(y1)))
                d.append("A%d %d 0 0 %d %s %s" % (HOP_R, HOP_R, 1 if forward else 0, num(cx + s * HOP_R), num(y1)))
        d.append("L%s %s" % (num(x2), num(y2)))
    return " ".join(d)


def svg_module(m):
    out = ['<g id="module-%s">' % m.key]
    out.append('<rect x="%s" y="%s" width="%s" height="%s" rx="10" fill="%s" stroke="#37474f" stroke-width="2"/>' % (
        num(m.x), num(m.y), num(m.w), num(m.h), m.fill))
    fg = "#ffffff" if m.dark else TEXT
    soft = "#b0bec5" if m.dark else TEXT_SOFT
    if m.key == "zero":
        cx = m.x + m.w / 2
        out.append('<rect x="%s" y="%s" width="60" height="22" rx="4" fill="#9e9e9e" stroke="#616161"/>' % (
            num(cx - 30), num(m.y - 12)))
        out.append(text(cx, m.y + 4, "USB-C", 10, "middle", "#212121", "bold"))
        out.append('<rect x="%s" y="%s" width="16" height="16" rx="2" fill="#ffffff" stroke="#90a4ae"/>' % (
            num(cx - 8), num(m.y + 62)))
        out.append(text(cx, m.y + 92, "RGB LED (GP16)", 10, "middle", soft))
    ty = m.title_y if m.title_y is not None else m.y + m.h / 2
    cx = m.x + m.w / 2
    out.append(text(cx, ty, m.title, 15, "middle", fg, "bold"))
    for i, line in enumerate(m.lines):
        out.append(text(cx, ty + 18 + 15 * i, line, 11, "middle", soft))
    for k in m.pin_order:
        p = m.pins[k]
        col = soft if p.nc else fg
        weight = None if p.nc else "bold"
        if p.side == "left":
            out.append(text(p.x + 10, p.y + 4, p.label, 11, "start", col, weight))
        elif p.side == "right":
            out.append(text(p.x - 10, p.y + 4, p.label, 11, "end", col, weight))
        elif p.side == "top":
            out.append(text(p.x, p.y + 18, p.label, 11, "middle", col, weight))
        else:
            out.append(text(p.x, p.y - 10, p.label, 11, "middle", col, weight))
    out.append("</g>")
    return out


def svg_pins(m):
    out = []
    for k in m.pin_order:
        p = m.pins[k]
        if p.nc:
            out.append('<circle cx="%s" cy="%s" r="4" fill="#ffffff" stroke="%s" stroke-width="1.5"/>' % (
                num(p.x), num(p.y), GREY))
        else:
            out.append('<circle cx="%s" cy="%s" r="4.5" fill="%s" stroke="#5d4037" stroke-width="1"/>' % (
                num(p.x), num(p.y), PIN_GOLD))
    return out


def svg_pullup(d, p):
    y = pullup_y(d, p)
    x = p.x
    w = d.wire(p.wire)
    line = GREY if p.shared else "#424242"
    bar = GREY if p.shared else COLOURS["red"]
    dash = ' stroke-dasharray="3 2"' if p.shared else ""
    out = ['<g id="pullup-%s" data-wire="%s" data-value="%s" data-to="3V3">' % (p.key, w.key, escape(p.value))]
    out.append('<line x1="%s" y1="%s" x2="%s" y2="%s" stroke="%s" stroke-width="2"/>' % (
        num(x), num(y), num(x), num(y - 8), line))
    out.append('<rect x="%s" y="%s" width="10" height="22" fill="#ffffff" stroke="%s" stroke-width="1.6"%s/>' % (
        num(x - 5), num(y - 30), line, dash))
    out.append('<line x1="%s" y1="%s" x2="%s" y2="%s" stroke="%s" stroke-width="2"/>' % (
        num(x), num(y - 30), num(x), num(y - 36), line))
    out.append('<line x1="%s" y1="%s" x2="%s" y2="%s" stroke="%s" stroke-width="3"/>' % (
        num(x - 8), num(y - 36), num(x + 8), num(y - 36), bar))
    out.append(text(x, y - 40, "3V3", 10, "middle", bar, "bold"))
    out.append(text(x + 9, y - 15, p.value, 10, "start", GREY if p.shared else TEXT))
    out.append('<circle cx="%s" cy="%s" r="4" fill="%s"/>' % (num(x), num(y), COLOURS[w.colour]))
    out.append("</g>")
    return out


def svg_tie(d, t):
    bx, y = tie_geometry(d, t)
    p = d.pin(t.end)
    red = COLOURS["red"]
    out = ['<g id="tie-%s" data-pin="%s %s" data-to="3V3">' % (t.key, escape(d.modules[t.end[0]].name), t.end[1])]
    out.append('<line x1="%s" y1="%s" x2="%s" y2="%s" stroke="%s" stroke-width="3"/>' % (
        num(p.x), num(y), num(bx), num(y), red))
    out.append('<line x1="%s" y1="%s" x2="%s" y2="%s" stroke="%s" stroke-width="3"/>' % (
        num(bx), num(y - 8), num(bx), num(y + 8), red))
    out.append(text(bx - 4, y + 4, "3V3", 10, "end", red, "bold"))
    out.append("</g>")
    return out


def render_svg(d):
    hops = crossings(d)
    o = ['<?xml version="1.0" encoding="UTF-8"?>',
         '<!-- generated by tools/diagrams/mkdiagrams.py - do not edit by hand -->',
         '<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d" font-family="%s">' % (
             d.width, d.height, d.width, d.height, FONT),
         '<title>%s</title>' % escape(d.heading),
         '<rect id="background" x="0" y="0" width="%d" height="%d" fill="#ffffff"/>' % (d.width, d.height),
         text(30, 36, d.title, 20, "start", TEXT, "bold"),
         text(30, 58, d.subtitle, 13, "start", TEXT_SOFT)]
    for k in d.module_order:
        o += svg_module(d.modules[k])
    o.append('<g id="wires" fill="none" stroke-width="3" stroke-linecap="round" stroke-linejoin="round">')
    for w in d.wires:
        a, b = d.pin(w.a), d.pin(w.b)
        o.append('<path id="wire-%s" data-net="%s" data-from="%s %s" data-to="%s %s" stroke="%s" d="%s"/>' % (
            w.key, escape(w.net), d.modules[w.a[0]].name, w.a[1], d.modules[w.b[0]].name, w.b[1],
            COLOURS[w.colour], wire_path(wire_points(d, w), hops[w.key])))
    o.append("</g>")
    for t in d.ties:
        o += svg_tie(d, t)
    for k in d.module_order:
        o += svg_pins(d.modules[k])
    for p in d.pullups:
        o += svg_pullup(d, p)
    y = d.height - 16 * len(d.legend) - 8
    for i, line in enumerate(d.legend):
        o.append(text(30, y + 16 * i, line, 12, "start", TEXT_SOFT))
    o.append("</svg>")
    return "\n".join(o) + "\n"


# ---------------------------------------------------------------------------------------------------------------------
# Markdown


def pullup_cell(d, w):
    """Pull-up column of the wire table: value and where the resistor comes from."""
    ps = [p for p in d.pullups if p.wire == w.key]
    if not ps:
        return "-"
    return "; ".join("%s pull-up to 3V3 (%s)" % (p.value, "from step 1" if p.shared else "on the module, or add it")
                     for p in ps)


def render_md(d):
    """The pin table file docs/images/<name>.md: a header comment, then render_md_body()."""
    return ("<!-- generated by tools/diagrams/mkdiagrams.py from the same model as %s.svg - do not edit by hand -->\n\n"
            % d.name) + render_md_body(d)


def render_md_body(d):
    """Heading, intro, wire table, pull-up table, power and module check list (also spliced into docs/hardware.md)."""
    o = ["### " + d.heading, "", d.md_intro, "",
         "| # | Wire | RP2040-Zero | Signal | %s | Pull-up |" % "Module pin", "|---|---|---|---|---|---|"]
    for i, w in enumerate(d.wires, 1):
        m = d.modules[w.b[0]]
        sig = w.signal + ("; %s" % w.note if w.note else "")
        o.append("| %d | %s | %s | %s | %s: %s | %s |" % (
            i, w.colour, w.a[1], sig, m.name, d.pin(w.b).label, pullup_cell(d, w)))
    o += ["", d.md_unconnected, ""]
    if d.ties:
        o += ["**Pins tied to 3V3**", "", "Connect these chip pins straight to 3V3 (no resistor, no wire to the Zero):",
              "", "| Chip pin | Connect to | Why | On the author's board |", "|---|---|---|---|"]
        for t in d.ties:
            o.append("| %s: %s | 3V3 | %s | %s |" % (d.modules[t.end[0]].name, d.pin(t.end).label, t.why, t.board))
        o.append("")
    o += ["**Pull-up resistors**", "",
          "| Line | Pull-up | Why | On the author's board |", "|---|---|---|---|"]
    for p in d.pullups:
        w = d.wire(p.wire)
        o.append("| %s (%s) | %s pull-up to 3V3%s | %s | %s |" % (
            w.net, w.a[1], p.value, " (from step 1)" if p.shared else "", p.why, p.board_ref))
    o.append("")
    for para in d.md_pullups:
        o += [para + " Many modules already have these resistors - check your module; if it has none, add them.", ""]
    o += ["**Power**", ""] + ["- " + s for s in d.md_power] + ["", "**Check your module**", ""]
    o += ["- **%s:** %s" % (t, s) for t, s in d.md_checks]
    return "\n".join(o) + "\n"


# ---------------------------------------------------------------------------------------------------------------------


# ---------------------------------------------------------------------------------------------------------------------
# docs/hardware.md: the pin tables are copied between marker lines, so the guide shows them without a separate click


def block_markers(name):
    return ("<!-- %s: begin (generated by tools/diagrams/mkdiagrams.py - do not edit by hand) -->" % name,
            "<!-- %s: end -->" % name)


def splice_doc(text, blocks):
    """Replace the text between the marker lines of each diagram with its table. blocks = [(name, body)].
    Returns (new text, [names whose markers are missing])."""
    missing = []
    for name, body in blocks:
        begin, end = block_markers(name)
        i = text.find(begin)
        j = text.find(end, i + len(begin)) if i >= 0 else -1
        if i < 0 or j < 0:
            missing.append(name)
            continue
        text = text[:i + len(begin)] + "\n\n" + body + "\n" + text[j:]
    return text, missing


def doc_blocks():
    return [(d.name, render_md_body(d)) for d in (make() for make in DIAGRAMS)]


def read_text(path):
    with open(path, encoding="utf-8", newline="") as f:
        return f.read()


def update_doc(path):
    """Write the tables into the guide; returns the names whose markers are missing (nothing written for them)."""
    old = read_text(path)
    new, missing = splice_doc(old, doc_blocks())
    if new != old:
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(new)
    return missing


# ---------------------------------------------------------------------------------------------------------------------


def generate(out_dir):
    os.makedirs(out_dir, exist_ok=True)
    names = []
    for make in DIAGRAMS:
        d = make()
        for ext, body in (("svg", render_svg(d)), ("md", render_md(d))):
            name = "%s.%s" % (d.name, ext)
            with open(os.path.join(out_dir, name), "w", encoding="utf-8", newline="\n") as f:
                f.write(body)
            names.append(name)
    return names


def check(ref_dir, doc=None):
    """Compare freshly generated files with ref_dir (and the tables in doc, if given). 0 = up to date, 1 = not."""
    if not os.path.isdir(ref_dir):
        print("directory missing: %s" % ref_dir)
        return 1
    with tempfile.TemporaryDirectory() as tmp:
        names = generate(tmp)
        bad = []
        for n in names:
            ref = os.path.join(ref_dir, n)
            with open(os.path.join(tmp, n), "rb") as f:
                new = f.read()
            try:
                with open(ref, "rb") as f:
                    old = f.read()
            except OSError:
                old = None
            if old != new:
                bad.append(n)
        stale = sorted(n for n in os.listdir(ref_dir)
                       if n.startswith("wiring-") and n.endswith((".svg", ".md")) and n not in names)
    doc_problems = []
    if doc is not None:
        if not os.path.isfile(doc):
            doc_problems.append("file missing: %s" % doc)
        else:
            old = read_text(doc)
            new, missing = splice_doc(old, doc_blocks())
            doc_problems += ["markers missing in %s: %s" % (doc, n) for n in missing]
            if new != old:
                doc_problems.append("tables out of date: %s" % doc)
    for n in bad:
        print("out of date: %s" % os.path.join(ref_dir, n))
    for n in stale:
        print("not generated any more: %s" % os.path.join(ref_dir, n))
    for s in doc_problems:
        print(s)
    if bad or stale or doc_problems:
        print("run: python3 tools/diagrams/mkdiagrams.py")
        return 1
    print("%d diagram files up to date%s" % (len(names), "" if doc is None else ", tables in %s too" % doc))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="Generate the wiring diagrams (SVG) and pin tables (Markdown).")
    ap.add_argument("--out", default=DEFAULT_OUT, help="output directory (default: docs/images)")
    ap.add_argument("--doc", default=DEFAULT_DOC,
                    help="guide that gets the pin tables between its marker lines (default: docs/hardware.md); "
                         "'-' = none")
    ap.add_argument("--check", metavar="DIR", help="compare freshly generated files with DIR instead of writing")
    args = ap.parse_args(argv)
    doc = None if args.doc == "-" else args.doc
    if args.check:
        return check(args.check, doc)
    for n in generate(args.out):
        print(os.path.join(args.out, n))
    if doc is not None:
        missing = update_doc(doc)
        for n in missing:
            print("markers missing in %s: %s" % (doc, n))
        if missing:
            return 1
        print(doc)
    return 0


if __name__ == "__main__":
    sys.exit(main())
