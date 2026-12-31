// SPDX-License-Identifier: GPL-3.0-or-later
// After a turbo read of I/O (turbo.h: f_rdSlow()), for the 6510 (6502/m65jit.cpp) and the 65816 (emulator65816.cpp).
#ifndef TURBO_NMI_H_
#define TURBO_NMI_H_
#include "hardware/structs/sio.h"
#include "hardware/structs/timer.h"
#include "interface/PicoHardware.h"

// A $DD0D read with bit 7 set lets _NMI go, but turbo looks at the pin as it is now: wait until it has risen (well under
// 1us), so that the next LOW is a new edge, however soon it comes (nmiack.s). Still LOW after 2us: something else holds
// it (RESTORE), the same edge.
static inline __attribute__((always_inline)) uint8_t turboNmiAfter(uint16_t a, uint8_t v, bool* nmiLine) {
  if (__builtin_expect((a & 0xFF0F) == 0xDD0D, 0) && (v & 0x80) && *nmiLine) {
    const uint32_t t0 = timer_hw->timerawl;
    do {
      if (sio_hw->gpio_in & (1u << _NMI)) { *nmiLine = false; break; }
    } while (timer_hw->timerawl - t0 <= 2);
  }
  return v;
}
#endif
