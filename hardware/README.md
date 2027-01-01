# Chimera-64 hardware

The cartridge board: one RP2350B module, three bus transceivers and a handful of ordinary parts. Everything is through-hole, except one memory chip that you solder to the module.

> **Status:** these are the files Rev 19 was manufactured from (December 2026). It has been **built and works in a PAL C64**. That is one board so far, so check yours carefully. It does nothing without [the firmware](https://github.com/benb123/Chimera-64/releases).

| Top (faces up in the C64) | Bottom |
|---|---|
| ![Top of the board](images/board-top.png) | ![Bottom of the board](images/board-bottom.png) |

## Files

| | |
|---|---|
| [schematic.pdf](schematic.pdf) | The schematic |
| [gerbers/](gerbers/) | The Gerber and drill files, as sent to the manufacturer. Only the printed name was changed since. The files inside still start with Pico6510, the project's working name |
| [kicad/](kicad/) | The KiCad 10 project |

## Ordering the board

Upload the zip file from [gerbers/](gerbers/) to a PCB manufacturer, and choose:

- **2 layers, 1.6mm thick.** Other thicknesses don't fit the C64's connector. The size is 58.5 x 86mm.
- **A gold finish** (ENIG or hard gold), for the contacts that plug into the C64. Tin wears and makes poor contact.
- **A bevelled edge** on the contacts, if offered. It slides into the connector more easily. The manufacturer may ask to shorten the contacts slightly for it.

## Parts

| Part | Quantity | What |
|---|---|---|
| U2 | 1 | WeAct Studio RP2350B core board (16MB flash). WeAct Studio sells it on AliExpress; [their page about it](https://github.com/WeActStudio/WeActStudio.RP2350BCoreBoard) shows what it looks like |
| on U2 | 1 | 8MB PSRAM chip, 3.3V, SOIC-8: APS6404L-3SQR. It goes in the empty place on the back of the module, which is sold without it |
| U1, U3 | 2 | SN74HCT245N, DIP-20 |
| U4 | 1 | SN74LVC245AN, DIP-20. **Not an HCT or LS type:** it protects inputs that can't take 5V |
| C1 - C4 | 4 | 0.1uF ceramic, 5mm pin spacing |
| C5, C6 | 2 | 100uF electrolytic, 10V or more, 6.3mm wide, 2.5mm pin spacing |
| R1 | 1 | 1K |
| R2 | 1 | 220 ohm |
| R3 | 1 | 10K |
| D1 | 1 | Schottky diode, 1A and 20V or more: 1N5817 or 1N5819, for example. Not an ordinary diode like the 1N4001: it loses too much voltage |
| J1 | 1 | 2 x 4 pin header, 2.54mm (for expansions) |
| J2, J3 | 2 | 1 x 3 pin header, 2.54mm, right angle |
| | 3 | DIP-20 sockets |
| | 4 | 1 x 15 pin headers for the module, usually supplied with it |

## Building it

Parts go on both sides, and some cover the solder joints of others, so the order matters:

1. **The memory chip,** on the back of the module, with pin 1 (the dot) where the module marks it. It can't be reached once the module is on the board.
2. **The four 0.1uF capacitors, C1 - C4,** on the bottom. Do these first: the sockets for the chips go on the opposite side, right over the joints of C1, C2 and C3, and the module goes over C4's. Solder them from the top and cut the wires short. They go in either way round.
3. **The rest of the bottom:** R1, R2, R3, D1, J2 and J3, also soldered from the top and cut short.
   - **D1:** the end with the stripe goes in the square hole, marked **K**. The diode is longer than the space between its holes, so stand it on end.
4. **Top:** the three sockets, with their notches as printed, then J1.
5. **C5 and C6.** These two must go in the right way round, and **the board doesn't mark which side is which**. The stripe on the capacitor is the negative (-), and the longer wire is the positive (+). Hold the board with the top facing you and the gold contacts at the bottom:

   | | Positive (+), longer wire | Negative (-), striped side |
   |---|---|---|
   | **C6** (near J1) | Left hole | **Right hole** |
   | **C5** (above U4) | Lower hole, nearer the contacts | **Upper hole**, nearer J1 |

   Not sure? Check with a meter before you solder: both negative holes are connected to GND (J1 pin 8).
6. **The module (U2),** components up, with its USB-C socket at the edge away from the gold contacts. **Its header pins must stand up straight,** or the module won't sit flat. On each strip, solder only one or two pins first. Check that it is straight and flat, and if not, melt those joints again and move it. Then solder the rest.
7. **Put the chips in,** with their notches as printed. The 74LVC245 goes in U4, on the left.

Before the first power on, check with a meter that 5V, 3V3 and GND on J1 aren't connected to each other.

**Always switch the C64 off before you plug the board in or take it out.**

## Connectors

| | Pins | For |
|---|---|---|
| J1 | 1 TX, 2 5V, 3 SCK, 4 3V3, 5 CSn, 6 _RST, 7 RX, 8 GND | 3.3V power for an ESP-01, and expansions (in the works) |
| J2 "UART" | TX, RX, GND | Console, MIDI circuit or modem. **3.3V only.** See [WiFi with an ESP-01](ESP-01.md) |
| J3 "Freeze SW" | X, FZE, GND | A push button between FZE and GND freezes a program. X is for the ESP-01 |

## Licence

MIT: see [LICENSE-HARDWARE](../LICENSE-HARDWARE) and [README-LICENSING.md](../README-LICENSING.md). [Chimera64_Cart-rescue.kicad_sym](kicad/Chimera64_Cart-rescue.kicad_sym) holds two symbols from [KiCad's libraries](https://www.kicad.org/libraries/license/), under KiCad's own licence (CC BY-SA 4.0 with an exception for designs).
