// SPDX-License-Identifier: GPL-3.0-or-later
// Bank switched cartridges in the active modes. See cart.h.

#include <string.h>
#include "pico/stdlib.h"
#include "hardware/timer.h"
#include "util/logging.h"
#include "resources.h"
#include "interface/busAccess.h"
#include "cart.h"
#include "vicFeed.h"
#include "midi/midi.h"

extern uint8_t romCartLow[8 * 1024];
extern uint8_t romBASIC[8 * 1024];     // also cart ROMH for 16K / Ultimax carts
extern uint8_t exRomAndGameUpperBits;

const uint8_t* cartLo = romCartLow;
const uint8_t* cartHi = romBASIC;

bool cartBanked = false;
bool cartHasFreeze = false;
bool cartOwnsIO2 = false;
bool cartNMI = false;
void (*cartMapHook)() = nullptr;
volatile bool cartFreezeRequest = false;
bool cartFreezeArmed = false;

// The banks, in SRAM: flash (XIP) is too slow to answer a bus cycle on a cache miss.
#define CART_SRAM_SIZE (64u * 1024u)
static uint8_t cartImage[CART_SRAM_SIZE];
// The same SRAM for the feed's border text stream with no cart attached (vicFeed.cpp). An alias, as making
// cartImage itself global renames its section, and .bss is sorted by name: it would move.
extern uint8_t cartSram[] __attribute__((alias("_ZL9cartImage")));

static uint16_t bankCount = 0;
static uint16_t bankStride = 0;
static uint16_t cartType = 0;   // CRT_HW_*
extern uint16_t cartTypeNow __attribute__((alias("_ZL8cartType")));   // for efPark() (cart/easyflash.cpp); an alias, as cartSram

// ---- what the real VIC-II sees in Ultimax mode ----
// With a real cart in Ultimax mode the VIC-II fetches $3000-$3FFF of its 16KB bank from ROMH ($F000-$FFFF of
// the cart), e.g. the FC3 freezer's font. Our cart only exists in the Pico, so the real VIC keeps fetching RAM.
// Instead, while in Ultimax mode, real C64 RAM in the four windows the VIC could use holds that 4KB of ROMH.
// The Pico's RAM cache is not touched: the CPU (and a freezer saving memory) still sees the program's RAM,
// and it is written back to real RAM when Ultimax mode ends.
static const uint16_t VIC_ROMH_WINDOWS[4] = { 0x3000, 0x7000, 0xB000, 0xF000 };
static const uint8_t* vicShadow = nullptr;   // ROMH $F000 page currently in those windows, or nullptr

// Real RAM := src (4KB) at every window. Writes ignore BA, so one landing in a VIC DMA cycle is lost: read
// back (reads wait for BA) and write again where needed.
static void fillVICWindows(const uint8_t* const src[4]) {
  for (int w = 0; w < 4; w++) {
    for (uint32_t i = 0; i < 4096; i++) writeByte(VIC_ROMH_WINDOWS[w] + i, src[w][i]);
  }
  for (int pass = 0; pass < 3; pass++) {
    uint32_t fixed = 0;
    for (int w = 0; w < 4; w++) {
      for (uint32_t i = 0; i < 4096; i++) {
        const uint16_t a = VIC_ROMH_WINDOWS[w] + i;
        if (readByte(a) != src[w][i]) { writeByte(a, src[w][i]); fixed++; }
      }
    }
    if (!fixed) break;
  }
}

// A freezer leaves Ultimax mode for moments all the time (e.g. to read the program's RAM): restoring and
// copying again each time took tens of ms with the RAM pattern on screen meanwhile. So the RAM is only written
// back once Ultimax mode has been off for VIC_RESTORE_DELAY_US (the program has really resumed).
#define VIC_RESTORE_DELAY_US 200000
bool vicRestorePending = false;
static uint32_t vicRestoreAtUs = 0;

static void vicRestoreNow() {
  if (vicShadow) {
    const uint8_t* src[4];
    for (int w = 0; w < 4; w++) src[w] = ram + VIC_ROMH_WINDOWS[w];
    fillVICWindows(src);
    vicShadow = nullptr;
  }
  vicRestorePending = false;
}

