// SPDX-License-Identifier: GPL-3.0-or-later
// What an EasyFlash cartridge has at $DF00 (cart/df00.h): the library's and the board's choice as saved, the menu's copy, the console's choice.
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
uint32_t romCrc32(const uint8_t* p, uint32_t len);
#include "../cart/df00.h"
#include "../settings.h"
uint32_t romCrc32(const uint8_t* p, uint32_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  while (len--) { crc ^= *p++; for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u))); }
  return ~crc;
}
static int checks, failed;
static void check(bool ok, const char* what) { checks++; if (!ok) { failed++; printf("FAIL %s\n", what); } }
int main() {
  static_assert(sizeof(ChimeraSettings) <= DF00_PAGE_OFFSET, "behind the settings");
  uint8_t bits[DF00_BYTES];
  // As a page saved with one map had it: the REU where its bit is 0, whatever the library says; else what that says.
  memset(bits, 0xFF, sizeof bits);
  for (int s = 0; s < ROMLIB_SLOTS; s++) check(!df00BitIsReu(bits, (uint8_t)s, false), "a page saved before this: the RAM");
  for (int s = 0; s < ROMLIB_SLOTS; s++) check(df00BitIsReu(bits, (uint8_t)s, true), "nothing chosen: the library's");
  bits[0] = 0xFE;
  check(df00BitIsReu(bits, 0, false) && df00BitIsReu(bits, 0, true) && !df00BitIsReu(bits, 1, false), "one map: the REU");
  // Random choices, and the library built again with others: one like the library's follows it, another one stays.
  memset(bits, 0xFF, sizeof bits);
  bool lib[256] = {};
  uint8_t own[256] = {};                       // 0 as the library, 1 the RAM, 2 the REU
  srand(1);
  for (int i = 0; i < 8000; i++) {
    const int s = rand() % ROMLIB_SLOTS, r = rand() & 1;
    if (rand() % 3) { df00SetBit(bits, (uint8_t)s, r, lib[s]); own[s] = (uint8_t)(r == lib[s] ? 0 : 1 + r); }
    else lib[s] = r;
    bool same = true;
    for (int k = 0; k < ROMLIB_SLOTS; k++) same &= df00BitIsReu(bits, (uint8_t)k, lib[k]) == (own[k] ? own[k] == 2 : lib[k]);
    check(same, "one slot changed, no other");
  }
  Df00Work w; memset(&w, 0, sizeof w);
  check(!df00WorkOK(&w), "cleared: not the menu's copy");
  memcpy(w.bits, bits, sizeof bits); df00WorkSeal(&w);
  check(df00WorkOK(&w), "sealed");
  for (size_t i = 0; i < sizeof w; i++) { ((uint8_t*)&w)[i] ^= 1; check(!df00WorkOK(&w), "a byte written by a program"); ((uint8_t*)&w)[i] ^= 1; }
  RomRef r = { 5, { 2, 5, 0 }, 1 };
  df00SetBit(bits, 5, false, false);
  df00TakeRef(&r, bits, false);
  check(df00BitIsReu(bits, 5, false) && !r.reserved[0] && !r.reserved[1], "!df00 reu");
  r.reserved[0] = 1; r.reserved[1] = 5; df00TakeRef(&r, bits, false);
  check(!df00BitIsReu(bits, 5, false), "!df00 ram");
  r.reserved[0] = 2; r.reserved[1] = 5; r.slot = 6; df00SetBit(bits, 6, false, false); df00TakeRef(&r, bits, false);
  check(!df00BitIsReu(bits, 5, false) && !df00BitIsReu(bits, 6, false), "!df00 then another !cart: neither changes");
  r.slot = ROMCFG_NO_SLOT; r.reserved[0] = 2; r.reserved[1] = ROMCFG_NO_SLOT; uint8_t was[DF00_BYTES]; memcpy(was, bits, sizeof bits);
  df00TakeRef(&r, bits, false); check(!memcmp(was, bits, sizeof bits), "no cartridge");
  RomRef q = { 7, { 1, 7, 0 }, 1 };
  df00TakeRef(&q, bits, true); check(!df00BitIsReu(bits, 7, true), "!df00 ram over the library's REU");
  printf("compared %d: %d failed\n", checks, failed);
  return failed != 0;
}
