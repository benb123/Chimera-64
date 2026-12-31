// SPDX-License-Identifier: GPL-3.0-or-later
// See diag6510.h. Runs from flash (ld/section_copy_to_ram_rodata.incl), built with -mlong-calls, but for serve6510().
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/structs/sio.h"
#include "interface/busAccess.h"
#include "diag6510.h"
#pragma GCC optimize("no-tree-loop-distribute-patterns")

static inline __attribute__((always_inline)) void spin(uint32_t n) {      // ~3 clocks each (6.25ns at 480MHz)
  __asm volatile("1: subs %0, #1\n bne 1b" : "+l" (n) : : "cc");
}

// Answers the 6510's reads of $E000-$FFFF (in Ultimax mode nothing else of the C64's does), a cycle at a time: ~480
// clocks each. Copied to SRAM: a flash cache miss (core 1 runs from flash too) would be too late. So: no calls, no
// constants outside it.
static const uint32_t SERVE_BYTES = 768;
static __attribute__((noinline, noclone, aligned(4), section(".text.serve6510"))) void serve6510(Diag6510* r) {
  sio_hw_t* const io = sio_hw;
  const uint32_t phi2 = 1u << PHI2, data = 0xFFu << DATA_LSB, iod = 1u << IOD_DIR;
  const uint32_t readable = (1u << RD) | (1u << BA);
  r->result = DIAG6510_LOST;
  io->gpio_oe_clr = 1u << _RST;                       // it starts
  for (uint32_t cycle = 0; cycle < 50000; cycle++) {
    uint32_t n = 0;
    while (!(io->gpio_in & phi2)) if (++n > 50000) { r->result = DIAG6510_NO_CLOCK; return; }
    spin(20);                                         // ~125ns: its address is on the bus
    const uint32_t g = io->gpio_in;
    const uint32_t a = io->gpio_hi_in & 0xFFFFu;
    r->cycles = cycle;
    if ((g & readable) == readable) {
      r->last = (uint16_t)a;
      if (a >= 0xE000u) {
        uint32_t d = 0xEA;
        if (a >= 0xFFFAu) { d = (a & 1) ? 0xFF : 0x00; r->vectors += a == 0xFFFCu; }   // all three vectors: $FF00
        else if (a - 0xFF00u < 16u) { d = r->code[a - 0xFF00u]; r->program++; r->loops += a == 0xFF09u; }
        io->gpio_clr = data | iod;                    // the data transceiver outward
        io->gpio_set = d << DATA_LSB;
        io->gpio_oe_set = data;
      }
    }
    spin(25);                                         // (past any ringing of PHI2's edge)
    n = 0;
    while (io->gpio_in & phi2) if (++n > 50000) { r->result = DIAG6510_NO_CLOCK; break; }
    io->gpio_oe_clr = data;
    io->gpio_set = iod;
    if (r->result == DIAG6510_NO_CLOCK) return;
    if (r->loops >= 16) {                             // JMP to itself: reads only, so it stops at the next cycle
      io->gpio_clr = 1u << _DMA;
      io->gpio_set = (1u << _BUS_EN) | (1u << _GAME);
      r->result = DIAG6510_OK;
      return;
    }
    spin(25);
  }
}

void diagRun6510(uint8_t port, Diag6510& r, uint8_t* scratch) {
  memset(&r, 0, sizeof r);
  const uint8_t code[16] = { 0x78,                    // FF00 SEI
                             0xA9, 0x2F, 0x85, 0x00,  // FF01 LDA #$2F  STA $00
                             0xA9, port, 0x85, 0x01,  // FF05 LDA #port STA $01
                             0x4C, 0x09, 0xFF,        // FF09 JMP $FF09
                             0xEA, 0xEA, 0xEA, 0xEA };
  memcpy(r.code, code, sizeof code);
  const uintptr_t from = (uintptr_t)&serve6510 & ~(uintptr_t)1;
  memcpy(scratch, (const void*)from, SERVE_BYTES);
  __dsb();
  __isb();
  void (*const serve)(Diag6510*) = (void (*)(Diag6510*))((uintptr_t)scratch | 1);

  freeBuses();                                        // /DMA and ADDR_DIR HIGH: the 6510 has the bus, in reset
  const uint64_t buses = (0xFFFFull << ADDR_LSB) | (0xFFull << DATA_LSB) | BIT(RD);
  const uint64_t ours = BIT(IOD_DIR) | BIT(_BUS_EN) | BIT(_GAME);
  gpio_put_masked64(ours, BIT(IOD_DIR));              // the transceivers on, inward; _GAME LOW: Ultimax
  gpio_set_dir_in_masked64(buses);
  gpio_set_dir_out_masked64(ours);
  gpio_set_function_masked64(buses | ours, GPIO_FUNC_SIO);

  const uint32_t irqs = save_and_disable_interrupts();
  serve(&r);
  restore_interrupts(irqs);

  if (r.result != DIAG6510_OK) {
    gpio_set_dir(_RST, true);
    gpio_put_masked64(BIT(_BUS_EN) | BIT(_GAME), BIT(_BUS_EN) | BIT(_GAME));
    if (r.result == DIAG6510_NO_CLOCK) return;        // (ownBuses() would wait for it: diag.cpp restarts)
  }
  ownBuses();
}
