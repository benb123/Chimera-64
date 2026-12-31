// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef RESOURCES_H_
#define RESOURCES_H_

#include <stdio.h>
#include "pico/stdlib.h"

extern const uint8_t PLA[32];
extern uint8_t pla;

// Derived _EXROM and _GAME bits from inspecting memory in detectCartsExRomAndGameModes().

// Offsets into the PLA lookup table in resources.cpp
const uint8_t MODE_NORMAL  = 24;
const uint8_t MODE_UMAX    = 16;
const uint8_t MODE_8KCART  = 8;
const uint8_t MODE_16KCART = 0;

// The bitmasks in the PLA lookup table.
const uint8_t MAP_LORAM        = 0;   // RAM from $1000-$7FFF (not present for Ultimax mode). Dummy for clarity.
const uint8_t MAP_RAM          = 1;   // Has RAM from $8000 up (not present for Ultimax mode).
const uint8_t MAP_BASIC        = 2;
const uint8_t MAP_KERNEL       = 4;
const uint8_t MAP_IO           = 8;
const uint8_t MAP_CARTLO       = 16;
const uint8_t MAP_CARTHI       = 32;
const uint8_t MAP_CARTHI_UMAX  = 64;
const uint8_t MAP_CHARROM      = 128;
const uint8_t MAP_IORAM        = 0;   // RAM at $D000-$DFFF i.e. not MAP_CHARROM or MAP_IO

#define CACHE_CARTS true

// Note that we can't access the 64's 6510 port lines so we map externally i.e. the ROMs are 
// present in the Pico's RAM instead.
#define virtualPort ram

extern uint8_t extraRam[512];   // 0xD200-0xD3FF
extern uint8_t colourRAM[1024]; // 0xD800-0xDBFF
extern uint8_t ram[64 * 1024];

#endif