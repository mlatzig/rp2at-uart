# The author's board: dev-pi-pico-zero-02

This folder holds the EAGLE design files of **dev-pi-pico-zero-02**, the author's RP2040-Zero dev board. RP2AT-UART
was developed and tested on it. The board is a generic dev board: a socket for the Waveshare RP2040-Zero, a CH340
USB-serial converter, its own 3.3 V regulator, two SO-8 places for SPI memory chips, pull-up resistors, pin
headers for most GPIOs and a small prototyping grid. Solder bridges connect the parts to the GPIOs.

You do not need this board: the breadboard set-up in [`docs/hardware.md`](../docs/hardware.md) uses the same pins and
runs the same firmware. Use this page if you want to build the board or understand the author's set-up.

| File | Content |
|---|---|
| [`dev-pi-pico-zero-02.sch`](dev-pi-pico-zero-02.sch) | schematic (EAGLE 6.5.0, XML) |
| [`dev-pi-pico-zero-02.brd`](dev-pi-pico-zero-02.brd) | board layout (EAGLE 6.5.0, XML), 85.07 mm x 43.49 mm |
| [`dev-pi-pico-zero-02.pdf`](dev-pi-pico-zero-02.pdf) | schematic as PDF (exported from EAGLE 6.5) |

The files should open in EAGLE 6.5 or later and in tools that import EAGLE XML files (for example KiCad). All
libraries are embedded in the files; you need no extra library. There are no Gerber files.

## Contents

