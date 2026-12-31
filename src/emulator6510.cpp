// SPDX-License-Identifier: GPL-3.0-or-later

// This is the implementation of the m6510 emulator. Thanks Claude...

#include "cart.h"
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "interface/busAccess.h"
#include "util/scrn_utils.h"
#include "pio_ba_monitor.pio.h"
#include "emulator.h"
#include "REU/reu.h"
#include "resources.h"   // pla, ram (for the t dump)
#include "superCPUModes.h"

// From parent file emulator.cpp
extern void cleanupEmulator();
extern void doResetSwitchProcess();
extern void readFromC64(uint16_t addr);
extern void writeToC64(uint16_t addr, uint8_t val);
extern volatile bool reset;
extern bool reuOK;
extern volatile uint8_t reuPhase;

#define ENABLE_TRACING

#ifdef ENABLE_TRACING
  #define TRACE_PC tracePC[traceHead++ & 63] = (cpu)->pc;
  static uint16_t tracePC[64]; 
  static volatile uint8_t traceHead;
#else
  #define TRACE_PC
#endif

// Re-poll IRQ/NMI with the levels latched during the last stalled cycle, if the last READ was held by RDY: what
// w65i_poll() would do with them, written out here. Calling it (and through it sampledIRQ() and isNMI()) made the next
// op late now and then, and the CPU lost the cycle after a DMA: a badline took 44 cycles, not 43
// (src/tests/C64/timing/badline.s), and VICE irqdma tests 1-4 failed in the thousands. The REU's IRQ, a cart's NMI and
// a short NMI pulse (nmiPulseSeen) aren't looked at here: the poll before the stalled cycle or the next one takes them.
#define STALL_REPOLL(c, pflags) \
  do { \
    if (lastReadStalled) { \
      lastReadStalled = false; \
      const uint32_t s_ = stallBusSample; \
      if (!(s_ & BUS_SAMPLE_IRQ_HIGH) && !((pflags) & W65_P_I)) (c)->pend |= W65_PEND_IRQ; \
      const bool nmiS_ = !(s_ & BUS_SAMPLE_NMI_HIGH); \
      if (__builtin_expect(nmiS_ != (c)->nmi_line, 0)) { \
        if (nmiS_) (c)->pend |= W65_PEND_NMI; \
        (c)->nmi_line = nmiS_; \
      } \
    } \
  } while (0)

static bool welcomeShown = false; // Reset with the CPU (RESET line).

#define W65_BOUNDARY_HOOK(cpu) \
  do { \
    TRACE_PC \
    reuPhase = 0; \
    /* The last cycle was a READ held by RDY: the 6510 kept latching IRQ/NMI during the stall, */ \
    /* so decide again with the lines as latched in the last stalled cycle (VICE irqdma test). */ \
    /* Current P, as VICE: a stalled CLI takes the IRQ straight away (new I=0), a stalled SEI doesn't */ \
    /* (new I=1). PLP is the exception and re-polls itself with its old P (W65_PLP_STALL_REPOLL). */ \
    STALL_REPOLL(cpu, (cpu)->p); \
    /* Cartridge freeze button: NMI, then Ultimax as the NMI is taken (cart.h). */ \
    { const bool freeze_ = cartFreezeArmed; /* a freeze changes the memory map: no CPU write to see */ \
      cartBoundary(((cpu)->pend & W65_PEND_NMI) != 0); \
      if (__builtin_expect(freeze_, 0)) checkMap(); } \
    kbdInject((cpu)->p); /* typed from the USB console */ \
    if (__builtin_expect(softResetRequest, 0)) menuRebootNow(); \
    /* BASIC start-up banner: only from the KERNAL ROM, once per reset. Programs run their own code at */ \
    /* $E444 in RAM under the KERNAL (Armalyte): calling welcome() there stalled them for 1000s of */ \
    /* cycles and overwrote $0400 behind the RAM cache (flicker, missing scoreboard, 1541 errors). */ \
    if (__builtin_expect((cpu)->pc == 0xE444, 0) && !welcomeShown && (pla & MAP_KERNEL)) { \
      welcomeShown = true; \
      welcome(reuOK, REU_ENABLED, false, false); \
    } \
  } while (0)

