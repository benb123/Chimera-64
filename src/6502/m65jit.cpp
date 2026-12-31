// SPDX-License-Identifier: GPL-3.0-or-later
// The 6510's JIT on the Pico (m65jit.h). Its own file: m65jit_host.h says why. Linked last in the 6510's CPU
// overlay (ld/section_copy_to_ram_text.incl), its variables after all the other .bss: changing it moves nothing else.
#include <stdint.h>
#include <stdbool.h>
#include "pico/stdlib.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "hardware/structs/timer.h"
#include "interface/PicoHardware.h"   // _IRQ, _NMI
#include "6502/m65jit_host.h"

extern uint8_t ram[64 * 1024];
extern uint8_t romBASIC[8 * 1024];
extern uint8_t romKernal[8 * 1024];

// w65_t (m6502.h; its core isn't used here): as emulator6510.cpp has it.
#define W65_NO_CYCLE_COUNT
static void readRequest(uint8_t, uint16_t) {}
static void writeData(uint8_t, uint16_t, uint8_t) {}
static void internalCycle(uint8_t, uint16_t) {}
static bool isIRQ() { return false; }
static bool isNMI() { return false; }
static bool isReset() { return false; }
#define W65_FETCH_RESPONSE()
#include "6502/m6502.h"

#define JIT_FUNC(name)  __attribute__((section(".jit_text." #name))) name
#define JIT_DATA(name)  __attribute__((section(".jit_bss." #name))) name

static JitHost JIT_DATA(H);  // from emulator6510.cpp (jitHostGet()), at the JIT's first run

#define JIT_TA(p)            ((uint32_t)(uintptr_t)(p))
#define JIT_PAGE_HOST(p)     (H.rdPage[p])
#define JIT_RDPAGE_T         JIT_TA(H.rdPage)
#define JIT_WRPAGE_T         JIT_TA(H.wrPage)
#define JIT_RAM_HOST         ((const uint8_t*)ram)
#define JIT_IMMUTABLE(h)     (((h) >= romBASIC && (h) < romBASIC + sizeof romBASIC) || \
                              ((h) >= romKernal && (h) < romKernal + sizeof romKernal))
