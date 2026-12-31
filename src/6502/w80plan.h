// SPDX-License-Identifier: GPL-3.0-or-later
// w80plan.h - the 80 column screen's planned writes at 1MHz (vicFeed.cpp's line jobs) and the $D016 pair: the
// bodies, for each CPU's SRAM overlay (6502/m65jit.cpp for the 6510: w80PlanRun(), w80D016At56(); emulator65816.cpp
// for the 65816: w80PlanRun816(), w80D016At56_816()). The comments are m65jit.cpp's, where they were.
#ifndef W80PLAN_H
#define W80PLAN_H
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/pio.h"
extern uint8_t w80PlanN, w80PlanCyc, w80Plan2Cyc, w80PlanBad;
extern uint32_t w80PlanUs, w80PlanOp[3], w80Plan2Op, w80Plan2Op2, w80Plan3Op[2];
extern volatile uint32_t vicCycleWord, w80TooLate;  // vicFeed.cpp: 63 - the cycle in the line
extern int bmPioOffsetSM0;                          // busAccess.cpp: rd_wr_byte_async (pio0 SM0) at its PULL
static inline uint32_t w80PlanDist(uint32_t c) { return (c + 126u - (64u - vicCycleWord)) % 63u; }
// A badline's plan (cycle 56, moved in after its cycle 8 write): from cycle 11 on, the op just queued is the last before the
// stall (BA low from 12), so waited for here, and the plan's cycle with it: the CPU's next op after the plan's words.
// QUEUED: the ops still queued count as well (the 65816's hook: its 1MHz core queues an interrupt's three pushes, or a store
// and the next fetch, without waiting. The op just queued is then that many cycles on; looked at by the cycle alone, a read
// behind them went into the stall, and the badline's $D016 pair was too late: tools/midi80.py's off+irq:65816).
template <bool QUEUED = false> static inline __attribute__((always_inline)) void w80PlanRunBody() {
  uint32_t d = w80PlanDist(w80PlanCyc);
  const bool bad = w80PlanBad;
  // Due within 4 cycles: the CPU held until the plan's cycle. (Held only when due in 1, with 2-4 the CPU's next op could
  // take the plan past its cycle now and then: the $D016 pair late, a short line of the side colour at the window's
  // right edge.)
  const uint32_t near = 4u;
  if (d > near && (bad ? 64u - vicCycleWord + (QUEUED ? pio_sm_get_tx_fifo_level(pio0, 0) : 0u) < 11u : d < 40u)) return;
  while (!pio_sm_is_tx_fifo_empty(pio0, 0) || pio_sm_get_pc(pio0, 0) != (uint)bmPioOffsetSM0) tight_loop_contents();
  d = w80PlanDist(w80PlanCyc);
  if ((d >= 1u && d <= near && !bad) || (bad && d != 0u && d < 52u)) {
    while (w80PlanDist(w80PlanCyc) != 0u) tight_loop_contents();
    d = 0;
  }
  if (d == 0u) {
    for (uint i = 0; i < w80PlanN; i++) pio_sm_put(pio0, 0, w80PlanOp[i]);
    w80PlanN = 0;
    w80PlanBad = 0;
  } else if (d >= (bad ? 52u : 40u) || timer_hw->timerawl - w80PlanUs >= (bad ? 70u : 50u)) {
    w80PlanN = 0;
    w80PlanBad = 0;
    w80Plan3Op[0] = 0;
    w80TooLate = w80TooLate + 1u;
  }
  if (!w80PlanN && w80Plan2Op) {
    w80PlanOp[0] = w80Plan2Op;
    w80PlanOp[1] = w80Plan2Op2;
    w80PlanCyc = w80Plan2Cyc;
    w80Plan2Op = 0;
    w80PlanUs = timer_hw->timerawl;
    w80PlanN = w80Plan2Op2 ? 2u : 1u;
  } else if (!w80PlanN && w80Plan3Op[0]) {
    w80PlanOp[0] = w80Plan3Op[0];
    w80PlanOp[1] = w80Plan3Op[1];
    w80PlanCyc = 56u;
    w80Plan3Op[0] = 0;
    w80PlanUs = timer_hw->timerawl;
    w80PlanBad = 1;
    w80PlanN = 2;
  }
}

