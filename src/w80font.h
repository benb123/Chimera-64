// SPDX-License-Identifier: GPL-3.0-or-later
// The 80 columns' characters as a C128's VDC has them in its RAM, for programs to read and define:
//
//   $2000 + code * 16 + line   the upper case set        $3000 + code * 16 + line   the lower case set
//
// The board has them elsewhere (3 x 128 characters of 8 bytes, 5 bits each: SC5's order, font5x8.h) and without the rest of
// a C128's: lines 8-15 read 0, and codes 128-255 are always 0-127 reversed. Writes to those do nothing, so a C128 program's
// whole set can be written. A byte's leftmost 5 pixels (bits 7-3) are the character's, as on a VDC with characters that narrow; R22
// says so ($45: 5 wide, 5 shown; a C128's is $78).
//
// The lower case set is two here: with R39 bit 0 (ASCII) a few codes are { | } ~ \ ^ _ . A write to a code that is the
// same in both goes to both, else to the one showing; a read is from the one showing. So what a program reads, defines
// and writes back is as it was.
#pragma once
#include <stdint.h>
#include "font5x8.h"

#define W80_CHARS 0x2000u                     // in the VDC's 16KB: this bit set
#define W80_R22 0x45u

struct W80Same { uint32_t bits[4]; };         // the codes that are the same in the two lower case sets
static constexpr W80Same w80SameCodes() {
  W80Same s = {};
  for (unsigned c = 0; c < 128; c++) {
    bool same = true;
    for (unsigned l = 0; l < 8; l++) if (SC5[1][c][l] != SC5[2][c][l]) same = false;
    if (same) s.bits[c >> 5] |= 1u << (c & 31u);
  }
  return s;
}

static inline uint8_t w80CharRead(const uint8_t* font, unsigned a, bool ascii) {
  const unsigned code = (a >> 4) & 0xFFu, line = a & 15u, set = !(a & 0x1000u) ? 0u : ascii ? 2u : 1u;
  if (line >= 8u) return 0;
  const uint8_t v = (uint8_t)(font[(set * 128u + (code & 0x7Fu)) * 8u + line] << 3);
  return code & 0x80u ? (uint8_t)~v : v;
}

static inline void w80CharWrite(uint8_t* font, const W80Same& same, unsigned a, bool ascii, uint8_t v) {
  const unsigned code = (a >> 4) & 0xFFu, line = a & 15u;
  if (line >= 8u || code >= 128u) return;
  uint8_t* const at = font + code * 8u + line;
  v >>= 3;
  if (!(a & 0x1000u)) { at[0] = v; return; }
  const bool both = (same.bits[code >> 5] >> (code & 31u)) & 1u;
  if (both || !ascii) at[1024] = v;
  if (both || ascii) at[2048] = v;
}