// vicRestorePending is also the copper's trigger (vicFeed.cpp: core 1 sets it again every cycle until core 0 has
// done the write). Then, with no restore waiting, vicRestoreNow() just clears it. (A restore asked for in the
// ~12us the copper has it set isn't delayed: cartVICShadowSync() sees it already set.)
void cartVICRestoreCheck() {
  if (copperDue) copperBoundary();
  if ((int32_t)(timer_hw->timerawl - vicRestoreAtUs) >= 0) vicRestoreNow();
}

void cartVICShadowSync() {
  if (exRomAndGameUpperBits == MODE_UMAX) {
    vicRestorePending = false;
    const uint8_t* want = cartHi + 0x1000;
    if (want != vicShadow) {
      const uint8_t* src[4] = { want, want, want, want };
      fillVICWindows(src);
      vicShadow = want;
    }
  } else if (vicShadow && !vicRestorePending) {
    vicRestorePending = true;
    vicRestoreAtUs = timer_hw->timerawl + VIC_RESTORE_DELAY_US;
  }
}

// ---- cart lines -> the PLA ----

// _EXROM / _GAME levels (1 = high = inactive) to the memory map.
static void setLines(bool exrom, bool game) {
  exRomAndGameUpperBits = exrom ? (game ? MODE_NORMAL : MODE_UMAX) : (game ? MODE_8KCART : MODE_16KCART);
  // As writeToC64() does for $00/$01 (emulator.cpp).
  pla = PLA[exRomAndGameUpperBits | (virtualPort[1] & 0x07) | ((~virtualPort[0]) & 0x07)];
  if (cartMapHook) cartMapHook();  // e.g. a Simons' BASIC read of $DE00 (writes check the map anyway)
}

static void selectBank(uint16_t bank) {
  cartLo = cartImage + (uint32_t)bank * bankStride;
  cartHi = (bankStride == 16384) ? cartLo + 8192 : romBASIC;
}

// ---- Final Cartridge III (VICE final3.c) ----
// $DFFF: 7 hide register, 6 NMI (0 = asserted), 5 GAME, 4 EXROM (0 = asserted), 1-0 bank.
// $DE00-$DEFF / $DF00-$DFFF read the last two pages of the current ROML bank.

static bool fc3RegEnabled = true;

static void fc3Write(uint8_t value) {
  selectBank(value & (bankCount - 1));
  setLines((value >> 4) & 1, (value >> 5) & 1);
  cartNMI = !(value & 0x40);
  cartVICShadowSync();
}

static void fc3PowerOn() {
  fc3RegEnabled = true;
  fc3Write(0x40);  // bank 0, 16K mode, NMI released, register visible
}

// ---- Simons' BASIC (VICE simonsbasic.c) ----
// ROML $8000 and ROMH $A000 (one 16KB bank). 16K mode at power on; a read of $DE00-$DEFF switches to 8K mode (ROMH
// off: BASIC ROM at $A000), a write back to 16K mode.

static void simonsPowerOn() {
  selectBank(0);
  setLines(false, false);  // 16K
}

// ---- EasyFlash (cart/easyflash.cpp, in flash: long calls, no veneers in .text) ----
extern bool efSupported(const RomImageHeader* h, const char** why) __attribute__((long_call));
extern void efAttach(const RomImageHeader* h, const uint8_t* image) __attribute__((long_call));
extern void efReset() __attribute__((long_call));
extern void efIOWrite(uint16_t addr, uint8_t value) __attribute__((long_call));
void cartSetLines(bool exrom, bool game) { setLines(exrom, game); }

// ---- common ----

bool cartSupported(const RomImageHeader* h, const char** why) {
  if (h->crtHwType == CRT_HW_EASYFLASH) return efSupported(h, why);
  if (h->crtHwType == CRT_HW_SIMONS_BASIC) {
    if (h->bankStride != 16384 || h->bankCount != 1) {
      *why = "unexpected Simons' BASIC layout";
      return false;
    }
    return true;
  }
  if (h->crtHwType != CRT_HW_FINAL_III) {
    *why = "this cartridge type is not emulated yet";
    return false;
  }
  if (h->bankStride != 16384 || (h->bankCount != 4 && h->bankCount != 16)) {
    *why = "unexpected FC3 layout";
    return false;
  }
  if (h->length > CART_SRAM_SIZE) {
    *why = "too big for SRAM (FC3+ 256KB is not supported yet)";
    return false;
  }
  return true;
}

