# Chimera-VT

An 80 column VT100 / ANSI X3.64 terminal for a standard Commodore 64, PAL or NTSC. A REU is optional.

![The test page](testpage.png)

- 80 x 24 and a status line, 4 x 8 pixel characters; or 40 x 24 in the C64's own 8 x 8 ones (CTRL + ←, then X)
- VT100: scroll regions, origin and insert modes, tab stops, line drawing, underline, reverse, reports
- ANSI's 16 colours (256 and RGB colours become the nearest), the alternate screen, insert/delete line and character
- UTF-8 or CP437
- Up to 19200 baud through a 6551 cartridge at `$DE00` or `$DF00` (SwiftLink, Turbo232 and the like)
- Scrollback: 96 lines, or with a REU 512 lines for each 64KB after the first
- Files from the web to disk, with an ESP-HushWiFi modem

## Use

`./build.sh` makes `chimera-vt.prg` (needs cc65). Load it and RUN. With no modem found, what you type goes to the screen.

For the other end set `TERM=vt100`, or `xterm-256color` for colour, and 80 x 24. To try it with a shell on this computer:

    python3 serve.py --term xterm-256color
    x64sc -acia1 -acia1base 0xDE00 -acia1mode 1 -acia1irq 0 -myaciadev 0 \
          -rsdev1 127.0.0.1:6400 -rsdev1baud 19200 -autostart chimera-vt.prg

`serve.py` has no password or encryption: read the top of it before using `--listen`.

