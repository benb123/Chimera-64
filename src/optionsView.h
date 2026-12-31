// SPDX-License-Identifier: GPL-3.0-or-later
// The options menu's screen (optionsPage.cpp): a page taller than the screen, scrolled a pixel at a time above two lines
// of key help that stay. While a section opens or closes, the rows below it are a few pixels lower than the rows above:
// a gap of up to 6 pixels, wherever it is. Free of any hardware: tests/test_optionsview.cpp runs it against a simulated VIC-II.
//
// 24 rows (RSEL 0): lines 55-246. The page is lines 55-222, a blank row 223-230, the key help 231-246. Two events a frame:
// - The gap: rows wait for a line whose low bits are YSCROLL. In the line before the first row below the gap $D011 gets a
//   later YSCROLL: that row and all below it start that much later, and until then the VIC-II shows its idle pattern (black).
// - The split, in line 222: YSCROLL 7 makes line 223 a badline whatever was on show, and $D018 the second screen: blank
//   where the page's last row was cut (its colours are the page's: nothing to see), then the key help. The second screen
//   has its own sprite pointers, to an empty sprite: no sprite reaches the key help.
//
// TALL (PAL): the page has all 24 rows, lines 55-246, and the key help is sprites in the lower border, opened. The split, in
// line 246, is the same (line 247 is the last that can be a badline), with RSEL 1: no border at 247. In line 248 RSEL is 0
// again: none at 251 either. Nothing closes the border then until the next frame's 247, so the page's first row, cut at the
// top, would show in lines 48-54: until the end of line 54 $D011 has a mode that is all black.
#pragma once
#include <stdint.h>

struct OptionsView {
  enum { TOP = 55, BOTTOM = 247, HELP = 251, ICONS = 30, D011 = 0x10, RSEL = 8, NO_PICTURE = 0x60 };
  bool tall = false;
  int shown() const { return tall ? 24 : 21; }     // rows of the page
  int height() const { return shown() * 8; }
  int split() const { return TOP + height() - 1; }
  int pos = 0;                       // the page's line at the top of the screen
  int gapRow = -1, gap = 0;          // the page's first row below the gap; its lines (0-6: with 7 the event would start the row itself)

  int fine() const { return pos & 7; }
  int top() const { return pos >> 3; }
  uint8_t d011() const { return (uint8_t)(D011 | (7 - fine())); }
  uint8_t d011Below() const { return (uint8_t)(D011 | ((7 - fine() + gap) & 7)); }
  uint8_t d011Split() const { return (uint8_t)(D011 | 7 | (tall ? RSEL : 0)); }
  static uint8_t d011Open() { return D011 | 7; }                               // (TALL, line 248)
  // The line the first row below the gap would start at without it; 0 when the gap isn't on the screen (or there is no row
  // above it there: the header of what opens is kept in view).
  int gapStart() const {
    const int k = gapRow - top(), line = TOP + 8 * k - fine();
    return gap && gapRow >= 0 && k >= 1 && line <= split() ? line : 0;
  }
  int gapEvent() const { const int l = gapStart(); return l ? l - 1 : 0; }     // $D011 changes in this line (0: it doesn't)
  // The screen row the VIC-II is at in line 223: the blank one; the key help is the next two.
  int blankRow() const {
    const int l = gapStart();
    if (!l) return shown();
    const int k = gapRow - top(), left = split() + 1 - (l + gap);
    return left <= 0 ? k : k + left / 8;
  }
  // Where the page's line Y is on the screen's lines (for the sprites).
  int lineOf(int y) const { return TOP + y - pos + (gapStart() && y >= gapRow * 8 ? gap : 0); }
};
