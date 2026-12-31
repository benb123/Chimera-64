// SPDX-License-Identifier: GPL-3.0-or-later
// The 80 columns' characters as the VDC's $2000-$3FFF (w80font.h), against a plain model of what a program should see.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../w80font.h"

static constexpr W80Same SAME = w80SameCodes();
static uint8_t font[3 * 1024 + 64], *const F = font + 32;   // (guards on both sides)
static int bad;
#define CHECK(c, ...) do { if (!(c)) { if (bad++ < 10) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static void load() { memset(font, 0xA5, sizeof font); memcpy(F, SC5, 3072); }

int main() {
  load();
  int same = 0;
  for (unsigned c = 0; c < 128; c++) {
    const bool is = !memcmp(SC5[1][c], SC5[2][c], 8);
    same += is;
    CHECK(is == (bool)((SAME.bits[c >> 5] >> (c & 31)) & 1), "same %u", c);
  }
  CHECK(same > 100 && same < 128, "%d codes the same", same);
  // What the board starts with
  for (unsigned a = 0x2000; a < 0x4000; a++) for (int ascii = 0; ascii < 2; ascii++) {
    const unsigned set = a < 0x3000 ? 0 : 1 + ascii, code = (a >> 4) & 255, line = a & 15;
    uint8_t want = line > 7 ? 0 : (uint8_t)(SC5[set][code & 127][line] << 3);
    if (code > 127 && line < 8) want = (uint8_t)~want;
    CHECK(w80CharRead(F, a, ascii) == want, "read %04X", a);
  }
  // All of it read and written back, with either setting: nothing changes, whatever else is defined
  for (int ascii = 0; ascii < 2; ascii++) {
    for (unsigned a = 0x2000; a < 0x4000; a++) w80CharWrite(F, SAME, a, ascii, w80CharRead(F, a, ascii));
    CHECK(!memcmp(F, SC5, 3072), "read and written back, ascii %d", ascii);
  }
  // A program's: read, define, use, put back
  srand(1);
  for (long k = 0; k < 200000; k++) {
    const unsigned set = rand() & 1, code = rand() & 255, a = 0x2000 + set * 0x1000 + code * 16; const bool ascii = rand() & 1;
    uint8_t was[16], put[16];
    for (unsigned l = 0; l < 16; l++) { was[l] = w80CharRead(F, a + l, ascii); put[l] = (uint8_t)rand(); w80CharWrite(F, SAME, a + l, ascii, put[l]); }
    for (unsigned l = 0; l < 16; l++) {
      const uint8_t got = w80CharRead(F, a + l, ascii);
      CHECK(got == (code > 127 ? was[l] : l > 7 ? 0 : put[l] & 0xF8), "%04X line %u: %02X", a, l, got);
      if (code < 128 && l < 8) CHECK(w80CharRead(F, a + l + 0x800, ascii) == (uint8_t)~got, "%04X reversed", a);
      if (code < 128 && set && l < 8 && ((SAME.bits[code >> 5] >> (code & 31)) & 1)) CHECK(w80CharRead(F, a + l, !ascii) == got, "%04X the other set", a);
    }
    for (unsigned l = 0; l < 16; l++) w80CharWrite(F, SAME, a + l, ascii, was[l]);
    if (memcmp(F, SC5, 3072)) { CHECK(false, "%04X not as it was", a); load(); }
  }
  for (int i = 0; i < 32; i++) CHECK(font[i] == 0xA5 && font[3 * 1024 + 32 + i] == 0xA5, "outside the font");
  printf(bad ? "FAILED: %d\n" : "OK: %d codes shared by the two lower case sets\n", bad ? bad : same);
  return bad != 0;
}
