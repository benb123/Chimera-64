# Chimera-64 User Guide

The Chimera-64 plugs into the C64's cartridge port. It can replace the C64's CPU with a faster virtual one, add an
REU (RAM Expansion Unit), and load other KERNAL, BASIC and cartridge ROMs. Everything is chosen from a menu
on the C64's own screen.

## 1. Features

- **Virtual 6510.** A replacement for the C64's CPU, compatible down to the cycle at 1MHz, including the
  undocumented opcodes. It can also run at 2, 4, 8 or 20MHz, or flat out (MAX).
- **Virtual 65816 (SuperCPU style).** Runs at 20MHz like a CMD SuperCPU, or at any of the other speeds. It
  supports the SuperCPU's speed and optimisation registers (`$D07x`, `$D0Bx`). With the FOR loop benchmark
  it scores the same as VICE and close to a real SuperCPU.
- **Disk access at 1MHz.** Disk loading slows to 1MHz on its own, so the KERNAL, JiffyDOS and fast loaders
  all work. Turbo speed comes back about 50ms after disk access ends.
- **REU.** A 1764 (256KB), 1750 (512KB) or 8MB REU, compatible with the 17xx REUs including their DMA
  timing.
- **Passive mode.** The C64's real 6510 runs, with the REU still available.
- **ROM library.** Alternative KERNALs (such as JiffyDOS), BASICs and cartridges are kept in the Chimera-64's
  flash. These include 8K, 16K and Ultimax carts, and the bank switched Final Cartridge III, EasyFlash and
  Simons' BASIC. Action Replay doesn't work yet.
- **Freeze button.** For Final Cartridge III.
- **USB console.** Lets you see and type on the C64's screen, change options and reset the C64 from a computer
  (`tools/c64term.py`).

## 2. Getting the ROMs onto the cartridge

The ROMs live in a ROM library in the Chimera-64's flash, separate from the firmware. Adding ROMs doesn't
change the firmware, and changing the firmware doesn't remove the ROMs.

1. **Gather your ROM files in one folder** (subfolders are fine):
   - `.bin` files: 8KB KERNAL or BASIC images, and 8KB or 16KB cartridge dumps.
   - `.crt` files: cartridges.
2. **Build the library:**

   ```
   python3 tools/romscan.py ~/path/to/my/roms
   ```

   The script identifies each file and writes `romsets/rom_library.uf2`. It tells you what it skipped and why,
   such as drive ROMs, character ROMs and unsupported bank switched carts. Add `--dry-run` to only see what it
   would use.
3. **Put the Chimera-64 into USB drive mode.** Hold **BOOTSEL** on the Pico board while pressing its **RESET**
   button. A drive called `RP2350` appears on your computer.
4. **Copy `rom_library.uf2` onto that drive.** The Pico restarts when the copy finishes.
5. **Choose your ROMs** in the boot menu (section 4).

To rename or remove entries, edit the generated `romsets/roms.toml`, then rebuild with
`python3 tools/romcfg.py romsets/roms.toml`. Each ROM keeps its slot when you add others, so your saved
choices still work after a rebuild.

