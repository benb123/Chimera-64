// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's (diag.cpp) little program for the real 6510: the only way to the C64's character ROM and the RAM
// under the ROMs, as only the 6510's own port ($01) puts them in the map.
#pragma once
#include <stdint.h>

struct Diag6510 {
  uint8_t code[16];            // served at $FF00
  uint32_t cycles;             // PHI2 cycles since /RESET was let go
  uint32_t vectors, program, loops;   // its reads of the reset vector, of the program, of the loop at its end
  uint16_t last;               // the last address it read
  uint8_t result;              // DIAG6510_...
};
enum { DIAG6510_OK, DIAG6510_NO_CLOCK, DIAG6510_LOST };

// Called with the C64 held in reset, the bus owned and nothing queued, the VIC-II blanked (no badlines) and its feed
// stopped (vicFeedDiagStop()). The 6510 runs from reset: it sets $00 = $2F, $01 = PORT and loops; there it is halted
// (/DMA) and the bus is ours again, the map as PORT says. Any failure: the 6510 is in reset again, the bus ours.
// SCRATCH: 1KB of SRAM for the code that answers the 6510. It works with no RAM and no ROM in the C64.
void diagRun6510(uint8_t port, Diag6510& r, uint8_t* scratch);
