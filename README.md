# Chimera-64
A feature packed RP2350B based software cart for the Commodore 64.

## Try the boot menu

**[Open it in your browser](https://benb123.github.io/Chimera-64/)**: the menu the board starts with, its sounds and a short guided tour. Nothing to install.

## What it does

- **No more ROM swapping:** it starts with the KERNAL and BASIC in your C64. Pick others, or a cartridge, from a menu, even on a plain 1 MHz C64.
- **SuperCPU™ compatible:** a virtual 65816 at 20 MHz, with SuperRAM.
- **Turbo 6510:** speed settings from 2 to 64 MHz.
- **Still a real C64:** cycle exact at 1 MHz, or let the C64's own 6510 run.
- **REU built in:** up to 8MB.
- **80 columns** on the normal video output: a screen 416 pixels wide, not the usual 320, using the side borders too.
- **MIDI over USB:** to a computer, or to USB keyboards and synths with no computer (on a powered hub). Or DIN plugs with a small circuit.
- **A terminal built in:** Chimera-VT, a VT100 in 80 columns.
- **WiFi for the price of an ESP-01:** [six wires](hardware/ESP-01.md), and the board installs the modem firmware itself.
- **Diagnoses a sick C64:** the board runs the tests itself, even with bad RAM.

## Get started

1. **Build the board:** [hardware/](hardware/) has the schematic, the files to order it, the parts list and the steps. The current board is Rev 19. It is all through-hole, except one memory chip.
2. **Put the firmware on it:** download the `.uf2` file from [Releases](https://github.com/benb123/Chimera-64/releases). Hold **BOOTSEL** on the module while you press its **RESET** button, then copy the file onto the `RP2350` drive that appears on your computer.
3. **Switch the C64 off,** plug the board in, and hold **C=** while you switch on: that opens the boot menu.

The [User Guide](USER_GUIDE.md) has the rest: every option, adding your own ROMs, the special keys, MIDI and the terminal.

**This is the first public release,** so expect a few rough edges. Most of the testing was on one PAL C64. If something doesn't work, please [open an issue](https://github.com/benb123/Chimera-64/issues).

## Where things are

| | |
|---|---|
| [USER_GUIDE.md](USER_GUIDE.md) | Using it |
| [RELEASE_NOTES.md](RELEASE_NOTES.md) | What changed in each version |
| [hardware/](hardware/) | The board: schematic, KiCad project and Gerbers |
| [PROGRAMMING.md](PROGRAMMING.md) | Writing C64 programs that use its features |
| [SID_DRUMS.md](SID_DRUMS.md), [SID_ANALYSER.md](SID_ANALYSER.md) | How it plays a tune's drums over MIDI, and plans for more |
| [terminal/](terminal/) | Chimera-VT, the terminal |
| [src/](src/), [BUILDING.md](BUILDING.md) | The firmware's source, and how to build it |
| [tools/](tools/) | Scripts for your computer: the ROM library, the console, tests |

## Free and open

- The firmware is free software, under the **GNU GPL, version 3 or later**. The hardware is under the **MIT licence**. See [README-LICENSING.md](README-LICENSING.md).
- You may change and share all of it. Only the **name** is kept for the official releases, so that "Chimera-64" always means the same thing: see [NAME-POLICY.md](NAME-POLICY.md).
- Want to help? See [CONTRIBUTING.md](CONTRIBUTING.md).
- It stands on other people's work: see [CREDITS.md](CREDITS.md).

You don't need any ROM files to start: the KERNAL and BASIC in your C64 are used by default. None are included, so for others you [add your own](USER_GUIDE.md#2-getting-the-roms-onto-the-cartridge).

SuperCPU™, Commodore 64 and the other product names belong to their owners. Chimera-64 is an independent project, not connected with them.