// ---- 1. declare the callouts BEFORE including the core ----------------------
static void readRequest(uint8_t bank, uint16_t address);
static void writeData(uint8_t bank, uint16_t address, uint8_t data);
static void internalCycle(uint8_t bank, uint16_t address);
static bool isIRQ();
static bool isNMI();
static bool isReset();

#define W65_NO_CYCLE_COUNT
// Taken branch, same page: no interrupt poll in its last cycle (branch quirk), so no stall re-poll either
// (VICE irqdma test5: re-polling took the IRQ one branch early).
#define W65_BRANCH_NO_REPOLL() (lastReadStalled = false)
// Taken branch: its poll is before cycle 2 (offset). If that read was stalled by RDY, the 6510 kept latching
// IRQ/NMI during the stall (VICE irqdma test5: without this the IRQ was taken one branch late).
#define W65_BRANCH_OFFSET_STALL_REPOLL() STALL_REPOLL(cpu, p)
// PLP with a stalled last cycle (the stack read): an IRQ latched during the stall is judged with I from before
// the PLP, like its normal poll. VICE irqdma test6 (SEI PHP CLI PLP CLI): with the new P, 231 IRQs that real
// C64s take after the PLP were taken 4 cycles late, after the next SEI. Clears lastReadStalled, so the
// boundary hook doesn't re-poll again with the new P.
#define W65_PLP_STALL_REPOLL() STALL_REPOLL(cpu, p)
//#define W65_NMI_IS_EDGE

// The 80 column screen's cycle exact writes of a line (vicFeed.cpp's plan, from its line job at about cycle 44): the
// core queues them itself, looked at after each of its bus ops is queued (w80PlanRun()): while the PIO does it, not
// between a READ's result and the next op (one more test there and the CPU lost a cycle after sprite DMA now and then:
// src/tests/C64/timing/brkdma.s).
extern uint8_t w80PlanN;
void w80PlanRun();              // 6502/m65jit.cpp (after the run loop: its size moves nothing)
static uint8_t fetchResult();   // the test, then readByteResult() (a tail call: nothing more after the result)
#define W65_FETCH_RESPONSE() { \
    uint8_t d = fetchResult(); \
    w65_readDataReceived(cpu, d); \
  }

#define TURBO_W80_LINE_JOBS  // the throttle's wait ends for the 80 column line jobs (the 65816's doesn't run them)
#define TURBO_RD_SLOW turboRdSlow6510  // 6502/m65jit.cpp
#include "turbo.h"  // the page map (rdPage), also used at 1MHz below; turbo (further down)
#include "settings.h"  // JIT_MIN_MHZ
#include "6502/m6502.h"
static w65_t cpu;

// ---- Turbo (speeds above 1MHz, not during disk access): as the 65816's (turbo.h) ----
// The fast interpreter (w65fast.h) runs batches of instructions from the Pico's copies. What it doesn't run
// (interrupts, BRK, decimal mode, I/O read-modify-writes, the unstable undocumented opcodes, JAM) this full core
// runs, one instruction at a time at 1MHz on the bus, exactly as without turbo: its bus callouts above stay as
// they were (checking for turbo in them cost the 1MHz core bus cycles: 686 jiffies, not 679, in the FOR loop
// benchmark), and they read RAM from the Pico's copy, so the pages turbo doesn't write through are right too.
#define W65F_NMOS
#define W65F_THREADED  // threaded dispatch: the 6510 only (SRAM)
#include "65816/w65fast.h"

