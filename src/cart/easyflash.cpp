// SPDX-License-Identifier: GPL-3.0-or-later
// EasyFlash (CRT hardware type 32) in the active modes, read only: up to 64 banks of ROML + ROMH (1MB), its
// $DE00 bank and $DE02 control registers, and 256 bytes of RAM at $DF00-$DFFF (cart.cpp answers those itself), or the
// REU there (cart/df00.h).
// Runs from flash (ld/section_copy_to_ram_rodata.incl): cart.cpp's code is in the frozen SRAM layout, so it only
// hands EasyFlash on to here. Hardware: src/cart/easyflash_model.h (host tested: tools/ef_host_test.sh).
//
// The image stays in the ROM library (flash); the CPU reads cartLo/cartHi, which must be SRAM (an XIP cache miss
// is too slow for a bus cycle). So cartSram (64KB, cart.cpp's cartImage) holds the last 3 banks used, 16KB each;
// a bank not there is copied in when $DE00 selects it (a few hundred us: the CPU waits, as the CPU, it can).
// $DF00 RAM and this file's state live in cartSram too (0xC000-0xC13F: the 80 columns' are above, vicFeed.cpp's map):
// no new variables in .bss (the layout).

#include <string.h>
#include "pico/stdlib.h"
#include "util/logging.h"
#include "cart.h"
#include "cart/easyflash_model.h"
#include "cart/df00.h"
#include "settings.h"
#include "resources.h"

extern uint8_t cartSram[];
extern uint16_t cartTypeNow;                    // cart.cpp
extern uint8_t exRomAndGameUpperBits;           // resources.h: MODE_*
void cartSetLines(bool exrom, bool game);       // cart.cpp: the lines (1 = high = inactive) -> the memory map
void w80Yield();                                // vicFeed.cpp: a line job due (the 80 columns) done now

#define EF_SLOTS 3u                             // cached banks at cartSram + n * 16KB
#define EF_STATE_OFFSET 0xC100u                 // EfState (EF_RAM_OFFSET is cart.h's: the $DF00 RAM)

struct EfState {
  const uint8_t* src;                           // the library image (flash): banks * 16KB, ROML then ROMH
  uint16_t banks;
  uint8_t bank, control;                        // $DE00, $DE02
  uint8_t slotBank[EF_SLOTS];                   // the bank in each slot (0xFF: none)
  uint8_t next;                                 // the slot to fill next (round robin)
  uint32_t copies;                              // banks copied in (misses)
  uint32_t writes, applies;                     // $DE00/$DE02 writes; of them, changes applied
  // efPark(): off while Chimera-VT runs; what it was then: the cartridge (CRT_HW_*), its lines (MODE_*), cartOwnsIO2
  uint16_t parkedType;
  uint8_t parked, lines, ownsIO2;
};
static_assert(sizeof(EfState) <= 0x40, "EasyFlash's state: 0xC100-0xC13F");
static inline EfState* efState() { return (EfState*)(cartSram + EF_STATE_OFFSET); }

// Between the copy's pieces: the 80 columns' jobs. Their planned writes (6502/m65jit.cpp's w80PlanRun()) are made
// when it's called within 4 cycles of theirs, as the 1MHz core does after every bus op; pieces a few us apart (up to
// ~20) mostly stepped over that, the plan dropped (too late, 150 in 250ms: the display healed, 3 frames black and the
// copper's groups in them lost; the test cart's COPPER check). So one due within EF_PLAN_NEAR cycles is waited for.
extern uint8_t w80PlanN, w80PlanCyc, w80PlanBad;   // 6502/m65jit.cpp's
extern volatile uint32_t vicCycleWord;          // vicFeed.cpp: 63 - the cycle in the line
extern volatile bool w65Turbo;                  // emulator.cpp
#define EF_PLAN_NEAR 24u                        // cycles: more than a piece takes
static void efYield() {
  const uint32_t t0 = timer_hw->timerawl;
  do w80Yield();                                // (the copper's groups and the line's job too, while waiting)
  while (!w65Turbo && w80PlanN && !w80PlanBad && timer_hw->timerawl - t0 < 40u &&
         (w80PlanCyc + 126u - (64u - vicCycleWord)) % 63u <= EF_PLAN_NEAR);   // (over 40: passed, dropped)
}

