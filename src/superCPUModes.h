// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SUPERCPU_MODES_H_
#define SUPERCPU_MODES_H_

// SuperCPU optimisation (mirror) modes: which C64 RAM is written through for the VIC-II (superCPU.hpp).
typedef enum {
  MIRROR_NOTHING               = 0,  // Only suitable if say there is an 80 column VDC i.e. no screen RAM.
  MIRROR_1ST_TWO_PAGES         = 1,  // Zero page and stack pages i.e. most frequent accesses.
  MIRROR_BASIC_SCREEN_RAM      = 2,  // Mirror 0x0400-0x07FF screen RAM when running BASIC mode.
  MIRROR_VIC_BANK0_NO_21STP    = 4,  // Mirror 0x0000-0x3FFF
  MIRROR_VIC_BANK0             = 4 | MIRROR_1ST_TWO_PAGES, // Mirror 0x0000-0x3FFF and 1st two pages.
  MIRROR_VIC_BANK1             = 8,  // Mirror 0x4000-0x7FFF
  MIRROR_VIC_BANK2_GEOS        = 16, // Mirror 0x8000-0xBFFF
  MIRROR_VIC_BANK3             = 32, // Mirror 0xC000-0xFFFF
  MIRROR_ALL_RAM               = 1 | 2 | 4 | 8 | 16 | 32, // All RAM is mirrored (slowest).
  MIRROR_ALL_RAM_NO_21STP      = 4 | 8 | 16 | 32          // All RAM is mirrored except the MIRROR_1ST_TWO_PAGES
} MIRROR_MODES;

extern volatile MIRROR_MODES mirrorMode;

#endif