// The JIT (6502/m65jit.cpp: JIT_MIN_MHZ and up, and MAX; it falls back to w65f_run()). What it needs of this file,
// once: keep this as it is (6502/m65jit_host.h).
#include "6502/m65jit_host.h"
static_assert(WR_SLOW == 0 && WR_CACHE == 1, "m65jit.h's JIT_WR_SLOW, JIT_WR_CACHE");
static bool jitHostRun(w65_t* c, uint32_t budget) { return w65f_run(c, budget); }
static uint32_t __not_in_flash_func(jitHostRd)(uint32_t a, uint32_t cyc) { return f_rd((uint16_t)a, cyc); }
static uint32_t __not_in_flash_func(jitHostWr)(uint32_t a, uint32_t v, uint32_t cyc) { return f_wr((uint16_t)a, (uint8_t)v, cyc); }
static bool jitHostIrqConfirm() { return f_irqConfirm(); }
static bool jitHostExt() { return f_extIrq() || f_extNmi(); }
// This, currentPCForStats() and emulatorRunLoop6510() are pinned where they were before STALL_REPOLL() made w65_exec()
// smaller (src/ld/section_copy_to_ram_text.incl): the 6510 at 1MHz is sensitive to where its code is (678 jiffies).
__attribute__((section(".ovl6510_tail.jitHostGet"))) void jitHostGet(JitHost* h) {
  h->rdPage = rdPage; h->wrPage = wrPage; h->statCycles = &statCycles; h->statBusWrites = &statBusWrites;
  h->run = jitHostRun; h->rd = jitHostRd; h->wr = jitHostWr; h->irqConfirm = jitHostIrqConfirm; h->ext = jitHostExt;
}

extern volatile uint32_t w80TurboRate;    // vicFeed.cpp: not 0 while the 80 column screen shows

// Runs until turbo ends, or the next instruction is for the full core.
static void __not_in_flash_func(run6510Turbo)() {
  boundaryTurbo(!(cpu.p & 0x04));  // turbo on: the map, the throttle, the bus timing; or off
  checkMap();       // the full core may have written $00/$01 or a cart's bank register
  static uint32_t watchTick = 0;
  while (turbo && !reset) {
    if ((++watchTick & 63) == 0) core1Watch();
    // Per batch: the speed can change while running (turbo control, $D031).
    // The 80 column screen showing: jitRun() runs the interpreter in batches that end by its line jobs' trigger.
    const bool jit = TURBO_MHZ == 0 || TURBO_MHZ >= JIT_MIN_MHZ || w80TurboRate;
    const bool more = jit ? jitRun(&cpu, THROTTLE_CYCLES) : w65f_run(&cpu, THROTTLE_CYCLES);
    if (more) statFastBatches++; else statCoreInsns++;
    w65StatPC = cpu.pc;
    boundaryTurbo(!(cpu.p & 0x04));
    if (!more) return;
    cartBoundary(false);
    kbdInject(cpu.p);
    if (__builtin_expect(softResetRequest, 0)) menuRebootNow();
  }
  turbo = false;  // (after a reset too) the next call starts turbo afresh
  w65Turbo = false;
}

// Cycle pacing is the PIO FIFO itself (see emulator.h).

// RAM, ROM and cart reads come from the page map (rdPage, turbo.h), the value with its bus cycle: readFromC64()'s
// decode took long enough at 480MHz that the next bus op was now and then queued too late after a read's result,
// and the C64 lost a cycle (680 jiffies, not 678; as the 65816's readAt1MHz()). I/O, $00/$01 and unmapped areas
// still go through readFromC64().
static inline void readRequest(uint8_t bank, uint16_t address) {
  // BA (RDY) stalls are done by the PIO: it holds a READ until BA is HIGH.
  busSampleNeeded = false; // This READ's result carries the _IRQ/_NMI sample for its cycle.
  const uint8_t* const pg = rdPage[address >> 8];
  if (__builtin_expect(pg != nullptr && (address & 0xFFFE) != 0, 1)) {
    syncReadInject(address, pg[address & 0xFF]);
    return;
  }
  // The CIAs straight to the bus as well: through readFromC64() two I/O reads in a row (code run from CIA registers,
  // VICE cia-int: JSR $DC0C) lost a cycle at every opcode fetched there. $DD00 still goes the long way (IEC).
  if ((address & 0xFE00) == 0xDC00 && (pla & MAP_IO) && (address & 0xFF0F) != 0xDD00) {
    readIOByteRequest(address);
    kbdReadPending = (address & 0xFF0F) == 0xDC01;  // CIA1 port B: keyboard (kbdObserve)
    nmiPulseWatch = (address & 0xFF0F) == 0xDD0D;   // CIA2 ICR: a short _NMI pulse (busAccess.h)
    return;
  }
  readFromC64(address);
}