// The side borders' $D016 pair (OP38 in cycle 56, OP40 in 57), from vicFeed.cpp's held line jobs: here in SRAM, as
// from flash an XIP miss between the cycle poll and the push (the cache shared with core 1) now and then put it in
// 57: the right border closed for a line (a line of the border colour across the side sprites).
static inline __attribute__((always_inline)) void w80D016At56Body(uint32_t op38, uint32_t op40) {
  const uint32_t ints = save_and_disable_interrupts();
  while (!pio_sm_is_tx_fifo_empty(pio0, 0) || pio_sm_get_pc(pio0, 0) != (uint)bmPioOffsetSM0) tight_loop_contents();
  while (63u - vicCycleWord < 55u) tight_loop_contents();
  // The count steps at PHI2's rise, about when the bus program's IRQ_RW_BEGIN for that same cycle comes
  // (pio_ba_monitor.pio): pushed at once, the pair now and then (in some layouts every time, after a badline)
  // went out in 55, 56. ~150ns later it is always the next cycle's.
  busy_wait_at_least_cycles(72u);         // (150ns at 480MHz: util/Utils.h CLK_MHZ)
  pio_sm_put(pio0, 0, op38);
  pio_sm_put(pio0, 0, op40);
  restore_interrupts(ints);
}

// Turbo with the 80 columns showing, before a bus access: a line job that is due done now, then the bus program idle
// or on its last op, BA HIGH (as turbo.h's turboWriteSlot()) and not cycle 54 or 55 with the $D016 pair to come
// (vicFeed.h: W80_PAIRN_OFFSET): an op queued then would take the pair's cycle, the side border closed for a line.
// FROM: the first cycle to keep off the bus. A badline's stall can take the wait past the trigger: the job looked for
// each time round.
#include "vicFeed.h"
#include "interface/PicoHardware.h"
extern uint8_t cartSram[];
static inline __attribute__((always_inline)) void w80BusGateBody(uint32_t from) {
  for (;;) {
    if (__builtin_expect(copperDue, 0)) copperBoundary();
    if (!pio_sm_is_tx_fifo_empty(pio0, 0) || !(sio_hw->gpio_in & (1u << BA))) continue;
    if (vicCycleWord - 8u <= 55u - from && *(volatile uint32_t*)(cartSram + W80_PAIRN_OFFSET)) continue;
    return;
  }
}
static inline __attribute__((always_inline)) bool w80PairArmed() { return *(volatile uint32_t*)(cartSram + W80_PAIRN_OFFSET) != 0; }

// An REU transfer's bus ops while the 80 columns show (vicFeed.cpp puts these in REU/reu.cpp's function pointers): the
// CPU is stopped for all of it, and with it the line jobs: the picture fell apart until the transfer's end. So looked
// at before each byte's op, as the CPU does before (turbo) or after (1MHz) its own: the transfer waits meanwhile, as in
// a badline. PLANRUN: w80PlanRun() or the 65816's.
extern volatile bool w65Turbo;
extern bool deferredReadPending;                    // REU/reu.cpp: a READ whose result nobody has collected yet
template <typename F> static inline __attribute__((always_inline)) void w80ReuSlotBody(F planRun) {
  if (w65Turbo) { w80BusGateBody(54); return; }
  if (__builtin_expect(!copperDue && !w80PlanN, 1)) return;
  if (copperDue) copperBoundary();
  if (w80PlanN) planRun();
  // (A WRITE goes out whatever BA is: only with the bus idle and BA HIGH.)
  while (!pio_sm_is_tx_fifo_empty(pio0, 0) || pio_sm_get_pc(pio0, 0) != (uint)bmPioOffsetSM0 || !(sio_hw->gpio_in & (1u << BA)));
}
#endif