Firmware updates work the same way, and also bring the latest drum maps for the **SID drums** (see [MIDI](#midi)): copy the firmware's `.uf2` file onto the `RP2350` drive. If the C64
doesn't come back after an update, press the Pico's **RESET**.

## 3. Special keys

**Hold one of these while switching the C64 on:**

| Key | Effect |
|---|---|
| **C=** | Open the boot menu |
| **F1** | Turn the Chimera-64 off for this boot (a plain C64) |
| **RUN/STOP** | No REU for this boot |
| **CTRL** | A 512KB REU for this boot (it starts faster: less memory to test) |

**While running:**

| Key | Effect |
|---|---|
| **SHIFT + SHIFT + INST/DEL** (both SHIFTs, held) | Restart into the boot menu |
| **Freeze button** | Freeze, with Final Cartridge III chosen as the cartridge |
| **Pico's RESET button** | Restart the Chimera-64 and reset the C64 |

## 4. The boot menu

Open it by holding **C=** while switching on, or with **SHIFT + SHIFT + INST/DEL** at any time.

All the options are on one page, which is taller than the screen: it scrolls to the option you choose. Press **SPACE** to
open an option (**+**): its choices appear below it. **SPACE** or **RETURN** takes the choice and closes it again. If you
press nothing for 5 seconds, the page scrolls down and up by itself, so you can read all of it. Any key brings you back
to where you were.

| Option | Choices |
|---|---|
| **BOOT MODE** | Off (a vanilla C64), Passive (the real 6510 plus the REU), Virtual 6510, Virtual 65816 (SCPU) |
| **SPEED** | 1, 2, 4, 8, 20, 24, 32, 40, 48 or 64MHz, or Max. Applies to the virtual CPUs. 1MHz is exactly a C64. The speed is a maximum: how fast it gets depends on the program. The 65816 has no 64MHz, as it doesn't get that fast: choose Max (about 32MHz in BASIC). |
| **TURBO CTRL** | How programs can switch the speed: Off (they can't), C128 (`$D030` bit 0) or U64 (`$D031`, with or without `$D030` bit 0) |
| **REU** | Off, 256KB (1764), 512KB (1750), 8MB. Shown as Off, and fixed, with a cartridge that uses `$DF00` itself (below) |
| **KERNAL** | The C64's own, or one from the ROM library |
| **BASIC** | The C64's own, or one from the ROM library |
| **CARTRIDGE** | None (a real cartridge plugged in is still used), or one from the ROM library. An 8K or 16K cartridge covers memory from `$8000`, as a real one does, even when you see the normal READY prompt. If a game stops while it loads, try None first |
| **80 COLUMNS** | Off or On. Open it to choose the colours of the text, the background and the border too, with a small screen that shows them, and whether text shows in one colour or in all the colours programs print it in |
| **SID JINGLE** | The tune at power on, and the menu's own sounds: Off, 25%, 50%, 75% or 100% of their volume. The menu's sounds follow at once, the tune from the next start |
| **DRUM CHECK** | Off, or its volume, 25% to 100%: with MIDI's **SID drums**, a short drum fill over MIDI when the board starts |
| **MIDI** | Off, DIN (the serial header) or USB (the USB-C port: a computer, or USB keyboards and synths), and the MIDI cartridge to act as (see [MIDI](#midi)) |

| Key | Action |
|---|---|
| **CRSR UP/DOWN** | Choose an option |
| **CRSR LEFT/RIGHT** | Change it |
| **SPACE** | Open it, to see all its choices |
| **A-Z, 0-9** | On KERNAL, BASIC or CARTRIDGE: open the list at that letter |
| **F1** | On CARTRIDGE, with an EasyFlash cartridge: its RAM or the REU at `$DF00` |
| **RETURN** | Save and boot |
| **RUN/STOP** | Boot without saving (for this boot only) |

In an open option:

| Key | Action |
|---|---|
| **CRSR UP/DOWN** | Move through the choices |
| **CRSR LEFT/RIGHT** | In a list: a page up or down. On MIDI: the port. On 80 COLUMNS: change the colour |
| **A-Z, 0-9** | In a list of ROMs: jump to that letter |
| **F1** | In the list of cartridges, on an EasyFlash one: its RAM or the REU at `$DF00` |
| **D** | On 80 COLUMNS: the colours it had at first |
| **U** | On MIDI's **SID drums**: unknown tunes on or off |
| **F** | On MIDI's **SID drums**: forget all learned tunes, or keep them after all |
| **RETURN** or **SPACE** | Take the choice and close it. On 80 COLUMNS, close it with **RETURN** (on *Off* or *On* it chooses that too): **SPACE** makes the change and stays open |
| **RUN/STOP** | Close it and leave it as it was. On 80 COLUMNS what you changed is kept |

**EasyFlash and the REU:** an EasyFlash cartridge has 256 bytes of RAM at `$DF00`, where the REU's registers are too, so
there can only be one of them. **F1** chooses which, and each EasyFlash cartridge keeps its own choice:
- **256B RAM** (what they start with): as the real cartridge. The REU is off while that cartridge is chosen, and the size
  you set comes back with another one.
- **The REU:** for programs that use an REU and not the cartridge's RAM, such as Chimera-C.

A cartridge can also start with the REU: select it in `rom-library.py`, press **REU at $DF00**, then build and upload (or
put `df00 = "reu"` in its entry in `roms.toml`). A choice made with **F1** on the board comes
before that, also after another upload: the menu then shows both, for example `$DF00: 256B RAM (library: REU)`. **F1** back to
the library's, saved with **RETURN**, and the cartridge follows the library again.

The Final Cartridge III uses `$DF00` itself, so the REU is always off with it.

In PASSIVE mode the speed, the turbo control and the 80 columns are fixed, and only 8K and 16K cartridges are listed.

**Which speed to pick:**
- **1MHz:** for games and demos. Their timing depends on the C64's real speed.
- **20MHz or MAX:** for BASIC, GEOS-style applications and anything else that just wants to go faster.
- **2MHz to 8MHz:** for software that misbehaves at full speed.

### MIDI

The board can act as a C64 MIDI cartridge. On **MIDI** in the boot menu, **CRSR LEFT/RIGHT** chooses the port, and
**SPACE** opens it to choose the cartridge too (**CRSR UP/DOWN**).

**The port** is where the MIDI goes. One is active at a time:

| Port | Connects to | You need |
|---|---|---|
| **Off** | Nothing | |
| **Serial (RX/TX pins)** | Synths and keyboards with 5-pin DIN plugs, on the board's serial header (J2: TX is MIDI OUT, RX is MIDI IN) | A MIDI circuit (below) |
| **USB-C to computer** | A Mac or PC, which sees a MIDI port named **Chimera-64** | A USB cable that carries data |
| **USB-C MIDI (keyboards, synths)** | USB MIDI keyboards, synths and drum machines, with no computer | A **powered** USB hub with a USB-C plug, or a hub and a USB-C adapter (below) |

**USB-C to computer:** choose **Chimera-64** as the MIDI input or output in your music program. GarageBand listens to every MIDI
input by itself: select a software instrument track and play. The console stays on the same cable.

**USB-C MIDI (keyboards, synths):** play a C64 music program from a USB keyboard, and let it play USB synths.

- **Use a powered hub,** one with its own power supply. The C64 can't power your instruments. Connect the hub to the board's
  USB-C socket, and the keyboards and synths to the hub. If the hub has an ordinary USB-A plug, add an adapter with a USB-C
  plug and a USB-A socket (often sold as "OTG").
- Up to 4 instruments at once. What they play all goes to the C64, and what the C64 plays goes to all of them. They can be
  plugged in and out while it runs.
- They must be standard ("class compliant") USB MIDI devices: the kind that needs no driver on a computer.
- There is no console on USB-C then, and no computer or modem.
- It is new: tested with a Raspberry Pi Pico 2 acting as a USB MIDI instrument, not yet with a hub or a bought keyboard. Please
  [tell us](https://github.com/benb123/Chimera-64/issues) what works.

**The cartridge** is the one your C64 program was written for:

| Setting | Registers | Interrupt | Choose it for |
|---|---|---|---|
| **Sequential** | `$DE00-$DE03` | IRQ | Sequential Circuits, Geerdes, Dr. T's |
| **Passport/Syntech** | `$DE08-$DE09`, timer `$DE00-$DE07` | IRQ | Passport, Syntech, Sentech, Sonus, Music Data |
| **Datel/Siel/JMS** | `$DE04-$DE07` | IRQ | Datel, Siel, Jellinghaus (JMS), C-Lab, Steinberg |
| **Namesoft** | `$DE00-$DE03` | NMI | Namesoft |
| **Maplin** | `$DF00-$DF01` | IRQ | The Maplin kit. The REU is off with it, as both live at `$DF00` |
| **Moog Song Producer** | `$DE00-$DE07` | IRQ | Song Producer (experimental). Only its MIDI IN and output W |
| **Kerberos** | set by the program (`$DE39/$DE3A`) | IRQ, NMI | Programs for the Kerberos. Only its MIDI, not its flash and RAM |
| **SID drums** | none | none | Playing a drum kit along with the C64's own music (below). No cartridge is there for programs |

If a program lets you choose its interface, pick the same one in both places. Sequential, Passport and Datel are the
most widely supported.

**SID drums** sends the drums of the music that is playing as MIDI notes on channel 10, on any of the ports. It knows seven
tunes so far: Arkanoid, Armalyte, Commando, Monty on the Run, Turbo Outrun, Wizball and Zoids. It finds the tune by itself within a second or
so of the music starting; other music sends nothing. The SID still plays its own drums too. In GarageBand, select a
**drum kit** track first, as it plays whichever track is selected. About 2 seconds after the
board starts, or after the computer or synth connects, it plays toms with a bass drum, ending in a crash, so you can hear that all is connected. The
C64's RESET button doesn't repeat it. **DRUM CHECK** in the boot menu sets its volume, or turns it off. Wizball's title music has no drums; they are in the high score music.

**Unknown tunes** (off at first) lets it try music it doesn't know: it works out which sounds are drums while the music
plays. Turn it on in the boot menu: open **MIDI**, go to **SID drums**, press **U** and then **RETURN**. Or use
`!midi unknown on` and `!save` on the console. Expect the first few seconds to have few drums, and some wrong ones: a kick
sent as a tom, or a click on a melody taken for a hi-hat. Drums that are samples aren't found. The seven tunes above always
use their own checked drums.

It remembers what it learned, so the next time that tune plays its drums are there almost from the first hit. Let the tune
play for at least 10 seconds, then **press RESET** (or open the menu) **before you switch the C64 off**: that is when it is
saved. There is room for 64 tunes, and the oldest give way.

To see what it made of the music, open the boot menu, then **MIDI**, and go to **SID drums**. The line **Last tune** says one of:

| Last tune | Meaning |
|---|---|
| A name, such as *Wizball* | A tune it knows, with its checked drums |
| *learned, 6 drums* | It worked out 6 drum sounds, and remembers them |
| *learning, 4s of 10s* | It hasn't played for long enough to be remembered |
| *3 drums, can't be kept* | It plays the drums it found, but will have to learn them again next time |
| *no drums found* | It listened, and heard none |
| *unknown, not learned* | A tune it doesn't know, with **Unknown tunes** off |

*OFF* in that line means that the SID drums can't run with the other settings: they need **80 COLUMNS** off, and don't go with
EasyFlash, Final Cartridge III, Simons' BASIC and other bank switched cartridges.

It is blank again (*none since power on*) after the C64 has been off. Music of less than 3 seconds doesn't count.

To clear them all, open **MIDI** in the boot menu, go to **SID drums** (it shows how many there are), press **F** and then
**RETURN**, and **RETURN** again to save and boot. With **RUN/STOP** instead, nothing is cleared. `!midi unknown forget` on
the console does it at the next reset.

**The serial header needs a MIDI circuit.** It is 3.3V logic, not a MIDI socket: use an optocoupler with a 3.3V output on the
input, and a driver on the output. Don't connect a MIDI cable, or anything at 5V, straight to it.

**Limits:**
- VIRTUAL 6510 and VIRTUAL 65816 only, not PASSIVE.
- Not with Final Cartridge III, EasyFlash or Simons' BASIC: the cartridge wins and MIDI stays off.
- With the port on SERIAL, the serial header is no longer a console. The USB console still works.
- SID drums are off with the 80 columns on.
- Both USB-C ports keep to MIDI's normal speed (31250 baud), as the C64's programs expect.
- One port at a time: a modem on the serial header and MIDI on USB-C don't go together.
- The cartridges' extra sockets (tape and drum sync, clock in, footswitch) aren't there.

From the console, `!midi` shows the port, the interface and its byte counts, `!midi list` the names, `!midi NAME` and
`!midi port off|serial|usb|host` then `!save` set them, and `!midi out 90 3C 40` sends those bytes. `src/tests/C64/midi/miditest.prg` tests it from the C64;
with TX and RX joined (and nothing else on them), or `tools/usbmidi.py echo` on a Mac, it also tests receiving.

### SwiftLink (a modem's serial port)

The board can also act as a SwiftLink, the serial cartridge terminal programs such as CCGMS and Chimera-VT know. In the boot
menu's **MIDI** page choose the cartridge **SwiftLink (modem)** and one of two ports. It isn't MIDI, but it takes the place
of the MIDI cartridges: one at a time. Virtual CPUs only. On the console: `!midi swiftlink`, then `!midi port serial` or
`!midi port usb`, then `!save` (which restarts the board).

In the terminal program: SwiftLink at `$DE00`, NMI, up to 38400 baud.

**Serial (RX/TX pins): a modem on the board, no computer needed.** **An ESP-01 needs only six wires,
and the board installs its firmware:** follow [WiFi with an ESP-01](hardware/ESP-01.md). For another modem:

| Board, serial header (J2) | Modem |
|---|---|
| GPIO 14 (TX) | RX |
| GPIO 15 (RX) | TX |
| GND | GND |

- Both sides are 3.3V. Never connect 5V or a real RS232 plug (12V) to these pins.
- Give the modem its own 3.3V supply, with the grounds joined, unless you know the board's can spare what it takes: an ESP-01
  takes 300mA in short bursts.
- The port runs at the speed the terminal program sets. It must be the modem's: 19200 for ESP-HushWiFi.
- There is no RTS line, so have the modem pause by XON/XOFF: `AT$FLOW=1` on ESP-HushWiFi, and in Chimera-VT's menu F, Flow
  control XON/XOFF. Without it text is lost when the C64 falls behind.
- The console is then on USB only. A debug probe's serial wires are on the same two pins: take them off first.
- `!midi loop on` sends back inside the chip what the C64 sends: a test without a modem. `!midi loop off` ends it.

**USB-C to computer.** Your computer then sees a second serial port beside the console's, and `tools/swiftlink.py` answers:

- `python3 tools/swiftlink.py` is a modem: type `ATDT host:port` on the C64 to call a BBS, `ATDT shell` for a shell on the
  computer, and `+++`, a second's wait and `ATH` to hang up.
- `python3 tools/swiftlink.py --shell` goes straight to the shell.
- `python3 tools/swiftlink.py --modem /dev/cu.usbserial-1130` joins the C64 to a real modem on the computer, such as an ESP-01
  in its USB adapter (`--baud` for another speed than 19200).

Nothing is lost when the C64 is slow: the computer waits.

## 5. Theory of operation (for the nerds)

The Chimera-64 is an RP2350B microcontroller with 8MB of PSRAM on a cartridge board.

### Taking over the bus

The cartridge port carries the C64's address and data buses, the clock (PHI2), R/W, BA (the VIC-II's "bus
available"), `_IRQ`, `_NMI`, `_RESET`, `_GAME`, `_EXROM` and `_DMA`. In the active boot modes the Chimera-64
holds `_DMA` low, which takes the real 6510 off the bus for good. From then on, the RP2350 drives the address
bus and R/W in time with PHI2, exactly as a 6510 would.

Bus cycles are handled by the RP2350's PIO state machines:
- They wait for PHI2.
- They drive the address and data.
- They latch read data at the end of the cycle.
- They hold reads while BA is low, so the VIC-II's badlines and sprite fetches stall the CPU just as they
  stall a real 6510.

The CPU core queues bus operations into a PIO FIFO, and that FIFO is what keeps the CPU in step with the
C64's clock.

### Memory

The Pico keeps a full copy of the C64's 64KB RAM, plus the KERNAL, BASIC, character and cartridge ROMs.
- **Writes** go to both the copy and the real RAM, so the VIC-II sees the screen.
- **Reads** of RAM and ROM are answered from the Pico's copies. The C64 still sees a bus cycle, but the
  value comes from the Pico, which is how alternative ROMs work without any real ROM changing.
- **The PLA's memory map** follows the 6510 port (`$00/$01`) and the cartridge lines.
- **I/O reads and writes** (VIC-II, SID, CIAs, colour RAM) always go to the real chips.

### The CPU cores

- **1MHz, both CPUs:** an instruction-level core runs each instruction as straight-line code, issuing every
  bus cycle in the real chip's order. This includes dummy reads and the double write of read-modify-write
  instructions. The 6510 core is derived from floooh's cycle-exact `m6502.h`. Interrupts are sampled where the
  real chip samples them, including its quirks (the branch delay, the NMI taking over a BRK or IRQ, and RDY
  stalls). The 65816 uses a cycle-exact interpreter for emulation mode, with a full 65816 core for anything
  else.
- **Turbo:** a fast interpreter runs batches of instructions from the Pico's copies of memory, with no bus
  cycles at all. Only these touch the real bus:
  - **I/O:** a real 1MHz bus cycle.
  - **Writes the VIC-II might need to see:** queued to the PIO as the SuperCPU's write buffer would. Like a
    SuperCPU, zero page and the stack aren't written through by default, which is a large part of the speed.

  Bus stalls are charged using VICE's SuperCPU timing model. A throttle then holds the CPU to the chosen MHz.
  Whatever the fast interpreter doesn't run (interrupt entry, decimal mode, read-modify-writes of I/O, the
  unstable undocumented opcodes) is passed to the cycle-exact core for that one instruction.
- **Disk access:** a write to CIA2's port A (`$DD00`) that changes the serial bus lines switches to the
  cycle-exact core at 1MHz. Turbo returns about 50ms after the last `$DD00` access.

### The two RP2350 cores

- **Core 0** runs the CPU with interrupts off, because a single interrupt could cost the C64 a bus cycle.
- **Core 1** runs the USB console, the RESET button, the freeze button and the statistics.

### REU

The REU's memory is the PSRAM. Its registers sit at `$DF00`. DMA transfers between the REU and the C64 are
real bus cycles, done by the same PIO, at the 17xx's speed of one byte per cycle. A transfer can also be
started by a write to `$FF00`.

### Passive mode

The real 6510 runs. The Chimera-64 only watches the bus and answers when the REU's registers are accessed,
and does the REU's DMA.

### Testing

`tools/c64term.py` drives the C64 over USB: it types, reads the screen, changes options, resets and updates
the firmware. Tests can therefore run without anyone at the keyboard. The virtual CPUs' fast interpreters are
checked instruction by instruction against the cycle-exact cores (`src/6502/test_m65fast.c`,
`src/65816/test_w65fast.c`). The cycle-exact cores themselves are checked against the VICE test programs.