#define JIT_LINES_T          JIT_TA(&sio_hw->gpio_in)
#define JIT_IRQ_BIT          (1u << _IRQ)
#define JIT_NMI_BIT          (1u << _NMI)
#define JIT_LINES()          (sio_hw->gpio_in)
#define JIT_EXT()            H.ext()
// The C64's ROMs changed in place (vicFeed.cpp: the 80 column mode's KERNAL patches): ROM blocks aren't checked for
// changed bytes, so the whole cache goes at the next jitRun().
extern volatile bool jitRomChanged;
#define JIT_ROM_CHANGED()    (jitRomChanged && !(jitRomChanged = false))
#define JIT_IRQ_CONFIRM()    H.irqConfirm()
#define JIT_RD(a, now)       H.rd((a), (now))
#define JIT_WR(a, v, now)    H.wr((a), (v), (now))
#define JIT_INTERP(c, n)     H.run((c), (n))
// The 80 column screen showing (vicFeed.cpp): the interpreter, at any speed (run6510Turbo() calls jitRun() then),
// in batches that end by the trigger of its line jobs (W80_TRIGGER_TURBO, vicFeed.h; core 0 does them at batch ends): the cycles to it
// times w80TurboRate, the slow accesses do the job themselves (turbo.h: turboLineJob()); a few if
// they're due now. The JIT isn't used meanwhile: its translations take up to ~100us (lines skipped).
// 0: not showing.
#include "vicFeed.h"                                   // W80_TRIGGER
extern volatile uint32_t w80TurboRate, vicCycleWord;  // vicFeed.cpp: vicCycleWord = 63 - the cycle in the line
extern uint8_t TURBO_MHZ;
extern bool vicRestorePending;                         // cart.h: the boundary's check (the jobs are due)
static inline uint32_t jitW80Budget() {
  const uint32_t k = w80TurboRate;
  if (!k) return 0;
  if (*(volatile bool*)&vicRestorePending) return 4u;
  uint32_t u = W80_TRIGGER_TURBO + vicCycleWord;       // the trigger's cycle - the cycle, + 63
  if (u >= 63u) u -= 63u;
  const uint32_t b = u > 2u ? u * k : 2u * k;
  return b < 256u || !TURBO_MHZ || TURBO_MHZ >= 40u ? b : 256u;   // (THROTTLE_CYCLES: the throttle's waits short)
}
#define JIT_W80_BUDGET()     jitW80Budget()
// The interpreter's batch ended for the full core: its instruction has up to 8 bus cycles in a row, so clear of the
// pair first; and no throttle wait in between (it ends at once with the boundary check pending: the rest of it later).
void w80CoreGate();
#define JIT_W80_CORE()       w80CoreGate()
#define JIT_STAT_CYCLES      (*H.statCycles)
// Writes that may have ended an interpreter batch (W65F_STOP): it doesn't say, so any bus write counts.
#define JIT_SLOW_WRITES()    (*H.statBusWrites)
#define JIT_CODE_BYTES       (40 * 1024)
#define JIT_HASH_BITS        10
static uint32_t JIT_DATA(jitCodeMem)[JIT_CODE_BYTES / 4];
static uint32_t JIT_DATA(jitHashMem)[3 << JIT_HASH_BITS];
static uint32_t JIT_DATA(jitCtxMem)[10];
static uint32_t JIT_DATA(jitShadowMem)[256];
#define JIT_CODE_HOST        ((uint16_t*)jitCodeMem)
#define JIT_HASH_HOST        (jitHashMem)
#define JIT_CTX_HOST         (jitCtxMem)
#define JIT_SHADOW_HOST      (jitShadowMem)
#define JIT_HELPER_T(fn)     ((uint32_t)(uintptr_t)(fn))
#define JIT_SYNC_CODE(a, b)  do { __dsb(); __isb(); } while (0)
#define JIT_NOW_US()         (timer_hw->timerawl)
#define JIT_ENTER(t)         ((void (*)(uint32_t))((t) | 1))(JIT_TA(JIT_CTX_HOST))
#define JIT_HOST_INIT()      jitHostGet(&H)
#include "6502/m65jit.h"

// ---- Not the JIT's: the 1MHz core's (emulator6510.cpp), here so its size moves nothing before the run loop ----
// The 80 column screen's plan (vicFeed.cpp: w80Boundary()), after each of the 1MHz core's bus ops is queued. Near it,
// that op waited for (a READ's result is left in the FIFO for the core): with the PIO idle and nothing queued, the next
// op lands in the next cycle. If that's the plan's first, its words go first and the CPU's op after them (the CPU
// loses their cycles, as to a stall). If it's the one before, that cycle is let go by first: the core may queue its op
// after the PIO's RW_BEGIN, and it would land in the plan's (~1 in 300 lines). Past it (or a line old): dropped,
// counted with the jobs too late. Far off (more than 4 cycles: ops queued ahead land at most 2 later than vicCycleWord
// says), nothing: the core's queueing ahead kept. Then the second group, if any (a row's colour, the next line's
// cycle 5). Cycles wrap at the line's end: distances, mod 63 (over 40: passed).
#include "6502/w80plan.h"                       // the bodies (the 65816's overlay has its own copies)
void JIT_FUNC(w80PlanRun)() { w80PlanRunBody(); }
void JIT_FUNC(w80BusGate)() { w80BusGateBody(54); }   // turbo.h: turboLineJob()
void writeToC64(uint16_t address, uint8_t data);        // emulator.cpp
void JIT_FUNC(w80WriteToC64)(uint16_t a, uint8_t v) {   // turbo.h: f_wrSlow()
  if (w80TurboRate) w80BusGateBody(54);
  writeToC64(a, v);
}
void JIT_FUNC(w80CoreGate)() {
  if (!w80PairArmed()) return;
  *(volatile bool*)&vicRestorePending = true;
  w80BusGateBody(46);
}
void readFromC64(uint16_t address);                     // emulator.cpp
void JIT_FUNC(w80ReuWrite)(uint16_t a, uint8_t v) { w80ReuSlotBody([] { w80PlanRun(); }); writeToC64(a, v); }
void JIT_FUNC(w80ReuRead)(uint16_t a) {
  if (!deferredReadPending) w80ReuSlotBody([] { w80PlanRun(); });   // (else the job's own reads would take its result)
  readFromC64(a);
}
// The side borders' $D016 pair (OP38 in cycle 56, OP40 in 57), from vicFeed.cpp's held line jobs: here in SRAM, as
// from flash an XIP miss between the cycle poll and the push (the cache shared with core 1) now and then put it in
// 57: the right border closed for a line (a line of the border colour across the side sprites).
void JIT_FUNC(w80D016At56)(uint32_t op38, uint32_t op40) { w80D016At56Body(op38, op40); }