// A dummy cycle. On the 6510 these are real read cycles: the address goes on the bus (with any
// side effects, e.g. reading $DC0D/$DD0D acks the CIA) and they stall while BA is LOW like any read.
static inline void internalCycle(uint8_t bank, uint16_t address) {
  readRequest(bank, address);
  (void)fetchResult();
}

static inline void writeData(uint8_t bank, uint16_t address, uint8_t data) {
  busSampleNeeded = true;  // A poll after this needs a sample taken at the end of this WRITE's cycle.
  lastReadStalled = false; // Only a READ as the last cycle re-polls.
  writeToC64(address, data);
  if (__builtin_expect(w80PlanN != 0, 0)) w80PlanRun();
  if (address < 2 || (address >> 12) == 0xD) checkMap();  // the 6510 port, I/O (carts): the read map
}

// IRQ/NMI levels the 6510 latched during the last queued bus cycle (see emulator.h).
static inline bool isIRQ() {
  return sampledIRQ();
}

// NMI level: the CPU core detects the HIGH->LOW edge between polls.
static inline bool isNMI() {
  const bool pulse = nmiPulseSeen;  // a short LOW pulse since the last poll (busAccess.h)
  nmiPulseSeen = false;
  return sampledNMI() || pulse || cartNMI;  // the real _NMI, or a bank switched cart's (cart.cpp)
}

static inline bool isReset() {
  return reset;
}

// By names 6502/m65jit.cpp can use (turboRdSlow6510()).
asm(".global cpu6510, f_rdSlow6510\n.set cpu6510, _ZL3cpu\n.thumb_set f_rdSlow6510, _ZL8f_rdSlowtm");
extern "C" __attribute__((noinline, used, section(".ovl6510_tail.fetchResult"))) uint8_t fetchResultBody() {
  if (__builtin_expect(w80PlanN != 0, 0)) w80PlanRun();
  return readByteResult();
}

// A $DD0D read's result comes from icrResult(&cpu) (6502/m65jit.cpp), which may clear cpu.nmi_line; every other read's
// from fetchResultBody(). In assembly, in front of it: with the test in C the compiler made all of w65_exec() differently
// (the 6510 at 1MHz is sensitive to that), so the code above is as it was, at its place. While the PIO does the read.
static uint8_t __attribute__((noinline, naked, section(".ovl6510_icr.gate"))) fetchResult() {
  asm("ldr r3, =nmiPulseWatch\n"
      "ldrb r3, [r3]\n"
      "cbnz r3, 1f\n"
      "b.w fetchResultBody\n"
      "1: ldr r0, =_ZL3cpu\n"
      "b.w icrResult\n"
      ".ltorg");
}

// The PC of the instruction core 0 is running (for core 1's lost-cycle stats). Approximate: no locking.
#ifdef ENABLE_TRACING
__attribute__((section(".ovl6510_tail.currentPCForStats"))) uint16_t currentPCForStats() { return tracePC[(uint8_t)(traceHead - 1) & 63]; }
#else
__attribute__((section(".ovl6510_tail.currentPCForStats"))) uint16_t currentPCForStats() { return 0; }
#endif

#ifdef ENABLE_TRACING
static void dumpTrace() {
  printf("head=%u\n", traceHead);
  for (int i = 0; i < 64; i++) {
    printf("%04x\n", 
      tracePC[(traceHead + i) & 63]
    );
  }
  printf("\n");
}
#endif

// Print n bytes of the RAM cache (every CPU write is mirrored there), so no C64 bus access is made.
// Note: I/O registers aren't in it; $D000-$DFFF shows the RAM underneath.
static void dumpRam(uint16_t from, uint16_t n) {
  for (uint16_t i = 0; i < n; i++) {
    if ((i & 15) == 0) printf("\n%04X:", (uint16_t)(from + i));
    printf(" %02X", ram[(uint16_t)(from + i)]);
  }
  printf("\n");
}

