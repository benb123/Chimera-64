// SPDX-License-Identifier: GPL-3.0-or-later
// What an EasyFlash cartridge has at $DF00: its own 256 bytes of RAM, or the REU (Chimera-C uses one there, and not the
// RAM). Chosen for each cartridge in the options menu (F1) or with the console's !df00.
//
// What it starts with is in the ROM library (ROM_FLAG_DF00_REU: roms.toml's df00 = "reu", rom-library.py): the RAM if
// nothing is said. A choice on the board that isn't that is kept in the settings' flash page, behind ChimeraSettings: two
// maps, a bit a library slot, 0 = chosen here: first the REU, then the RAM. A page saved before these (0xFF there), or with
// the first map only, means what it did. By slot, not CRC: a cartridge built again keeps its choice.
#pragma once
#include <stdint.h>
#include <string.h>
#include "../romConfig.h"

enum { DF00_PAGE_OFFSET = 128, DF00_MAP = 32, DF00_BYTES = 2 * DF00_MAP };
static_assert(ROMLIB_SLOTS <= DF00_MAP * 8, "a bit a slot");

// LIBREU: what the library says for it (romDf00Reu()).
static inline bool df00BitIsReu(const uint8_t* bits, uint8_t slot, bool libReu) {
  const uint8_t b = (uint8_t)(1u << (slot & 7));
  return !(bits[slot >> 3] & b) || (libReu && (bits[DF00_MAP + (slot >> 3)] & b));
}
static inline void df00SetBit(uint8_t* bits, uint8_t slot, bool reu, bool libReu) {
  const uint8_t b = (uint8_t)(1u << (slot & 7));
  bits[slot >> 3] |= b;
  bits[DF00_MAP + (slot >> 3)] |= b;           // as the library says, also when that changes...
  if (reu != libReu) bits[(reu ? 0 : DF00_MAP) + (slot >> 3)] &= (uint8_t)~b;   // ...or not
}

// The menu's copy, for this boot whether it's saved or not. In cartSram, where EasyFlash's RAM will be (efAttach() reads
// it first, then clears it): .bss is full. The CRC, as a running program can write there.
struct Df00Work { uint32_t magic; uint8_t bits[DF00_BYTES]; uint32_t crc; };
#define DF00_MAGIC 0x30304644u   // "DF00"
static inline bool df00WorkOK(const Df00Work* w) { return w->magic == DF00_MAGIC && w->crc == romCrc32(w->bits, DF00_BYTES); }
static inline void df00WorkSeal(Df00Work* w) { w->magic = DF00_MAGIC; w->crc = romCrc32(w->bits, DF00_BYTES); }

// The console's choice, in settings.cart until it's saved: reserved[0] = 1 RAM, 2 REU; reserved[1] the slot it is for.
static inline void df00TakeRef(RomRef* r, uint8_t* bits, bool libReu) {
  if (r->reserved[0] && r->slot != ROMCFG_NO_SLOT && r->reserved[1] == r->slot)
    df00SetBit(bits, r->slot, r->reserved[0] == 2, libReu);
  r->reserved[0] = r->reserved[1] = 0;
}

// optionsMenu.cpp (flash, in front of nothing whose place matters)
__attribute__((long_call)) bool df00IsReu(uint8_t slot);         // as chosen, for this boot
__attribute__((long_call)) void settingsPage(uint8_t* page);     // settings.cpp: the whole page to save (256 bytes)