#include "interface/busAccess.h"
// A $DD0D read's result, for the full core (from emulator6510.cpp's fetchResult()). Its bit 7 set: CIA 2 was holding _NMI
// LOW and now lets go, so a LOW at the next poll is a new edge. The core looks at _NMI once an instruction, the 6510
// every cycle: a timer's next NMI within a few cycles of this read was missed, and as nobody acknowledged it, _NMI
// stayed LOW for good (Turbo Outrun's samples stopped; src/tests/C64/timing/nmiack.s). Bit 7 clear: something else
// holds it (RESTORE), and it is still the same edge.
//
// As little as possible after the result: with the bookkeeping there the next op was late after sprite DMA, a lost cycle
// at the same place every time (VICE irqdma's nmitest6 and nmitest6b in their first 20 s). Else as readByteResult()
// (busAccess.h).
extern "C" __attribute__((noinline, used, section(".ovl6510_icr"))) uint8_t icrResult(w65_t* c) {
  if (w80PlanN != 0) w80PlanRun();    // as fetchResultBody()
  if (!c->nmi_line) return readByteResult();
  if (deferredReadPending) collectDeferredRead();
  nmiPulseWatch = false;  // a LOW during this read is the old one, not a short pulse
  c->nmi_line = false;
  (void)fifo4.get();      // DQ_READ_VALUE: I/O is never answered from the Pico's copies
  bool stalled = false, phi2Sample = false;
  while (pio_sm_is_rx_fifo_empty(emulatorPIO, sm)) {
    const uint32_t g = sio_hw->gpio_in;
    if (!(g & (1u << BA)) && emulatorPIO->sm[sm].addr == rdWrWaitPC) {
      const bool phi2 = (g & (1u << PHI2)) != 0;
      if (phi2 || !phi2Sample) {   // _NMI as HIGH: STALL_REPOLL() must not take the old LOW as the new edge
        stallBusSample = ((g & (1u << _IRQ)) ? BUS_SAMPLE_IRQ_HIGH : 0) | BUS_SAMPLE_NMI_HIGH;
        phi2Sample |= phi2;
      }
      stalled = true;
    }
  }
  const uint32_t raw = pio_sm_get(emulatorPIO, sm);
  lastReadStalled = stalled;
  lastBusSample = raw;
  const uint8_t v = (uint8_t)(raw >> BUS_SAMPLE_DATA_SHIFT);
  if (__builtin_expect(!(v & 0x80), 0)) {   // not CIA 2's: still LOW, the same edge
    c->nmi_line = true;
    stallBusSample &= ~BUS_SAMPLE_NMI_HIGH;
  }
  return v;
}

#include "turboNmi.h"
extern "C" w65_t cpu6510;   // emulator6510.cpp's cpu
extern "C" uint8_t f_rdSlow6510(uint16_t a, uint32_t c);   // and its f_rdSlow()
__attribute__((noinline, section(".ovl6510_icr"))) uint8_t turboRdSlow6510(uint16_t a, uint32_t c) {
  return turboNmiAfter(a, f_rdSlow6510(a, c), &cpu6510.nmi_line);
}
