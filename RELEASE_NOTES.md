# Release notes

The firmware files are on the [Releases](https://github.com/benb123/Chimera-64/releases) page. To install or update: hold **BOOTSEL** on the module while you press its **RESET** button, then copy the `.uf2` file onto the `RP2350` drive that appears. An update keeps your settings, your ROMs and the learned SID drums.

## 1.0.1 (January 2027)

**If you have a Rev 19 board and 1.0.0, please update:** 1.0.0's 80 columns don't work properly on it.

**Fixed**
- **80 columns on the Rev 19 board:** the picture was garbled or blank.
- **A blank white screen at start:** the board could stop there with a computer connected to USB-C.

**New**
- **WiFi with an ESP-01:** six wires, no soldering, and the board installs the modem firmware (ESP-HushWiFi 1.8) on it for you. It also offers the update if the module has an older version. See [WiFi with an ESP-01](hardware/ESP-01.md).
- **USB MIDI keyboards and synths, with no computer:** a new MIDI port in the boot menu, **USB-C MIDI**. You need a **powered** USB hub, as the C64 can't power your instruments. See [MIDI](USER_GUIDE.md#midi).

**Changed**
- The boot menu says VDC where it said VDU.

**Good to know**
- USB-C MIDI was tested with a Raspberry Pi Pico 2 acting as an instrument, not yet with a hub or a bought keyboard. Please [tell us](https://github.com/benb123/Chimera-64/issues) what works.
- USB-C does one job at a time: a computer, or MIDI instruments.
- The SID drums still need the 80 columns off.

## 1.0.0 (31 December 2026)

The first public release, for the Rev 19 board.

- **Runs as the C64's processor:** a cycle exact 6510 at 1MHz, a turbo 6510 from 2 to 64MHz, or a 65816 at 20MHz with SuperRAM, compatible with the SuperCPU. Or the C64's own 6510 keeps running and the board adds the rest.
- **ROMs from a menu:** KERNAL, BASIC and cartridges, with nothing to swap.
- **REU** up to 8MB, and **80 columns** on the normal video output.
- **MIDI:** acts as a C64 MIDI cartridge, over USB-C to a computer or a serial header, and can send a SID tune's drums.
- **Chimera-VT,** a VT100 terminal, and a **SwiftLink** modem port.
- **A diagnostic** for a sick C64.

**Good to know**
- **Known fault:** the 80 column picture is garbled or blank on the Rev 19 board. Fixed in 1.0.1.
- Most of the testing was on one PAL C64.
- No ROM images are included. It uses the KERNAL and BASIC in your C64, and you can add your own.
- Action Replay cartridges don't work yet.
- If a game stops while it loads, set **CARTRIDGE** to None in the boot menu and try again.
