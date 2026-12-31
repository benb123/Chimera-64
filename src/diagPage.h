// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's page (diag.cpp): a document taller than the screen, scrolled a pixel at a time above two lines that
// stay put. Free of any hardware (as diagRam.h): tests/test_diagpage.cpp runs it against a simulated VIC-II.
//
// The board feeds the VIC-II its characters, so the characters move by copying them (in the border, once a frame) and
// only the pixels in between need $D011's YSCROLL. 24 rows (RSEL 0): lines 55-246. The two fixed lines are 231-246,
// always at YSCROLL 7: at line 230 $D011 goes back to 7. That makes line 231 a badline, and as the row it cuts short
// (row 22) had not finished, the VIC-II starts that same row again: by then its characters are the first fixed line's.
#pragma once
#include <stdint.h>
#include <string.h>

struct DiagPage {
  enum { ROWS = 66, SHOWN = 22, TOP = 55, SPLIT = 230, BOTTOM = 252, D011 = 0x10, PAPER = 0xFF };
  // The border's colour changes in the horizontal blank, from about cycle 61 to 9 of the next line: at its cycle 3.
  enum { BLANK = 55, FIRST_EARLY = 9 };    // us after a line's cycle 12; before the next one's
  enum Kind : uint8_t { COLOUR, SPLIT_REGS, SPLIT_TEXT, NEXT, SYNC };
  struct Event { uint16_t line; uint8_t us; Kind kind; uint8_t colour; };
  uint8_t doc[ROWS * 40], fixed[2][40];
  uint8_t colours[ROWS];         // the border beside each row (PAPER: none)
  int16_t pos;                   // the document's line at the top of the screen, in pixels
  volatile int16_t follow;       // >= 0: go there and stay
  volatile int16_t jump;         // >= 0: be there from the next frame
  volatile bool settle, still;   // stop at a whole row; it has
  volatile bool paused;
  int16_t last;                  // left alone it goes to and fro between 0 and here
  int8_t dir;
  uint16_t stay, holdFrames;     // frames left to wait at an end; how many that is
  Event ev[SHOWN + 8];
  uint8_t count, at;

  static int text(int c, bool reverse) { return c | (reverse ? 0x80 : 0); }
  void init(int lastPos) {
    memset(doc, 0x20, sizeof doc); memset(fixed, 0x20, sizeof fixed); memset(colours, PAPER, sizeof colours);
    pos = 0; follow = 0; jump = -1; settle = still = paused = false; last = (int16_t)lastPos; dir = 1;
    holdFrames = 150; stay = holdFrames; count = at = 0;
  }
  int fine() const { return pos & 7; }
  uint8_t d011() const { return (uint8_t)(D011 | (7 - fine())); }
  int syncLine() const { return 48 + 7 - fine(); }        // the first badline: BA falls in its cycle 12

  // One frame's movement.
  void move() {
    if (jump >= 0) { pos = jump; jump = -1; stay = holdFrames; }
    if (settle) {
      if (fine()) pos = (int16_t)(pos + (dir > 0 ? 1 : -1));
      still = !fine();
      return;
    }
    still = false;
    if (follow >= 0) {
      const int d = follow - pos, step = d > 2 ? 2 : d < -2 ? -2 : d;
      if (step) dir = step > 0 ? 1 : -1;
      pos = (int16_t)(pos + step);
      stay = holdFrames;
      return;
    }
    if (paused) return;
    if (pos >= last) dir = -1; else if (pos <= 0) dir = 1;
    if (stay) { stay--; return; }
    pos = (int16_t)(pos + dir);
    if (pos <= 0 || pos >= last) stay = holdFrames;
  }
  // The VIC-II's 1000 characters for POS.
  void show(uint8_t* table) const {
    const int top = pos >> 3;
    memcpy(table, doc + top * 40, SHOWN * 40);
    if (!fine()) memcpy(table + SHOWN * 40, fixed[0], 40);
    else if (top + SHOWN < ROWS) memcpy(table + SHOWN * 40, doc + (top + SHOWN) * 40, 40);
    else memset(table + SHOWN * 40, 0x20, 40);
    memcpy(table + (SHOWN + 1) * 40, fixed[1], 40);
    memset(table + (SHOWN + 2) * 40, 0x20, 40);
  }
  // At a whole row the first row's line is the one the frame's sync waits for: its colour has to go out just before.
  uint8_t firstColour() const { return fine() ? (uint8_t)PAPER : colours[pos >> 3]; }
  void add(int line, int us, Kind k, uint8_t colour = 0) { ev[count++] = { (uint16_t)line, (uint8_t)us, k, colour }; }
  // The coming frame's events, by line; US from that line's cycle 12.
  void plan() {
    count = at = 0;
    uint8_t c = PAPER;
    for (int k = 0; k <= SHOWN; k++) {
      const int row = (pos >> 3) + k, line = TOP + 8 * k - fine();
      if (line > SPLIT) break;
      const uint8_t want = row < ROWS ? colours[row] : (uint8_t)PAPER;
      if (want == c) continue;
      if (k || fine()) add((line < TOP ? TOP : line) - 1, BLANK, COLOUR, want);       // (else: firstColour())
      c = want;
    }
    add(SPLIT, 10, SPLIT_REGS);
    if (fine()) add(SPLIT, 44, SPLIT_TEXT);                        // (after line 230's own fetches, if it is a badline)
    if (c != PAPER) add(SPLIT, BLANK, COLOUR, PAPER);
    add(BOTTOM, 10, NEXT);
    add(0, 0, SYNC);                                               // (NEXT may have moved syncLine())
  }
  const Event& now() const { return ev[at]; }
};