- [Parts](#parts)
- [Solder bridges](#solder-bridges)
- [Pin headers](#pin-headers)
- [Power supply](#power-supply)
- [Schematic and assembled board](#schematic-and-assembled-board)
- [Licence](#licence)

## Parts

Taken from the schematic. U$1 and U$2 are the two memory places; RP2AT-UART uses U$1 for the PSRAM and U$2 for the
NOR flash (C:).

| Part | Value | Note |
|---|---|---|
| C1 | 1 µF | electrolytic, 5 V input of IC1 |
| C2 | 1000 µF | electrolytic, 3.3 V output of IC1 |
| C3 | 100 nF | ceramic, through-hole, 3.3 V output of IC1 |
| C4, C5 | 100 nF | 1206, decoupling of U$1 and U$2 |
| C6, C7 | 22 pF | 1206, load capacitors of Q1 (no function with a CH340C, see below) |
| C8 | 100 nF | 1206, 3.3 V |
| D1 | MBR0540 | Schottky diode, SOD-123, USB VBUS of X1 -> 5 V |
| IC1 | LD1117 3.3 V | voltage regulator, SOT-223 |
| JP1 | PICO_3V3 | 2-pin header with jumper: Zero 3V3 <-> board 3.3 V |
| JP2, JP3, JP6 | PORT3, PORT2, PORT1 | GPIO headers (8, 5 and 9 pins) |
| JP4 | 5V | 2-pin header: 5 V, GND |
| JP5 | 3.3V | 2-pin header: 3.3 V, GND |
| JP7 | SENSOR | 3-pin header: 3.3 V, SENSOR, GND |
| JP8 | I2C | 4-pin header: 3.3 V, SDA, SCL, GND |
| JP9 | USB | 2-pin header: UTXD, URXD of the CH340 |
| JP10 | LSPI | 7-pin header: the memory bus |
| PAD1 | SENSOR | through-hole solder point (2.54 mm / 0.8 mm) |
| PG1 | - | prototyping grid 3 x 3 with power rails (3.3 V, GND) |
| Q1 | 12 MHz | crystal, SM49 (no function with a CH340C, see below) |
| R1, R4, R5 | 4.7 kΩ | 1206, pull-ups of SENSOR, SCL, SDA |
| R2, R3, R6, R7 | 10 kΩ | 1206, pull-ups of HOLD/SIO3, CS1, WP/SIO2, CS2 |
| TP1-TP11 | - | test pads for the solder bridges |
| U$1, U$2 | SO-8 | memory chips (footprint `SO08WIDE` of the SparkFun library, device name AT25FS010); on the author's board U$1 = PSRAM APS6404L, U$2 = NOR flash W25Q128FV; the narrow 150 mil chips fit on the wide pads and solder just as well |
| U$3 | CH340G | USB-serial converter, SOIC-16 (fitted: CH340C, see below) |
| U1 | RP2040-Zero | Waveshare RP2040-Zero module |
| X1 | USB-B | USB-B socket of the CH340, through-hole |

## Solder bridges

Every test pad (TP1-TP11) and PAD1 sits right next to a pin of the GPIO headers JP3 and JP6 (2.54 mm centre to
centre, about 0.22 mm copper gap). A **solder bridge** between the test pad and the header pin connects the part to
the GPIO. Without the bridge the part is cut off from the RP2040 and the GPIO stays free.

RP2AT-UART needs the bridges TP3, TP4 (console) and TP6-TP11 (PSRAM bus); TP5 only with the NOR flash (C:), TP1 and
TP2 only with the DS3231 module. PAD1 is not used.

**UART console (CH340, U$3) - header JP3**

| Test pad | Net | Part | Next to | GPIO | RP2040 function |
|---|---|---|---|---|---|
| TP3 | UTXD | U$3 pin 2 (TXD), JP9.1 | JP3.5 | GP13 | UART0 RX |
| TP4 | URXD | U$3 pin 3 (RXD), JP9.2 | JP3.4 | GP12 | UART0 TX |

**I2C (JP8, pull-ups R4/R5 4.7 kΩ) - header JP3**

| Test pad | Net | Part | Next to | GPIO | RP2040 function |
|---|---|---|---|---|---|
| TP1 | SDA | JP8.2, R5 | JP3.2 | GP10 | I2C1 SDA |
| TP2 | SCL | JP8.3, R4 | JP3.3 | GP11 | I2C1 SCL |

**Sensor / 1-Wire (JP7, pull-up R1 4.7 kΩ) - header JP3**

| Pad | Net | Part | Next to | GPIO | RP2040 function |
|---|---|---|---|---|---|
| PAD1 | SENSOR | JP7.2, R1 | JP3.1 | GP9 | any (for example 1-Wire with a PIO) |

PAD1 is a through-hole solder point (2.54 mm / 0.8 mm), not an SMD pad.

**SPI memory bus (U$1, U$2, header JP10 "LSPI") - header JP6**

| Test pad | Net | U$1 / U$2 | JP10 | Next to | GPIO | 1-bit SPI (RP2AT-UART) | Pull-up |
|---|---|---|---|---|---|---|---|
| TP10 | LCS1 | U$1 pin 1 (/CS) | 2 | JP6.2 | GP1 | CS1 (PSRAM), software | R3 10 kΩ |
| TP9 | LSCK | pin 6 (CLK) | 3 | JP6.3 | GP2 | SCK (PIO side-set) | - |
| TP8 | LMOSI | pin 5 (SIO0/DI) | 4 | JP6.4 | GP3 | MOSI (PIO) | - |
| TP7 | LMISO | pin 2 (SIO1/DO) | 5 | JP6.5 | GP4 | MISO (PIO) | - |
| TP6 | LWP | pin 3 (SIO2/WP) | 6 | JP6.6 | GP5 | reserved: driven high (/WP inactive) | R6 10 kΩ |
| TP11 | LHOLD | pin 7 (SIO3/HOLD) | 1 | JP6.7 | GP6 | reserved: driven high (/HOLD inactive) | R2 10 kΩ |
| TP5 | LCS2 | U$2 pin 1 (/CS) | 7 | JP6.8 | GP7 | CS2 (NOR flash), software | R7 10 kΩ |

- U$1 and U$2 share all bus lines; only the chip selects are separate (CS1 -> U$1, CS2 -> U$2).
- U$1/U$2 pin 4 = GND, pin 8 = 3.3 V (V+), decoupling capacitors C4/C5.
- The names MOSI/MISO are seen from the RP2040. The firmware uses SCK, SIO0 (MOSI) and SIO1 (MISO) only.
- The author's board keeps pins 3 and 7 of both chips on GP5/GP6 (bridges at TP6/TP11, pull-ups R6/R2), the wiring of
  version 1.0 of the firmware. That is fine: the firmware drives GP5 and GP6 high, so /WP and /HOLD stay inactive. On a
  new board you can leave TP6 and TP11 open; R6 and R2 then hold pins 3 and 7 high, like the 3V3 ties of the
  breadboard guide.
- JP10 also brings the bus out of the board (for example for external SPI devices), independent of the bridges.

**GPIOs without a test pad**

| GPIO | Header | Note |
|---|---|---|
| GP0 | JP6.1 | free |
| GP8 | JP6.9 | free |
| GP14, GP15, GP26-GP29 | JP2.7 ... JP2.2 | free (GP26-GP29 = ADC0-ADC3) |
| GP16 | - | WS2812 LED on the Zero (the status LED of RP2AT-UART) |
| GP17-GP25 | - | only on the pads under the Zero, not used |

## Pin headers

| Header | Pin 1 ... last pin |
|---|---|
| JP6 "PORT1" | GP0, GP1, GP2, GP3, GP4, GP5, GP6, GP7, GP8 |
| JP3 "PORT2" | GP9, GP10, GP11, GP12, GP13 |
| JP2 "PORT3" | 3.3 V (V+), GP29, GP28, GP27, GP26, GP15, GP14, GND |

JP3 and JP6 carry only GPIOs; 3.3 V and GND are on JP2, JP4, JP5, JP7, JP8 and the prototyping grid.

## Power supply

- **X1 (USB-B socket of the CH340) feeds the board.** Its VBUS goes through the Schottky diode **D1** (MBR0540, anode
  at VBUS) to the 5 V net VCC.
- **VCC (5 V)** goes to the input of IC1 (with C1), to pin 1 of header JP4 "5V" and to the 5V pin of the Zero (U1
  pin 23). So the Zero is powered from X1 as well.
- **IC1** (LD1117, 3.3 V) makes the board's own 3.3 V, called **V+** in the schematic (C2, C3 at the output). V+
  supplies the CH340 (VCC and V3, so the CH340 works with 3.3 V levels), the memory chips U$1/U$2, all pull-up
  resistors, header JP5 "3.3V", pin 1 of JP7, JP8 and JP2, and the power rails of the prototyping grid.
- **JP1 "PICO_3V3"**: pin 1 = 3V3 of the Zero (U1 pin 21), pin 2 = V+ (IC1). With the jumper fitted, the Zero and the
  board share one 3.3 V. With the jumper open, the Zero runs from its own regulator (RT9013) and the board from IC1.
- The silkscreen label "FUSE" sits near D1; there is no fuse on the board.
- The RP2040-Zero has no SWD and no RUN pin. Firmware is loaded only through the Zero's own USB-C socket (BOOT/RESET
  buttons and drag and drop, see [`docs/using.md`](../docs/using.md#loading-the-firmware)).

## Schematic and assembled board

The schematic shows a **CH340G** (U$3) with its 12 MHz crystal Q1 and the load capacitors C6/C7. The author's board
carries a **CH340C** in the same SOIC-16 footprint. The CH340C has an internal oscillator, so Q1, C6 and C7 have no
function there. If you build the board with a CH340G, fit Q1, C6 and C7.

The silkscreen of the board reads "Dev Pico Zero V2.0".

## Licence

The design files in this folder are licensed under the MIT licence, like the rest of RP2AT-UART (see
[`LICENSE`](../LICENSE) and [`NOTICE`](../NOTICE)).

Exception: the parts U$1 and U$2 come from the **SparkFun-DigitalIC** library of SparkFun Electronics, which is
licensed under the Creative Commons Attribution-ShareAlike 4.0 International licence (CC BY-SA 4.0,
<https://creativecommons.org/licenses/by-sa/4.0/>). These embedded library parts stay under CC BY-SA 4.0; the library
description with this notice is kept in both files.

The embedded library `ch340g` (symbol and package of U$3) is a third-party library of unknown origin. It is not
covered by the MIT licence of this design. If you are its author, please open an
[issue](https://github.com/mlatzig/rp2at-uart/issues).

The other embedded parts come from the standard libraries of CadSoft EAGLE 6.5 (`rcl`, `pinhead`, `v-reg`, `crystal`,
`diode`, `wirepad`, `testpad`, `supply1`, `supply2`), from the author's own library `BaseApp` and from the libraries
`RP2040-Zero` and `ProtoGrid` that the author generated with a script.

Back to [`docs/hardware.md`](../docs/hardware.md).
