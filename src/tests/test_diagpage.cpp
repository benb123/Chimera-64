// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's scrolling page (diagPage.h) against a simulated VIC-II: at every position each line of the screen
// must show the line of the document (or of the fixed lines) that belongs there, whatever the interrupt's delay; and it
// must move and wait as it should. (run_host_tests.sh)
#include <stdio.h>
#include <stdlib.h>
#include <initializer_list>
#include "../diagPage.h"

static DiagPage P;
static uint8_t table[4096];
static int bad = 0, checked = 0;
static void fail(const char* what, int a, int b, int c) { if (bad++ < 12) printf("%s: %d %d %d\n", what, a, b, c); }

// One frame: LATE us of delay on every event. What each line shows: the row's first two characters and its line (0-7).
struct Shown { int a, b, rc; int colour, left; };        // the border's colour right and left of it
static Shown seen[312];
static int leftNow;
static uint8_t d011;
static void frame(int late, bool pal, uint8_t& colourNow) {
  const int lines = pal ? 312 : 263, cycles = pal ? 63 : 65;
  const double us = pal ? 1.01498 : 0.97778;
  const int sync = P.syncLine();
  int vcbase = 0, rc = 7; bool display = false;
  uint8_t row[40] = { 0 };
  for (int line = 0; line < lines; line++) {
    if (line == 48) { vcbase = 0; }
    bool dma = false;
    for (int cy = 1; cy <= cycles; cy++) {
      // the interrupt (its writes wait while the VIC-II has the bus)
      while (P.at < P.count && P.now().kind != DiagPage::SYNC) {
        const DiagPage::Event e = P.now();
        const double t = ((line - sync) * cycles + (cy - 12)) * us, want = (e.line - sync) * cycles * us + e.us + (e.kind == DiagPage::COLOUR ? late / 4 : late);
        if (t < want || line < sync || (dma && cy >= 12 && cy < 55 && e.kind != DiagPage::SPLIT_TEXT)) break;
        if (e.kind == DiagPage::COLOUR) colourNow = e.colour;
        if (e.kind == DiagPage::SPLIT_REGS) { d011 = DiagPage::D011 | 7; }
        if (e.kind == DiagPage::SPLIT_TEXT) memcpy(table + 22 * 40, P.fixed[0], 40);
        if (e.kind == DiagPage::NEXT) { P.move(); P.show(table); P.plan(); d011 = P.d011(); P.at = 200; }
        else P.at++;
      }
      const bool badline = line >= 48 && line <= 247 && (line & 7) == (d011 & 7);
      if (cy == 14 && badline) rc = 0;
      if (badline && cy >= 12 && cy <= 54) { if (!dma && cy > 14) fail("badline starts late", line, cy, P.pos); dma = display = true; }
      if (dma && cy >= 15 && cy <= 54) row[cy - 15] = table[(vcbase + cy - 15) & 1023];
      if (cy == 58) { if (rc == 7) { vcbase += display ? 40 : 0; if (!badline) display = false; } if (display) rc = (rc + 1) & 7; }
      if (cy == 3 && line == 55 && P.firstColour() != DiagPage::PAPER && sync == 55) colourNow = P.firstColour();
      if (cy == 10) leftNow = colourNow;
      if (cy == 60 && colourNow != leftNow) fail("the border changes in sight (position, line)", P.pos, line, 0);
      if (cy == 57) seen[line] = display ? Shown{ row[0], row[39], rc, colourNow, leftNow } : Shown{ -1, -1, -1, colourNow, leftNow };
    }
  }
  P.at = 0;
}

int main() {
  for (int pal = 0; pal < 2; pal++) for (int late = 0; late <= 12; late += 4) {
    P.init(176);
    for (int r = 0; r < DiagPage::ROWS; r++) { P.doc[r * 40] = (uint8_t)(r + 1); P.doc[r * 40 + 39] = (uint8_t)(r + 101); P.colours[r] = (uint8_t)(r / 3 & 1 ? 5 : 2); }
    for (int f = 0; f < 2; f++) { P.fixed[f][0] = (uint8_t)(200 + f); P.fixed[f][39] = (uint8_t)(210 + f); }
    P.follow = -1; P.holdFrames = pal ? 150 : 180; P.stay = P.holdFrames;
    P.show(table); P.plan(); d011 = P.d011();
    uint8_t colour = DiagPage::PAPER;
    int waited = 0, top = 0, bottom = 0, lastPos = 0;
    for (int n = 0; n < 1100; n++) {
      if (n == 200) P.paused = true;
      if (n == 250) P.paused = false;
      const int pos = P.pos;
      frame(late, pal, colour);
      for (int line : { 53, 54, 231, 232 }) if (seen[line].colour != DiagPage::PAPER) fail("a colour above or below (position, line)", pos, line, 0);
      for (int line = 55; line <= 246; line++) {
        const Shown& s = seen[line];
        int a, b, rc, c = DiagPage::PAPER;
        if (line <= 230) { const int y = line - 55 + pos; a = y / 8 + 1; b = y / 8 + 101; rc = y & 7; c = y / 8 / 3 & 1 ? 5 : 2; }
        else { const int f = (line - 231) / 8; a = 200 + f; b = 210 + f; rc = (line - 231) & 7; }
        checked++;
        if (s.a != a || s.b != b || s.rc != rc) { fail("wrong line (position, line, shows)", pos, line, s.a * 10 + s.rc); }
        if (s.colour != c || s.left != c) fail("wrong border (position, line, colour)", pos, line, s.colour);
      }
      if (abs(P.pos - pos) > 1) fail("jumped", pos, P.pos, n);
      if (n >= 200 && n < 250 && P.pos != pos) fail("moved while paused", pos, n, 0);
      if (pos == lastPos) waited++; else { if (lastPos == 0 && n > 10) top = waited; if (lastPos == 176) bottom = waited; waited = 0; }
      lastPos = pos;
    }
    if (bottom < P.holdFrames || bottom > P.holdFrames + 2 || top < P.holdFrames || top > P.holdFrames + 2) fail("waits at the ends (frames)", top, bottom, P.holdFrames);
    // following, stopping at a whole row, jumping
    P.follow = 176; P.pos = 3; for (int i = 0; i < 100; i++) P.move(); if (P.pos != 176) fail("follow", P.pos, 0, 0);
    P.follow = 0; for (int i = 0; i < 11; i++) P.move();
    P.settle = true; for (int i = 0; i < 8; i++) P.move(); if (!P.still || P.pos & 7) fail("settle", P.pos, 0, 0);
    P.jump = 352; P.follow = 352; P.settle = false; P.move(); if (P.pos != 352) fail("jump", P.pos, 0, 0);
  }
  printf("compared %d simulated screen lines, %d failed\n", checked, bad);
  return bad != 0;
}