// The library image through the flash's uncached, non-allocating alias: a copy's 16KB through the XIP cache (16KB)
// pushed out the line jobs' code (flash), and the next ones then ran ~30us slow (line 47's $D011 missed: badlines a
// whole frame; heals one after another in the test cart's SWITCH check, and its COPPER check's first frames lost).
static inline const uint8_t* efUncached(const uint8_t* p) {
  const uintptr_t a = (uintptr_t)p;
  return a >= XIP_BASE && a < XIP_BASE + 0x02000000u ? (const uint8_t*)(a - XIP_BASE + XIP_NOCACHE_NOALLOC_BASE) : p;
}

// The bank and lines as $DE00 / $DE02 say.
static void efApply() {
  // A planned write (the 80 columns at 1MHz) due within the work's few us is made first: a program switching banks
  // all the time (the test cart's COPPER check) otherwise had line 47's $D011 now and then missed (badlines a whole
  // frame: every 8th line's job late, the copper's groups too). Before the work, not after: the plan must be made
  // within 4 cycles of its cycle (w80PlanRun()), and once the work has taken the CPU past it, it's dropped. The cost:
  // a switch waits up to EF_PLAN_NEAR cycles when a plan is that near (the bank switch isn't cycle exact anyway: its
  // work is in the write's cycle). Turbo and with no 80 columns: nothing (efYield()'s conditions).
  efYield();
  EfState* const s = efState();
  s->applies++;
  uint slot = EF_SLOTS;
  for (uint i = 0; i < EF_SLOTS; i++) if (s->slotBank[i] == s->bank) { slot = i; break; }
  if (slot == EF_SLOTS) {
    slot = s->next;
    s->next = (uint8_t)((s->next + 1u) % EF_SLOTS);
    uint8_t* const dst = cartSram + slot * EF_BANK_SIZE;
    // In 64 byte pieces (a us or two from flash): with the 80 columns showing, their line jobs, planned writes
    // and the copper's groups due meanwhile are done between. (1KB pieces, up to ~100us, made the planned writes
    // and the copper's groups late: src/tests/C64/easyflash's test cart, 17 display restarts, 179 late.)
    for (uint32_t o = 0; o < EF_BANK_SIZE; o += 64u) {
      if (s->bank < s->banks) memcpy(dst + o, efUncached(s->src) + (uint32_t)s->bank * EF_BANK_SIZE + o, 64u);
      else memset(dst + o, 0xFF, 64u);         // past the image: no chip there
      efYield();
    }
    s->slotBank[slot] = s->bank;
    s->copies++;
  }
  cartLo = cartSram + slot * EF_BANK_SIZE;
  cartHi = cartLo + EF_CHIP_SIZE;
  // easyflash_model.h's ef_lines(): bit 1 asserts /EXROM; bit 2 set: bit 0 asserts /GAME, else the boot jumper does.
  const bool exromLow = s->control & 2u, gameLow = !(s->control & 4u) || (s->control & 1u);
  cartSetLines(!exromLow, !gameLow);            // (also the running CPU's map check: the banks moved)
  cartVICShadowSync();                          // Ultimax: ROMH's $F000 page where the real VIC fetches
}

bool efSupported(const RomImageHeader* h, const char** why) {
  if (h->bankStride != EF_BANK_SIZE || h->bankCount == 0 || h->bankCount > EF_BANKS ||
      h->length != (uint32_t)h->bankCount * EF_BANK_SIZE) {
    *why = "unexpected EasyFlash layout";
    return false;
  }
  return true;
}