void dumpCore6502() {
  printREUDMAStats();

  // CPU state and memory around where it is, from the RAM cache. Only runs on 't'.
  const uint16_t pc = cpu.pc;
  printf("PC=%04X A=%02X X=%02X Y=%02X S=%02X P=%02X pla=%02X\n", pc, cpu.a, cpu.x, cpu.y, cpu.s, cpu.p, pla);
  printf("vectors (RAM): $0314=%02X%02X $0318=%02X%02X $FFFA=%02X%02X $FFFE=%02X%02X",
    ram[0x315], ram[0x314], ram[0x319], ram[0x318], ram[0xFFFB], ram[0xFFFA], ram[0xFFFF], ram[0xFFFE]);
  printf("\ncode around PC:");
  dumpRam((uint16_t)((pc & 0xFFF0) - 0x20), 0x40);
  printf("zero page:");
  dumpRam(0x0000, 0x100);

#ifdef ENABLE_TRACING
  dumpTrace();
#endif
}

// ---- 4. main loop --------------------------------------------------------------

__attribute__((section(".ovl6510_tail.emulatorRunLoop6510"))) void emulatorRunLoop6510() {
  LOG("Create 6510 processor...\n");

  w65_reset(&cpu);
  buildMap();  // the read map, used at 1MHz too (readRequest)

  LOG("RUN virtual 6510 processor...");

  LOG("started.\n");

  dumpCore = &dumpCore6502;
  cartMapHook = [] { checkMap(); };  // a cart's lines changed (cart.h)
  
  // Resync the PIO with core 0 before the CPU starts: a bus op left in flight by an earlier
  // freeBuses()/ownBuses() (or by the boot-time ROM copies) can leave an extra READ result in the RX
  // FIFO, or fifo4 entries without a result. Either shifts every later read by one and the CPU runs
  // garbage (boot hang with memory full of $20, ~50% of boots).
  {
    extern int bmPioOffsetSM0;
    while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm));
    while (pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);   // idle at PULL: nothing in flight
    uint32_t stale = 0;
    while (!pio_sm_is_rx_fifo_empty(emulatorPIO, sm)) { (void)pio_sm_get(emulatorPIO, sm); stale++; }
    const uint8_t pending = fifo4.count();
    fifo4.clear();
    deferredReadPending = false;
    LOG("PIO resync: %lu stale RX result(s), %u fifo4 entr(ies) discarded.\n", (unsigned long)stale, pending);
  }

  // Always start at a known place for the VIC-II raster (consistency).
  while ((readIOByte(0xD011) & 0x80) == 0); // MSB of raster is > 255.
  while ((readIOByte(0xD011) & 0x80) != 0); // MSB of raster is 0.
  while (readIOByte(0xD012) != 0); // LSB 8 bits of raster is 0.

  // Start with the NMI line as it is now, so a line that is (still) LOW isn't taken as an edge.
  cpu.nmi_line = quiesceCIAs();

  // PHI HIGH ----------                ---------------               ---------------
  //
  // PHI LOW             ---------------               ---------------
  //          PIO RD/WR  tick(), R/W Req   PIO RD/WR     RDY, R REQ        IDLE 
  //
  // NOTE that WRITES proceed regardless of RDY state.

  // ROM read first.  

  waitPHI2High();
  waitPHI2Low();

  extern volatile bool restrictReadWriteSpeed;
  while (true) {

    while (!isReset()) {
      if (__builtin_expect(!restrictReadWriteSpeed, 0)) run6510Turbo();
      if (!w65_exec(&cpu)) break;
    }

    // Exits if RESET or JAM detected.

    if (isReset()) {
      doResetSwitchProcess();
      welcomeShown = false;
      memset(&cpu, 0, sizeof cpu);         // once at startup too
      w65_reset(&cpu);
      cpu.nmi_line = sampledNMI();         // a LOW line isn't an edge
      buildMap();                          // a reset changes the PLA (6510 port, cart lines)
    } else {
      LOG("STOP: PC%04x\n", cpu.pc);
    }
  }

  cleanupEmulator();
}