| Key | Sends |
|---|---|
| ← | ESC |
| RUN/STOP, with SHIFT | TAB, back tab |
| CTRL + letter, CTRL + SPACE | control characters |
| DEL, with SHIFT | delete (or backspace: the menu), forward delete |
| HOME, CLR | home, end |
| F1 - F8 | F1 - F8 (F1 - F4 are the VT100's PF1 - PF4) |
| C= + cursor right, down | page up, page down |
| £, SHIFT + £ | `\`, `\|` |
| SHIFT + `:` `;` `-` `@` | `[` `]` `_` `` ` `` |
| ↑, SHIFT + ↑ | `^`, `~` |
| C= + `:` `;` | `{` `}` |

| Key | Does |
|---|---|
| C= + F1, F3 | scrollback, half a screen back or forward; any other key returns |
| C= + F5 | menu: baud rate, character set, DEL, local echo, flow control, 40 or 80 columns, a web file to disk, test page, quit |
| CTRL + ←, then X | 40 columns or 80, as in Chimera-C's editor and on the Chimera-64 |
| CTRL + ←, then T | on a Chimera-64: back to the program it was opened from (below) |
| C= + F7 | clears the screen |

### 40 and 80 columns

Press CTRL and ← together, let go, then press X. With any other key after it, CTRL + ← is the ESC it looks like. The
left 40 columns of the text stay, and the scrollback has the lines of both widths. Tell the other end as well:
`stty cols 40` (or `cols 80`), or `resize` where there is one.

On a Chimera-64 with its 80 columns on, Chimera-VT finds and uses those, and the 320 pixel ones are only for a C64
without them. It is the same key and the same menu. Chimera-VT turns the board's text colours and colour cells on
while it runs (VDC R39 bits 2 and 3) and puts your settings back when it quits.

### Opened from BASIC, on a Chimera-64

With the Chimera-64's 80 columns on, press CTRL and ← together, then T, at the BASIC prompt or in a program that prints
through the KERNAL, such as Chimera-C's editor. Chimera-VT opens in its place, with nothing to load: the board has it. The
same keys go back to the program, which carries on where it was, and again to the terminal, with its screen and scrollback
as you left them. The modem is asked to wait meanwhile (Flow control, below), so an SSH session stays open; a modem that
does not listen loses what comes in. Q in the menu ends Chimera-VT and goes back too.

The REU stays the program's: the scrollback is then the 80 lines without one.

### A web file to disk

With an [ESP-HushWiFi](https://github.com/benb123/ESP-HushWifi) modem that is on your WiFi: C= + F5, then G. Type the
address with its `https://` or `http://` (up to 200 characters), the file's name on the disk and the drive's number, 8 to 30.
RETURN goes to the next one, ← leaves, CLR empties the line. Hang up first if you are connected to something.

- The name offered is the end of the address. It becomes a PRG file; for another kind end the name with `,S` or `,U`.
- The file comes in 3KB at a time: the modem pauses while the drive writes. On a plain C64 a simple text screen shows
  meanwhile, as the 80 columns and the drive can't share the processor. Your screen and scrollback come back afterwards.
- RUN/STOP cancels: hold it down for a second or two, as a tap is missed while the drive opens the file. If it is cancelled, cut off or the disk is full, the part that was written is deleted.
- A file that is there already is not replaced: the drive says `FILE EXISTS`.
- Some servers don't say how long a file is. Then nothing can tell whether all of it came, except that the modem says so.
- The bytes are written as they come: a text file stays ASCII.

### Flow control

With 3KB of its 4KB buffer full, the terminal asks the modem to pause, and to go on once less than 1KB waits. So it
also does while you look at the scrollback or the menu. Set the same way of asking at both ends (F in the menu):

- **RTS**, at the start: for a modem with hardware flow control on, and its RTS line connected.
- **XON/XOFF**: Control-S and Control-Q, for a modem without that line, such as an ESP-01. ESP-HushWiFi needs
  `AT$FLOW=1`. The modem then keeps every Control-S and Control-Q you type for itself, and a modem without the setting
  sends them on to the other end.

## How the screen works

Text mode, two characters to a cell, and every cell with its own character. `$D018` is written once per text row and
picks both the screen matrix and the character set. Six matrices and five sets fill one 16KB VIC bank and make 30 "slots",
any of which can be shown in any row. So scrolling, a region too, reorders a table: no pixels or screen codes move.
The top of `screen.s` has the details.

In 40 columns it all stays the same: a character is both halves of a cell, and the font tables hold the left and right
halves of 8 x 8 characters. The other width's tables wait in the RAM under the I/O.

## The modules

| | |
|---|---|
| `vt100.s` | the core: bytes in, driver calls and replies out. Knows nothing of the hardware |
| `screen.s` | the screen driver for a standard C64 |
| `vdc.s` | the driver for the Chimera-64's own 80 columns (a C128's VDC): the same records and slots, drawn by the board |
| `irq.s` | the raster interrupt: `$D018`, and receiving |
| `reu.s`, `history.s` | the optional REU, the scrollback |
| `serial.s`, `keyboard.s`, `ui.s`, `main.s` | the modem, the keys, the status line and menu, the start and main loop |
| `download.s` | a web file to disk, with ESP-HushWiFi's `AT$GET` and the KERNAL's serial bus routines |
| `chimera-vt.inc` | **the interfaces between them**, and the constants |
| `gentables.py` | makes the fonts and the Unicode tables |

For another display replace `screen.s`: `chimera-vt.inc` lists the `scr_` calls, what they
take, and what they may change. `ui.s` and `history.s` draw through `screen.s`'s slots, so they need their own versions or
the same few calls (listed there too).

## Tests

`./alltests.sh` runs `test.py` in VICE without a REU, with one, and with one on NTSC, and
`vdc.s` on VICE's C128, all at the same time (~30 seconds). It sends sequences
over the emulated serial port and checks the screen's text, colours and every pixel.

`./dltests.sh` tests the downloads the same way (~75 seconds): `dltest.py` plays the modem, and compares the files on a
1541's disk image. Also cut off, cancelled, disk full, file exists, no drive, a different modem, a connection open.

## Limits

- A cell, two characters, has one colour, and the background is black. A character on a coloured background is shown
  reversed, in the background's colour; its neighbour in the cell may change colour with it.
- Blinking text is shown bright. No VT52 mode, no 132 columns, no double size lines.
- At a continuous 19200, plain text keeps up. Text that changes colour every word falls behind, and the terminal then
  asks for a pause: see Flow control.
- No user port RS-232.