// Power on: bank 0, $DE02 = 0 (Ultimax, the boot jumper), the RAM cleared, no banks cached.
void efAttach(const RomImageHeader* h, const uint8_t* image) {
  EfState* const s = efState();
  // The REU at $DF00 in place of the RAM, if that was chosen for this cartridge (cart/df00.h; before the RAM is cleared).
  // Not in passive mode: it takes a cartridge without $DF00 for Simons' BASIC.
  const uint32_t slot = ((uint32_t)(uintptr_t)h - XIP_BASE - ROMLIB_FLASH_OFFSET) / ROMLIB_SLOT_SIZE;
  if (settings.bootMode != BOOT_PASSIVE && slot < ROMLIB_SLOTS && df00IsReu((uint8_t)slot)) cartOwnsIO2 = false;
  memset(s, 0, sizeof *s);
  memset(cartSram + EF_RAM_OFFSET, 0, 256);
  memset(s->slotBank, 0xFF, sizeof s->slotBank);
  s->src = image;
  s->banks = h->bankCount;
  efApply();
  LOG("Cart \"%.32s\": EasyFlash, %u banks (read only)\n", h->name, s->banks);
}

// Back from efPark(): the cartridge it was. True: EasyFlash.
static bool efUnpark() {
  EfState* const s = efState();
  s->parked = 0;
  cartTypeNow = s->parkedType;
  cartOwnsIO2 = s->ownsIO2;
  return s->parkedType == CRT_HW_EASYFLASH;
}

// The C64's RESET: bank 0, Ultimax; the RAM and the cached banks kept. (Simons' BASIC, when it's parked: 16K.)
void efReset() {
  EfState* const s = efState();
  if (s->parked && !efUnpark()) { cartSetLines(false, false); return; }
  s->bank = 0;
  s->control = 0;
  efApply();
}

// $DE00-$DEFF written (cart.cpp: $DF00-$DFFF is the RAM). A1 picks the register, as the real board decodes.
void efIOWrite(uint16_t addr, uint8_t v) {
  EfState* const s = efState();
  if (s->parked) return;
  s->writes++;
  if (addr & 2u) {
    if (((s->control ^ v) & 7u) == 0) { s->control = v; return; }   // only the LED changed
    s->control = v;
  } else {
    v &= 63u;
    if (v == s->bank) return;
    s->bank = v;
  }
  efApply();
}

// ESC T (vicFeed.cpp): the cartridge off while Chimera-VT runs in place of its program, and back as it was. Chimera-VT looks
// for a modem at $DE00-$DE03 (and $DF00): $DE02 put the cartridge's ROM over it, and it crashed as it left; the RAM at $DF00
// would have been written too. Off: no lines, $DE00-$DEFF does nothing, $DF00 isn't the cartridge's. Simons' BASIC the same
// way: any read of $DE00-$DEFF switches its ROM (8K), any write too (16K). It's an EasyFlash one meanwhile, whose registers
// do nothing while parked, and whose reset (cartReset()) comes here: cart.cpp's code stays as it is (the SRAM layout).
void efPark(bool park) {
  EfState* const s = efState();
  if (!cartBanked || (bool)s->parked == park) return;
  if (park) {
    if (cartTypeNow != CRT_HW_EASYFLASH && cartTypeNow != CRT_HW_SIMONS_BASIC) return;   // (a MIDI one or the SwiftLink stays)
    s->parkedType = cartTypeNow;
    s->lines = exRomAndGameUpperBits;
    s->ownsIO2 = cartOwnsIO2;
    cartOwnsIO2 = false;
    s->parked = 1;
    cartTypeNow = CRT_HW_EASYFLASH;
    cartSetLines(true, true);
  } else if (efUnpark()) efApply();
  else cartSetLines(false, s->lines == MODE_8KCART);
}

// For the console: banks copied in so far.
uint32_t efCopies() { return efState()->copies; }
