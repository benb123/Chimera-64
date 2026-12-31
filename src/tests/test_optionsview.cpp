// SPDX-License-Identifier: GPL-3.0-or-later
// The options menu's scrolling view (optionsView.h) against a simulated VIC-II: at every position, with every gap at every
// row, each line of the screen must show the page's line that belongs there (or nothing, or the key help), however late the
// two events are within what the bus and the timer can do. (run_host_tests.sh)
#include <stdio.h>
#include "../optionsView.h"

static int bad = 0, checked = 0;
static void fail(const char* what, const OptionsView& v, int line, int got) {
  if (bad++ < 12) printf("%s: pos %d gapRow %d gap %d line %d: %d\n", what, v.pos, v.gapRow, v.gap, line, got);
}

int main() {
  OptionsView v;
  for (int tall = 0; tall < 2; tall++)
  for (int cycles = 63; cycles <= 65; cycles += 2) for (int late = 17; late <= 37; late += 4)   // the cycle the events are at
    if (v.tall = tall; true)
    for (v.pos = 0; v.pos < 24; v.pos++) for (v.gap = 0; v.gap < 7; v.gap++) for (int k = 1; k <= (v.gap ? 26 : 1); k++) {
      v.gapRow = v.gap ? v.top() + k : -1;
      const int blank = v.blankRow(), gs = v.gapStart();
      int d011 = v.d011(), second = 0, vcbase = 0, rc = 7, pend011 = -1, pend018 = -1, vmli = 0;
      bool display = false, fetched2 = false;
      for (int line = 48; line < 251; line++) {
        bool dma = false;
        for (int cy = 1; cy <= cycles; cy++) {
          const bool badline = line <= 247 && (line & 7) == (d011 & 7);
          if (cy >= 12 && cy <= 54 && badline && !dma) { if (cy > 14) fail("badline starts late", v, line, cy); dma = display = true; if (cy <= 14) vmli = 0; }
          if (cy == 14 && dma && badline) rc = 0;
          if (cy == 15 && dma) { fetched2 = second; vmli = vcbase / 40; }
          // the events: held while the VIC-II has the bus; sprites 1-7 have it from cycle 58 to 9 of the next line
          if (v.gapEvent() && line == v.gapEvent() && cy == late) pend011 = v.d011Below();
          if (line == v.split() && cy == late) { pend011 = v.d011Split(); pend018 = 1; }
          const bool held = (dma && cy >= 12 && cy < 55) || cy >= 57 || cy < 10;
          if (!held) { if (pend011 >= 0) { d011 = pend011; pend011 = -1; } else if (pend018 >= 0) { second = 1; pend018 = -1; } }
          if (cy == 56) {                                    // what this line showed
            int want, got = display ? (fetched2 ? 1000 + vmli * 8 : (v.top() + vmli) * 8) + rc : -1;
            if (tall && line >= OptionsView::BOTTOM) {               // below the page: the second screen, all blank; not past its rows
              checked++;
              if (display && (!fetched2 || vmli > 24)) fail("not blank", v, line, got);
            } else if (line >= OptionsView::TOP && line < OptionsView::BOTTOM) {
              const int y = line - OptionsView::TOP + v.pos;
              if (line > v.split()) want = 1000 + blank * 8 + (line - v.split() - 1);
              else if (gs && line >= gs) want = line < gs + v.gap ? -1 : y - v.gap;
              else want = y;
              checked++;
              if (got != want) fail("wrong line", v, line, got);
            }
          }
          if (cy == 58) { if (rc == 7) { if (display) vcbase += 40; if (!badline) display = false; } if (display) rc = (rc + 1) & 7; }
        }
      }
    }
  printf("compared %d simulated screen lines, %d failed\n", checked, bad);
  return bad != 0;
}
