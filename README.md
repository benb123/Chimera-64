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
- **MIDI over USB**, or DIN plugs with a small circuit.
- **A terminal built in:** Chimera-VT, a VT100 in 80 columns.
- **Diagnoses a sick C64:** the board runs the tests itself, even with bad RAM.

## Where things are

The hardware files and the firmware aren't here yet. They come in this order:

1. **The hardware files,** once the newest board has been built and tested.
2. **The firmware and its source,** together.

Come back soon!

## Free and open

- The firmware will be free software, under the **GNU GPL, version 3 or later**. The hardware is under the **MIT licence**. See [README-LICENSING.md](README-LICENSING.md).
- You may change and share all of it. Only the **name** is kept for the official releases, so that "Chimera-64" always means the same thing: see [NAME-POLICY.md](NAME-POLICY.md).
- Want to help? See [CONTRIBUTING.md](CONTRIBUTING.md).
- It stands on other people's work: see [CREDITS.md](CREDITS.md).

You don't need any ROM files to start: the KERNAL and BASIC in your C64 are used by default. None are included, so for others you add your own.

SuperCPU™, Commodore 64 and the other product names belong to their owners. Chimera-64 is an independent project, not connected with them.
