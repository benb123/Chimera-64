// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CART_H_
#define CART_H_

// Bank switched cartridges from the ROM library (ROM_TYPE_CRT), emulated in the active modes: the virtual
// CPU reads cartLo/cartHi instead of the real cart port. Modelled on VICE (src/c64/cart/final3.c).
//
// Supported: Final Cartridge III (CRT type 3, 4 x 16KB banks): a freeze (console 'f') asserts NMI and switches to
// Ultimax as the NMI is taken, as the freeze button does. Simons' BASIC (CRT type 4, VICE simonsbasic.c): 16K mode;
// reading $DE00-$DEFF gives 8K mode (BASIC ROM at $A000), writing gives 16K again. A read changes the memory map
// too: the cart calls cartMapHook (the running CPU's checkMap(), set as it starts) when its lines change. Not a
// check after every slow read: in the 1MHz cores' read path that code made some boots a third slower (906
// jiffies, not 678): their timing is that tight.

#include <stdint.h>
#include "romConfig.h"

// The ROML ($8000) and ROMH ($A000, or $E000 in Ultimax mode) the CPU reads. For standard carts these are the
// romCartLow / romCartHi buffers; a bank switched cart points them into its banks.
extern const uint8_t* cartLo;
extern const uint8_t* cartHi;

extern bool cartBanked;                 // a bank switched cart is attached (owns $DE00-$DEFF, see cartOwnsIO2)
extern bool cartHasFreeze;              // it has a freeze button (FC3)
extern bool cartOwnsIO2;                // it answers $DF00-$DFFF too (FC3, EasyFlash with its RAM; not Simons' BASIC: the REU can stay)
extern void (*cartMapHook)();            // the running CPU's memory map check (turbo.h checkMap())
extern bool cartNMI;                    // the cart holds NMI asserted (OR'd with the real _NMI)
extern volatile bool cartFreezeRequest; // set by core 1 (console 'f'); core 0 acts at an instruction boundary
extern bool cartFreezeArmed;            // NMI raised by a freeze: go Ultimax when the CPU takes it
#define EF_RAM_OFFSET 0xC000u          // EasyFlash: its $DF00-$DFFF RAM in cartSram (cart/easyflash.cpp)

// Is this library image a cart we can emulate? `why` explains a false.
bool cartSupported(const RomImageHeader* h, const char** why);
// Copy the banks into SRAM and put the cart in its power-on state. Call before the emulator starts.
bool cartAttach(const RomImageHeader* h, const uint8_t* image);
// The C64 was reset (RESET switch): back to the power-on state.
void cartReset();

// $DE00-$DFFF with I/O mapped in, when cartBanked.
uint8_t cartIORead(uint16_t addr);
void cartIOWrite(uint16_t addr, uint8_t value);

// In Ultimax mode, put ROMH's $F000-$FFFF where the real VIC-II fetches $3000-$3FFF of its bank (it can't see
// our cart); restores RAM when Ultimax mode ends. Call after any change of mode or ROMH bank. Emulated carts only.
void cartVICShadowSync();
extern bool vicRestorePending;   // left Ultimax mode: restore RAM a moment later (cartVICRestoreCheck())
void cartVICRestoreCheck();

// The freeze switches to Ultimax keeping the current bank (VICE final_v3_freeze).
void cartFreeze();

// At every instruction boundary (6510 core). nmiPending: the interrupt sequence comes next.
static inline void cartBoundary(bool nmiPending) {
  if (__builtin_expect(cartFreezeRequest, 0)) {
    cartFreezeRequest = false;
    if (cartHasFreeze) {
      cartNMI = true;
      cartFreezeArmed = true;
    }
  }
  if (__builtin_expect(cartFreezeArmed, 0) && nmiPending) {
    cartFreezeArmed = false;
    cartFreeze();
  }
  if (__builtin_expect(vicRestorePending, 0)) cartVICRestoreCheck();
}

#endif
