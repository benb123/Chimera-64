# Programming the Chimera-64

What a program on the C64 can see and use on this board, beyond a normal C64. For how to set the board up, see the [User Guide](USER_GUIDE.md).

A program that knows nothing about the board just runs. Everything here is extra, and most of it follows hardware that already exists: the REU, the SuperCPU, the C128's VDC and the Ultimate 64's speed register. Only the [copper](#copper) is the board's own.

- [What is there, and how to tell](#what-is-there-and-how-to-tell)
- [Speed](#speed)
- [The 65816 and the SuperCPU's registers](#the-65816-and-the-supercpus-registers)
- [REU](#reu)
- [80 columns](#80-columns)
- [Copper](#copper)
- [Addresses the board uses](#addresses-the-board-uses)

## What is there, and how to tell

The user chooses the features in the boot menu, so look for the one you need, not for the board.

| Feature | It needs, in the boot menu | How a program can tell |
|---|---|---|
| Speed control | TURBO CTRL not Off | `$D030` reads `$FC` or `$FE` (a C64's VIC-II reads `$FF`), or `$D031` reads other than `$FF` |
| SuperCPU | Virtual 65816 | `$D0B0` reads `$40`, or `$C0` at 1MHz (a C64 reads `$FF`) |
| REU | REU not Off | As any REU: write to `$DF02-$DF05` and read it back |
| 80 columns | 80 COLUMNS on, and a virtual CPU | [The VDC test](#is-it-there) |
| Copper | 80 COLUMNS on, and a virtual CPU | [Unlock it and read its status](#unlock-it) |

- **Virtual CPUs only:** in PASSIVE mode (the C64's own 6510 runs) there is only the REU.
- **Not with the Final Cartridge III:** the 80 columns and the copper need the memory that it uses.
- **PAL only:** the timing of the 80 columns and the copper is PAL's, 312 lines of 63 cycles.

## Speed

At 1MHz the virtual 6510 keeps to the C64's bus cycle by cycle. At higher speeds:

- **RAM and ROM** run at the CPU's speed.
- **I/O** (VIC-II, SID, CIAs) happens on the C64's real bus at 1MHz, so code full of I/O gains little.
- **Writes to RAM** go to the C64's own RAM too, for the VIC-II to show. All of them do, except those to zero page and the stack (`$0000-$01FF`). So don't put anything there that the VIC-II must show.
- **Disk access** is slowed down to 1MHz by the board. It starts when a write to `$DD00` changes a serial line (bits 3-5), and turbo comes back 50ms after the last use of `$DD00`. The KERNAL and JiffyDOS work like this. A fast loader of your own should select 1MHz itself: its first wait for the drive, with reads alone, would still run in turbo.
- **Delay loops** get shorter. Time things with a CIA timer or the raster.

### Switching the speed

TURBO CTRL in the boot menu decides which registers work. SPEED in the menu is the speed that they switch to.

| TURBO CTRL | `$D030` | `$D031` | After a reset |
|---|---|---|---|
| Off | | | the menu's speed |
| C128 | bit 0: 1 = the menu's speed, 0 = 1MHz. Reads `$FC` + bits 0-1 as written | | 1MHz |
| U64 (`$D031` speed) | | bits 0-3: the speed (below). Reads what was written | the menu's speed |
| U64 (`$D031` + `$D030` bit 0) | bit 0: 1 = the speed in `$D031`, 0 = 1MHz. Reads `$FE` + bit 0 | bits 0-3: the speed | 1MHz |

`$D031`'s speeds, in MHz:

| 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 2 | 3 | 4 | 6 | 8 | 10 | 12 | 14 | 16 | 20 | 24 | 32 | 40 | 48 | 64 |

- These are maximum speeds. What a program reaches depends on what it does.
- Bit 7 of `$D031` (badline timing on an Ultimate 64) does nothing here.
- With the menu's speed at Max, `$D031` starts at 15, but writing 15 selects 64MHz.

## The 65816 and the SuperCPU's registers

With Virtual 65816 chosen, the CPU starts in emulation mode, as on a SuperCPU, and `XCE` switches to native mode. These registers are there only with this CPU.

| Address | Write | Read |
|---|---|---|
| `$D074` | write through only `$8000-$BFFF` (GEOS) * | |
| `$D075` | write through only `$4000-$7FFF` * | |
| `$D076` | write through only `$0400-$07FF` (BASIC) * | |
| `$D077` | write through all of RAM * | |
| `$D07A` | 1MHz | |
| `$D07B` | turbo | |
| `$D07E` | open the registers marked * | |
| `$D07F` | close them | |
| `$D0B0` | | `$40` in turbo, `$C0` at 1MHz |
| `$D0B2` | * bit 7: registers open, bit 6: 1MHz | the same |
| `$D0B3`, `$D0B4` | * the write through mode, as on a SuperCPU | the mode |
| `$D0B5` | | `$00` |
| `$D0B6` | | `$80` always, in native mode too |
| `$D0B8` | * bit 7 or 6: 1MHz | bits 7 and 6: at 1MHz |
| `$D200-$D3FF` | * RAM | RAM |

For `$D074-$D07F` any value will do: it is the write that counts.

"Write through" means which writes to RAM also reach the C64's own RAM, where the VIC-II can show them. Fewer of them is faster. At the start it is all of RAM except zero page and the stack.

**Memory beyond 64KB:**

- **Bank `$01`** has its own 64KB, except that `$01D200-$01D3FF` is the RAM in the table above.
- **The SuperRAM** starts at bank `$02`. It shares the board's 8MB with the REU: up to bank `$7F` with the REU off, and up to `$3F` with a 256KB or 512KB REU. An 8MB REU leaves none, and no bank `$01` either.
- `$D27C/$D27D` hold the first free page and its bank, and `$D27E/$D27F` the page and bank after the last. They are equal if there is no SuperRAM.
- None of the SuperCPU's own ROM is there.

## REU

A 17xx REU at `$DF00-$DF0A`, with 256KB, 512KB or 8MB. It copies, swaps, verifies and fills as the real one does, one byte a cycle, also started by a write to `$FF00`. The CPU stops while it works.

- **8MB:** all 7 low bits of the bank register (`$DF06`) count. Find the size by writing to banks and reading back, not from the status register: its size bit is the same for all three.
- **It works at every speed,** and on the virtual CPUs as well as in PASSIVE mode.
- **An EasyFlash cartridge** has its own RAM at `$DF00`. The user chooses whether that or the REU is there (F1 in the boot menu).

## 80 columns

It looks like a C128's 80 column screen: a VDC (8563) at `$D600/$D601`, with the KERNAL's screen editor working in 80 x 25. **A program that prints through the KERNAL works on both screens unchanged.** The picture comes out of the C64's normal video output, 416 pixels wide.

### Which screen is showing

`JSR $FFED` (SCREEN) returns X = 80 or 40, and Y = 25. Ask again after a switch.

### Is it there

It can be there while the 40 column screen is showing. Reading VDC register 31 moves the address in registers 18 and 19 on by one, and nothing on a plain C64 does that:

```basic
10 V=54784:D=54785
20 POKEV,18:POKED,0:POKEV,19:POKED,0
30 POKEV,31:X=PEEK(D)
40 POKEV,19:P=PEEK(D)
50 IFP<>1THENPRINT"NO 80 COLUMNS":END
60 POKEV,22:W=PEEK(D)AND15
70 PRINT"80 COLUMNS, CHARACTERS";W;"PIXELS WIDE"
```

It changes nothing on the screen, and finds a real C128's VDC as well, in its C64 mode. The width is 5 on this board and 8 on a C128. Don't trust the status register alone: without a VDC, `$D600` is the SID, which can read back the last byte written.

### Switching the screens

Each screen keeps its own text and cursor. Print ESC (`$1B`) and then X:

```
        LDA #$1B
        JSR $FFD2
        LDA #'X'
        JSR $FFD2
```

From BASIC that is `PRINT CHR$(27)"X"`. On the keyboard it is CTRL + ← or CTRL + :, then X.

**ESC then T** is taken too: it swaps your program for Chimera-VT, the [terminal](terminal/README.md), and the same again brings the program back with its memory as it was. Timers, interrupt masks and the SID can't be read back, so they return as the KERNAL sets them. So don't print an ESC that may be followed by T or X, unless you mean it.

### Printing

Use the KERNAL. Never POKE text to `$0400`: it isn't this screen.

- **CHROUT** (`$FFD2`) takes the usual control codes: CLR, HOME, cursor keys, RVS ON and OFF, INST and DEL, and `$0E/$8E` for the case.
- **PLOT** (`$FFF0`): X = row 0-24, Y = column 0-79. `$D3` (column) and `$D6` (row) are kept as on a C64. `$D5` is 79.
- **CHRIN** (`$FFCF`) and INPUT read the screen line. A line can be two rows long, 160 characters, but BASIC's own buffer stops at 88.

### The VDC's registers

Select a register with `$D600`, then read or write it at `$D601`. It is always ready: there is no need to wait for bit 7 of `$D600`, but doing so is right for a C128.

| Register | What it does here |
|---|---|
| `$D600` read | bit 7: ready (always 1). Bit 5: the vertical blank. Bits 0-2: version 1 |
| R12/R13 | the screen's address (starts at `$0000`) |
| R18/R19 | the address for R31 and R30 |
| R20/R21 | the attributes' address (starts at `$0800`) |
| R22 | the characters' width: always reads `$45` (5 pixels) |
| R24 | bit 7: R30 copies (1) or fills (0). Bit 6: the whole screen reversed |
| R25 | bit 6: attributes on |
| R26 | bits 0-3: the background colour, with [the colour cells](#colours) on |
| R30 | copies or fills this many bytes (0: 256), at once |
| R31 | the byte at the address in R18/R19, which then moves on |
| R32/R33 | where R30 copies from |
| R39 | the board's own switches: [below](#r39-the-boards-own-switches) |

Other registers keep what is written to them and do nothing. That includes the VDC's own cursor (R10, R14/R15): the cursor here is the KERNAL's.

An attribute's bits: 7 the other case set (not the one that the screen is in), 6 reverse, 5 underline, 4 blink, 0-3 the colour. **The colour is a C64 colour number,** not one of the C128's RGBI colours.

**The VDC's memory:**

| Address | What |
|---|---|
| `$0000-$0FFF` | the screen and the attributes |
| `$1000-$1FFF` | the same memory again: don't keep a second screen there |
| `$2000-$2FFF` | the upper case characters |
| `$3000-$3FFF` | the lower case characters |

Not there: the bitmap mode, characters 8 pixels wide, sizes other than 80 x 25, and the C128's flag at `$D7`.

### Your own characters

Window frames and icons are defined as on a C128: 16 bytes a character, at `$2000` or `$3000` + code x 16. Set the address in R18/R19 and write 8 lines through R31.

- **5 pixels wide:** bits 7-3 of each byte. A C128 shows all 8. One program can do both with two tables, chosen by R22's low 4 bits (5 or 8). A horizontal line is `$FF` on either.
- **Codes 0-127** of each set can be defined. 128-255 are always the same ones reversed, and lines 8-15 don't exist. Writes to those do nothing, so a C128 program can still send a whole set.
- **Put them back at the end:** read the old ones through R31 first. RUN/STOP + RESTORE on the 80 column screen also restores them.
- **Example:** [w80frame.s](src/tests/C64/timing/w80frame.s) draws a window with its own frame, here and on a C128.

### Colours

By default all text has one colour, which the user chooses in the boot menu, and the attributes' colours don't show. Two switches change that, for the user in the menu and for a program in [R39](#r39-the-boards-own-switches):

- **Text in its own colours** alone: each row takes one colour, the one that most of its characters have.
- **With the colour cells too:** each 8 x 8 pixel cell, about 1.6 characters, takes the colour of the character that covers most of it. The side columns, about 10 characters at each end, take one colour a row. R26 then sets the background.

The colour cells cost the CPU time at 1MHz, as each row then has a badline. While they are on, the board writes the colour RAM (`$D800`) itself, so leave it alone. The 40 column screen gets its colours back after a switch.

### R39: the board's own switches

| Bit | 1 means |
|---|---|
| 0 | ASCII: the lower case set has `{ \| } ~ \ ^ _`. A C program wants this |
| 1 | the top and bottom border in `$D020`'s colour, not the background's |
| 2 | text in its characters' colours |
| 3 | the colour cells |

**Change one bit at a time:** read R39, change your bits, and write it back. The others are the user's settings. Put yours back when the program ends. This turns colour on:

```basic
10 POKE54784,39:B=PEEK(54785)
20 POKE54784,39:POKE54785,B OR 12
```

And at the end, `POKE54784,39:POKE54785,B`. The picture follows within about 60ms.

### Sprites

Sprites 1-4 make the side columns. **0, 5, 6 and 7 are yours,** in any colour, multicolour or expanded.

- **Pointers:** `$33F8` for sprite 0, and `$33FD-$33FF` for 5, 6 and 7. Images go below `$3000` in VIC bank 0 (pointers `$00-$BF`). `$3000-$3FFF` is the board's.
- **Shared registers** (`$D010`, `$D015`, `$D017`, `$D01B`, `$D01C`, `$D01D`): change only bits 0, 5, 6 and 7, by read, change and write. Leave the positions and colours of 1-4 alone.
- **When to move them:** change Y, enable and Y expand in raster lines 251-261, or the rest of that frame's picture is wrong. X, colours and priority can change at any time. The copper can move them anywhere.
- **Lines to avoid:** sprites 5, 6 and 7 disturb the picture with Y at 30-50 or 230-250 (Y expanded: 9-50 or 209-250). Sprite 0 is fine anywhere.

## Copper

The copper writes to the VIC-II, or other I/O or RAM, at a raster line and cycle that you choose, in every frame, **with no interrupt code on the C64**. You send edits to its list through four registers. The board makes each one after the beam has passed its place, so the list never shows half changed.

| Register | Write | Read |
|---|---|---|
| `$D6DC` | read address, low byte | the same |
| `$D6DD` | read address, high byte (`$00-$07`) | the same |
| `$D6DE` | the next byte of an edit. The 8th sends it | the list's byte at the read address, which then moves on |
| `$D6DF` | `$43` then `$48` to unlock. After that, bit 0 = 1 holds the edits, 0 lets them through | status |

Writing `$D6DC`, `$D6DD` or `$D6DF` also starts the edit's bytes again from the first. On a C64 these addresses are the SID's read only registers, repeated, so the writes do no harm there.

### Unlock it

Write `$43` and `$48` (`C` and `H`) to `$D6DF`, then read it: bit 7 set and version 2 in bits 0-3 mean the copper is there. It stays unlocked until the C64 is reset.

**Status:**

| Bit | Meaning |
|---|---|
| 7 | unlocked |
| 6 | edits are waiting |
| 5 | an edit was refused, or dropped as the queue was full, since you last read the status |
| 4 | the queue is full (63 edits) |
| 0-3 | version: 2 |

### An edit

Eight bytes, written to `$D6DE` one after the other:

| Byte | Set (op 0) and remove (op 1) | Clear lines (op 2) | Clear all (op 3) |
|---|---|---|---|
| 0, 1 | raster line 0-311, low byte first | first line | 0 |
| 2 | cycle in the line, 1-63 | 0 | 0 |
| 3, 4 | address to write, low byte first | last line, up to 311 | 0 |
| 5 | value | 0 | 0 |
| 6 | mask: `$FF` for the whole byte | 0 | 0 |
| 7 | 0 or 1 | 2 | 3 |

- **Set** changes the entry with that line, cycle and address, or adds one. **Remove** takes it out.
- **Addresses** `$D000-$DFFF` are I/O, and all others are RAM.
- **Other ops are reserved** and are refused. Don't use them: a later version may give them a meaning.

This example colours the border red from line 100 to 139:

```basic
10 C=55007:Q=55006
20 POKEC,67:POKEC,72
30 S=PEEK(C):IF(SAND128)=0OR(SAND15)<>2THENPRINT"NO COPPER":END
40 POKE55004,0
50 FORI=1TO16:READA:POKEQ,A:NEXT
60 DATA 100,0,1,32,208,2,255,0
70 DATA 140,0,1,32,208,14,255,0
```

The border stays like that, with the program ended, until a reset or this:

```basic
FORI=1TO7:POKE55006,0:NEXT:POKE55006,3
```

### Changing the list

- **Edits are made in the order you send them.** A batch sent within one frame takes effect in one frame.
- **From BASIC,** or anything slower, hold them: write 1 to `$D6DF`, send up to 63, then write 0.
- **A full queue** drops what you send. Wait for bit 4 to clear: `WAIT 55007,16,16`.
- **Reading back:** set the read address to 0 and read `$D6DE`. Entries come 8 bytes each, sorted by line and cycle, and the list ends with line `$FFFF`.

### Masks

With a mask other than `$FF` only its 1 bits change: (old AND NOT mask) OR (value AND mask). The other bits stay as they are, whoever set them.

- **RAM, colour RAM and the VIC-II** can be masked, but not `$D019`, `$D01E` and `$D01F`.
- **The SID and the CIAs can't:** they don't read back what was written. Such an edit is refused.
- **Leave unused VIC-II bits out of the mask:** they read as 1.

### Limits

- **255 entries,** in up to **128 groups** a frame. Writes on consecutive cycles of one line are one group, of up to 24. A write on its own is a group too.
- **Each group costs the CPU about 20 cycles.** 64 groups are about 7% of a frame.
- **Leave about 20 cycles between groups.** One that comes sooner is written late, not lost.
- **Where the VIC-II has the bus** (a badline's cycles 15-54, sprite fetches), a write waits for the first free cycle.
- **Refused:** a line over 311, a cycle outside 1-63, a first line after the last one, a mask that can't work, a 256th entry, a 129th group or a group of over 24. The list stays as it was.
- **At 1MHz** on the 40 column screen a write lands on its exact cycle. In turbo its place isn't guaranteed to the cycle.
- **On the 40 column screen the display must be on.** The copper finds the frame by its first badline, and pauses after 45ms without one.

### With the 80 columns showing

The list goes on running, with these differences:

- **Skipped,** as the 80 columns need them: all writes in cycles 32-57 of any line, and in cycles 5 and 12-14 of lines 50-250; `$D011`, `$D016`, `$D018` and `$D021`; and the positions and colours of sprites 1-4. They run again on the 40 column screen.
- **The shared sprite registers** (`$D010`, `$D015`, `$D017`, `$D01B-$D01D`): your bits 0, 5, 6 and 7 are written, and the board's own used for 1-4.
- **Sprites 0, 5, 6 and 7** can be moved, and used again lower down the screen.
- **A group in a line's first cycles** costs about 30 cycles. Now and then, about 1 in 1000, one on a display line is late.

## Addresses the board uses

These can clash with a program that uses the same places for something else.

| Address | Used for | When |
|---|---|---|
| `$D030`, `$D031` | speed | TURBO CTRL not Off |
| `$D074-$D07F`, `$D0B0-$D0BC`, `$D200-$D3FF` | the SuperCPU's registers | Virtual 65816 |
| `$D600/$D601` and their repeats up to `$D6EF`, except the next row's | the VDC | 80 COLUMNS on |
| `$D6DC-$D6DF` | the copper | 80 COLUMNS on |
| `$D6F0-$D6FF` | the board's KERNAL routines: **don't touch** | 80 COLUMNS on |
| `$DE00-$DEFF` | a cartridge, or [the MIDI interface or modem](USER_GUIDE.md#midi) chosen | if chosen |
| `$DF00-$DFFF` | the REU, or a cartridge | if chosen |

**A second SID** at `$D600` or thereabouts can't work with 80 COLUMNS on.