bool cartAttach(const RomImageHeader* h, const uint8_t* image) {
  const char* why = nullptr;
  if (!cartSupported(h, &why)) {
    LOG("Cart \"%.32s\": %s\n", h->name, why);
    return false;
  }
  cartFreezeArmed = false;
  cartFreezeRequest = false;
  cartType = h->crtHwType;
  cartBanked = true;
  if (cartType == CRT_HW_EASYFLASH) {
    cartHasFreeze = false;
    cartOwnsIO2 = true;                    // its RAM at $DF00 (efAttach(): or the REU, cart/df00.h)
    efAttach(h, image);
    return true;
  }
  memcpy(cartImage, image, h->length);
  bankCount = h->bankCount;
  bankStride = h->bankStride;
  cartHasFreeze = cartType == CRT_HW_FINAL_III;
  cartOwnsIO2 = cartType == CRT_HW_FINAL_III;
  if (cartType == CRT_HW_SIMONS_BASIC) {
    simonsPowerOn();
    LOG("Cart \"%.32s\": Simons' BASIC\n", h->name);
  } else {
    fc3PowerOn();
    LOG("Cart \"%.32s\": Final Cartridge III, %u banks (console 'f' = freeze)\n", h->name, bankCount);
  }
  return true;
}

void cartReset() {
  if (!cartBanked) return;
  cartFreezeArmed = false;
  if (cartType == CRT_HW_MIDI) { midiReset(); return; }
  if (cartType == CRT_HW_EASYFLASH) efReset();
  else if (cartType == CRT_HW_SIMONS_BASIC) simonsPowerOn(); else fc3PowerOn();
  vicRestoreNow();
}

// A MIDI interface (midi/midi.cpp) in the bank switched cart's place: its registers, no ROM (an 8K/16K cart's stays).
__attribute__((section(".flashdata.cartMidi"), noinline, long_call)) void cartAttachMidi(bool io2) {
  cartType = CRT_HW_MIDI;
  cartHasFreeze = false;
  cartOwnsIO2 = io2;
  cartBanked = true;
}

uint8_t cartIORead(uint16_t addr) {
  // (emulator.cpp sends every I/O page here while cartOwnsIO2: only $DE and $DF are the cart's)
  if (cartType == CRT_HW_EASYFLASH) return (addr >> 8) == 0xDF ? cartImage[EF_RAM_OFFSET + (addr & 0xFF)] : 0xFF;
  if (cartType >= CRT_HW_SIMONS_BASIC) {   // (one compare for the FC3, which runs code from here)
    if (cartType == CRT_HW_MIDI) return ((const MidiEntry*)(cartImage + MIDI_STATE_OFFSET))->ioRead(addr);
    if (!(addr & 0x0100)) setLines(false, true);  // $DE00-$DEFF: 8K mode
    return 0;  // as VICE (nothing drives the bus)
  }
  return cartLo[((addr & 0x0100) ? 0x1F00 : 0x1E00) | (addr & 0xFF)];
}

void cartIOWrite(uint16_t addr, uint8_t value) {
  if (cartType == CRT_HW_EASYFLASH) {
    if ((addr >> 8) == 0xDF) cartImage[EF_RAM_OFFSET + (addr & 0xFF)] = value;
    else if ((addr >> 8) == 0xDE) efIOWrite(addr, value);
    return;
  }
  if (cartType >= CRT_HW_SIMONS_BASIC) {
    if (cartType == CRT_HW_MIDI) { ((const MidiEntry*)(cartImage + MIDI_STATE_OFFSET))->ioWrite(addr, value); return; }
    if (!(addr & 0x0100)) setLines(false, false);  // $DE00-$DEFF: 16K mode
    return;
  }
  if (fc3RegEnabled && addr == 0xDFFF) {
    fc3RegEnabled = !(value & 0x80);
    fc3Write(value);
  }
}

void cartFreeze() {
  if (cartType != CRT_HW_FINAL_III) return;  // only the FC3 has a freeze button
  fc3RegEnabled = true;
  setLines(true, false);  // Ultimax, same bank
  cartVICShadowSync();
  LOG("Cart: freeze\n");
}
