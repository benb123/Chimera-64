// SPDX-License-Identifier: GPL-3.0-or-later

// This is the implementation of the w65816 emulator. Thanks Claude...

#include "cart.h"
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "interface/busAccess.h"
#include "emulator.h"
#include "resources.h"
#include "superCPUModes.h"
#include "util/scrn_utils.h"
#include "pio_ba_monitor.pio.h"
#include "psram.h"
#include "REU/reu.h"

// From parent file emulator.cpp
extern void cleanupEmulator();
extern void doResetSwitchProcess();
extern void readFromC64(uint16_t addr);
extern void writeToC64(uint16_t addr, uint8_t val);
extern volatile bool reset;
extern bool reuOK;


//#define ENABLE_TRACING


#ifdef ENABLE_TRACING
  #define TRACE_PC tracePC[traceHead++ & 63] = ((uint32_t)(c)->pbr << 16) | (c)->pc;
  static uint32_t tracePC[64]; 
  static volatile uint8_t traceHead;
#else
  #define TRACE_PC
#endif

// The throttle's wait ends for the boundary check (cart.h: vicRestorePending, the copper's groups): as the 6510's.
#define TURBO_W80_LINE_JOBS
static void w80BusGate816();
#define W80_BUS_GATE() w80BusGate816()
#define W80_WRITE_TO_C64(a, v) { turboLineJob(); writeToC64((a), (v)); }
#define TURBO_RD_SLOW turboRdSlow816
#include "turbo.h"  // turbo: the page map, SuperCPU bus timing, throttle, the fast interpreter's memory

// The 80 column screen (vicFeed.cpp): its planned writes at 1MHz, after each bus op is queued (as the 6510's
// fetchResult() / writeData()), and the $D016 pair. Copies in this overlay (6502/w80plan.h; the 6510's are in its).
#include "6502/w80plan.h"
// Each at the 6510's copy's address (ld/section_copy_to_ram_text.incl): vicFeed.cpp (flash) calls w80PlanRun(),
// w80D016At56() and currentPCForStats() and gets the booted CPU's.
__attribute__((section(".ovl816_at.plan"), noinline)) void w80PlanRun816() { w80PlanRunBody<true>(); }
__attribute__((section(".ovl816_at.d016"), noinline)) void w80D016At56_816(uint32_t op38, uint32_t op40) { w80D016At56Body(op38, op40); }
__attribute__((section(".ovl816_at.pc"), noinline)) uint16_t currentPCForStats816() {   // bank 0's PC, else 0
  const uint32_t p = w65StatPC;
  return p > 0xFFFFu ? 0 : (uint16_t)p;
}
// Where the 6510 makes them: once an op is queued, before its result is waited for (the bus program is then
// busy with that op, and the plan's words queue behind it in its next cycles). The check is a byte load and a branch
// in the 1MHz path: bench 797 (in 775-800 with 80 columns), and 677-681 with them off.
#define W80_PLAN_HOOK() { if (__builtin_expect(w80PlanN != 0, 0)) w80PlanRun816(); }
// Turbo with the 80 columns showing: batches that end by the line jobs' trigger (as m65jit.cpp's jitW80Budget()):
// the cycles to it times w80TurboRate (0: not showing).
#include "vicFeed.h"                                   // W80_TRIGGER_TURBO
extern volatile uint32_t w80TurboRate;
static void __attribute__((noinline)) __not_in_flash_func(w80BusGate816)() { w80BusGateBody(54); }
static void __attribute__((noinline)) __not_in_flash_func(w80CoreGate816)() { if (w80TurboRate && w80PairArmed()) w80BusGateBody(46); }
void __attribute__((noinline)) __not_in_flash_func(w80ReuWrite816)(uint16_t a, uint8_t v) { w80ReuSlotBody([] { w80PlanRun816(); }); writeToC64(a, v); }
void __attribute__((noinline)) __not_in_flash_func(w80ReuRead816)(uint16_t a) {
  if (!deferredReadPending) w80ReuSlotBody([] { w80PlanRun816(); });
  readFromC64(a);
}
static inline uint32_t w80Budget816() {
  const uint32_t k = w80TurboRate;
  if (!k) return THROTTLE_CYCLES;
  if (*(volatile bool*)&vicRestorePending) return 4u;
  uint32_t u = W80_TRIGGER_TURBO + vicCycleWord;       // the trigger's cycle - the cycle, + 63
  if (u >= 63u) u -= 63u;
  const uint32_t b = u > 2u ? u * k : 2u * k;
  return b < THROTTLE_CYCLES ? b : THROTTLE_CYCLES;
}


// The work of the boundary hook beyond the welcome screen: turbo always, at 1MHz only when w65Attention.
// Cleared first, and set again while typed keys are still waiting (buffer full, or interrupts disabled).
static void __not_in_flash_func(boundaryWork)(uint32_t pc24, uint8_t p) {
  w65Attention = false;
  if (turbo) {
    statCoreInsns++;
    w65StatPC = pc24;
    // The copper's groups (vicFeed.cpp, copperDue) and a cart's VIC restore: turbo only (1MHz: w65cyc.h's batches).
    if (__builtin_expect(vicRestorePending, 0)) cartVICRestoreCheck();
  }
  boundaryTurbo(!(p & 0x04));  // I clear
  kbdInject(p);
  if (kbdInjHead != kbdInjTail) w65Attention = true;
  if (__builtin_expect(softResetRequest, 0)) menuRebootNow();
}

// Profiling lost cycles at 1MHz (console 't'): the PC of the instruction and which of its bus cycles core 1 saw
// the PIO idle in. A store per cycle: off normally.
//#define W65_PROFILE_LATE
volatile uint32_t w65ProfWhere = 0;
// Also the gap (Pico clocks, DWT cycle counter) from a read's result arriving to the next bus op being queued:
// the next op has to be in the PIO's FIFO before the next PHI2 HIGH. w65ProfGap[0] for opcode fetches,
// [1] for the other cycles, in buckets of 50 clocks (the last: 750+).
volatile uint32_t w65ProfGap[2][16];
#ifdef W65_PROFILE_LATE
#include "hardware/structs/m33.h"
static uint32_t profPC = 0, profCyc = 0, profReadDoneAt = 0;
static bool profAfterRead = false;
#define PROF_INSN(c) { profPC = (c)->pc; profCyc = 0; }
#define PROF_CYCLE() { \
    if (profAfterRead) { \
      const uint32_t gap = m33_hw->dwt_cyccnt - profReadDoneAt; \
      w65ProfGap[profCyc == 0 ? 0 : 1][gap / 50 < 15 ? gap / 50 : 15]++; \
      profAfterRead = false; \
    } \
    w65ProfWhere = (++profCyc << 16) | profPC; }
#define PROF_READ_DONE() { profReadDoneAt = m33_hw->dwt_cyccnt; profAfterRead = true; }
#else
#define PROF_READ_DONE()
#define PROF_INSN(c)
#define PROF_CYCLE()
#endif

// Instructions the full core ran at 1MHz, by PC (console 't'): w65cyc.h's hand-overs. Filled when profiling.
// Always on: it only costs when the full core runs an instruction, which is rare at 1MHz.
volatile uint32_t w65CorePCs[32][2];  // pc, count (a small open hash)
#if 1
#define PROF_CORE_PC(c) if (!turbo) { const uint32_t pc_ = (c)->pc; uint32_t h_ = (pc_ * 40503u) >> 11; \
    for (int i_ = 0; i_ < 4; i_++, h_++) { volatile uint32_t* e_ = w65CorePCs[h_ & 31]; \
      if (e_[1] == 0) { e_[0] = pc_; e_[1] = 1; break; } if (e_[0] == pc_) { e_[1]++; break; } } }
#else
#define PROF_CORE_PC(c)
#endif

#define W65_BOUNDARY_HOOK(c) \
  do { \
    TRACE_PC \
    PROF_INSN(c) \
    PROF_CORE_PC(c) \
    if (turbo || w65Attention) boundaryWork(((uint32_t)(c)->pbr << 16) | (c)->pc, (c)->p); \
    else if (__builtin_expect(vicRestorePending, 0)) { /* 1MHz (turbo: boundaryWork()) */ \
      /* the PC for vicFeed.cpp's w80SerialPC() (the line jobs paused in the serial routines): set only when the */ \
      /* boundary has work (every line with 80 columns), not per instruction: the 1MHz loop's cost stays as it was */ \
      w65StatPC = ((uint32_t)(c)->pbr << 16) | (c)->pc; \
      cartVICRestoreCheck(); \
    } \
    if ((c)->pc == 0xE444) { \
      welcome(reuOK, REU_ENABLED, true, false); \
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
//#define W65_NMI_IS_EDGE

// Reads are always answered before the core uses the data (readByteResult() blocks), so no volatile.
#define W65_VOL
// A read that went to the bus is collected here; a turbo read was answered in readRequest().
static bool busReadPending = false;
#define W65_FETCH_RESPONSE() \
  { if (busReadPending) { \
      busReadPending = false; \
      W80_PLAN_HOOK() \
      w65_readDataReceived(cpu, readByteResult()); \
      PROF_READ_DONE() \
    } \
  }

#include "65816/w65816.h"
alignas(8) static w65_t cpu;  // (8: its place in .bss, which is sorted by alignment, mustn't change with the code)

// Cycle pacing is the PIO FIFO itself (see emulator.h).

// A bus read at 1MHz. RAM, ROM and cart reads take the read map (the value from our copy, with its bus cycle):
// readFromC64()'s decode took too long for the next bus op to be queued in time after a read's result (PHI1,
// ~200 Pico clocks), so the C64 lost cycles. I/O, $00/$01 and unmapped areas still go through readFromC64().
// The plain I/O chips (VIC-II, SID, colour RAM, CIAs) directly too: readFromC64() was too slow before the KERNAL
// IRQ's CIA reads and JiffyDOS's $DD00 loop. Its special pages stay with it: the SuperCPU registers ($D0B0-$D0BC,
// $D200-$D3FF) and the cart / REU ($DE00-$DFFF).
extern volatile bool diskAccessing;       // superCPU.hpp
extern volatile uint32_t iecLastAccessUs;
extern bool lockAllExtraRegs;
#define W65_IO_FAST 1
static inline void readAt1MHz(uint16_t address) {
  const uint8_t* const pg = rdPage[address >> 8];
  if (__builtin_expect(pg != nullptr && (address & 0xFFFE) != 0, 1)) {
    syncReadInject(address, pg[address & 0xFF]);
    return;
  }
  const uint8_t page = address >> 8;
  // (page & 0xFA) != 0xD2: not $D2/$D3 (the SuperCPU's) nor $D6/$D7 ($D6: the copper's registers and the VDC, d6Read;
  // $D7: the debug cartridge's $D7FF), in one compare.
  if (W65_IO_FAST && (page >> 4) == 0xD && (pla & MAP_IO) && page < 0xDE && (page & 0xFAu) != 0xD2u &&
      (lockAllExtraRegs || page != 0xD0 || (address & 0xF0) != 0xB0)) {
    readIOByteRequest(address);
    if (page == 0xDC) {
      if ((address & 0x0F) == 0x01) kbdReadPending = true;  // CIA1 port B: the keyboard (SHIFT+SHIFT+INST/DEL)
    } else if (page == 0xDD && (address & 0x0F) == 0x00 && diskAccessing) {
      iecLastAccessUs = timer_hw->timerawl;                  // serial bus polling keeps it at 1MHz (superCPU.hpp)
    } else if (page == 0xDD && (address & 0x0F) == 0x0D) {
      nmiPulseWatch = true;                                  // CIA2 ICR: _NMI is let go (icrResult816())
    }
    return;
  }
  readFromC64(address);
}

// ---- The SuperCPU's memory beyond bank 0 (VICE scpu64mem.c) ----
// Bank $01: its own 64KB. Banks $02-$F5: the SuperRAM (a SIMM; bank $N is SIMM offset $N0000, so its first 128KB
// shows only in banks $F6/$F7). Beyond the SIMM, and the ROM banks $F8-$FF (no SuperCPU ROM here), read as the bank
// number and ignore writes. In the PSRAM after the REU's memory (the REU comes first): the largest SIMM size
// (1/4/8/16MB) that fits; bank 1 shares the SIMM's first 64KB (only the $F6 window shows that too). $D200-$D3FF
// are bank 1's, in extraRam[] (bank 0's view of them, emulator.cpp). None of it is on the C64's bus.
static volatile uint8_t* scpuMem = nullptr;  // SIMM offset 0 (bank 1 at offset 0 too)
static uint32_t scpuSimmSize = 0;

static void scpuMemInit() {
  const uint32_t reuBytes = REU_ENABLED ? (uint32_t)getREURamSizeKB() << 10 : 0;
  const uint32_t psram = psramInit(), avail = psram > reuBytes ? psram - reuBytes : 0;
  scpuSimmSize = 0;
  for (uint32_t mb = 16; mb >= 1 && !scpuSimmSize; mb = mb == 1 ? 0 : mb / 2) {
    if (mb != 2 && (mb << 20) <= avail) scpuSimmSize = mb << 20;  // SIMMs: 1, 4, 8, 16MB
  }
  scpuMem = avail >= 0x10000 ? PSRAM + reuBytes : nullptr;
  // What the SuperCPU's ROM leaves in bank 1 for software to size the SuperRAM: $D27C/D the first free page and its
  // bank ($02), $D27E/F the page and bank after the last (a 4MB SIMM: $00/$40; 16MB: $00/$F6). Equal when none.
  const uint8_t top = scpuSimmSize ? (uint8_t)(scpuSimmSize >= (16u << 20) ? 0xF6 : scpuSimmSize >> 16) : 0x02;
  extraRam[0x7C] = 0; extraRam[0x7D] = 0x02; extraRam[0x7E] = 0; extraRam[0x7F] = top;
  LOG("SuperCPU: bank 1 %s, SuperRAM %luMB\n", scpuMem ? "in the PSRAM" : "none (no room after the REU)",
      (unsigned long)(scpuSimmSize >> 20));
}

// Where bank:address is, or nullptr for nothing there.
static inline volatile uint8_t* scpuBankByte(uint8_t bank, uint16_t a) {
  if (bank == 1) {
    if ((a >> 9) == (0xD200 >> 9)) return (volatile uint8_t*)&extraRam[a - 0xD200];
    return scpuMem ? scpuMem + a : nullptr;
  }
  uint32_t off = ((uint32_t)bank << 16) | a;
  if (bank >= 0xF6) {
    if (bank >= 0xF8) return nullptr;
    off &= 0x1FFFF;
  }
  return off < scpuSimmSize ? scpuMem + off : nullptr;
}

// A bus cycle at 1MHz that the C64 can't notice ($0002 is always RAM, and the value is ours).
static inline void scpuQuietCycle(uint8_t v) {
  busSampleNeeded = false;
  syncReadInject(0x0002, v);
}

static void __not_in_flash_func(scpuBankRead)(uint8_t bank, uint16_t a) {
  volatile uint8_t* const p = scpuBankByte(bank, a);
  const uint8_t v = p ? *p : bank;
  if (turbo) { statCycles++; cpu.din = v; return; }
  scpuQuietCycle(v);
  busReadPending = true;
}

static void __not_in_flash_func(scpuBankWrite)(uint8_t bank, uint16_t a, uint8_t v) {
  volatile uint8_t* const p = scpuBankByte(bank, a);
  if (p) *p = v;
  if (turbo) { statCycles++; return; }
  scpuQuietCycle(v);
  (void)readByteResult();
}

static inline void readRequest(uint8_t bank, uint16_t address) {
  if (__builtin_expect(bank != 0, 0)) { scpuBankRead(bank, address); return; }
  if (turbo) {
    statCycles++;
    const uint8_t* const pg = rdPage[address >> 8];
    if (__builtin_expect(pg != nullptr && (address & 0xFFFE) != 0, 1)) {  // not $00/$01 (the 6510 port)
      cpu.din = pg[address & 0xFF];
      return;
    }
    statBusReads++;
    turboLineJob();
    if (scpuIsIO(address)) scpuIORead(0);
  }
  // BA (RDY) stalls are done by the PIO: it holds a READ until BA is HIGH.
  PROF_CYCLE()
  busSampleNeeded = false; // This READ's result carries the _IRQ/_NMI sample for its cycle.
  readAt1MHz(address);
  busReadPending = true;
}

// Internal cycles must still use a bus cycle (there's no cycle counter any more), so do a read like
// the 6510 does. NOTE: the real 65816 marks these VDA=VPA=0, but the C64 still sees a read.
// In turbo they cost nothing.
static inline void internalCycle(uint8_t bank, uint16_t address) {
  if (turbo) { statCycles++; return; }
  PROF_CYCLE()
  busSampleNeeded = false;
  readAt1MHz(address);
  W80_PLAN_HOOK()
  (void)readByteResult();
  PROF_READ_DONE()
}

static inline void writeData(uint8_t bank, uint16_t address, uint8_t data) {
  if (__builtin_expect(bank != 0, 0)) { scpuBankWrite(bank, address, data); return; }
  if (turbo) {
    statCycles++;
    const uint8_t w = wrPage[address >> 8];
    if (__builtin_expect(w != WR_SLOW && (address & 0xFFFE) != 0, 1)) {
      ram[address] = data;
      if (w == WR_MIRROR) {
        statBusWrites++;
        scpuMirroredWrite(0);      // the SuperCPU's write buffer timing
        turboLineJob();
        turboWriteSlot();
        writeByte(address, data);
      }
      return;
    }
    statBusWrites++;
    scpuWriteTiming(address, 0);
    turboLineJob();
    turboWriteSlot();
    writeToC64(address, data);
    checkMap();
    return;
  }
  PROF_CYCLE()
  busSampleNeeded = true;  // A poll after this needs a sample taken at the end of this WRITE's cycle.
  writeToC64(address, data);
  W80_PLAN_HOOK()
  if (address < 2 || (address >> 12) == 0xD) checkMap();  // the 6510 port or I/O (carts): the read map
}

// IRQ level the 6510 would see when polling now (latched at the end of the current cycle).
// Turbo: the line as it is now.
static inline bool isIRQ() {
  // Turbo: a LOW line that would be taken is confirmed once the bus has caught up (f_irqConfirm(), turbo.h).
  if (turbo) return reuIRQ || (!(sio_hw->gpio_in & (1u << _IRQ)) && ((cpu.p & W65_P_I) || f_irqConfirm()));
  return sampledIRQ();
}

// NMI level: the CPU core detects the HIGH->LOW edge between polls.
static inline bool isNMI() {
  const bool n = turbo ? !(sio_hw->gpio_in & (1u << _NMI)) : sampledNMI();
  return n || cartNMI;  // the real _NMI, or a bank switched cart's (cart.cpp)
}

static inline bool isReset() {
  return reset;
}

#ifdef ENABLE_TRACING
static void dumpTrace() {
  printf("head=%u\n", traceHead);
  for (int i = 0; i < 64; i++) {
    printf("%06lX\n", 
      (unsigned long)tracePC[(traceHead + i) & 63]
    );
  }
  printf("\n");
}
#endif

void dumpCore65816() {
#ifdef ENABLE_TRACING
  dumpTrace();
#endif
}


// Long addressing: bank 0 as above, other banks the SuperCPU's memory (no bus cycle).
static inline uint8_t f_rdl(uint32_t a, uint32_t c) {
  const uint8_t bank = (uint8_t)(a >> 16);
  if (!bank) return f_rd((uint16_t)a, c);
  volatile uint8_t* const p = scpuBankByte(bank, (uint16_t)a);
  return p ? *p : bank;
}
static inline bool f_wrl(uint32_t a, uint8_t v, uint32_t c) {
  const uint8_t bank = (uint8_t)(a >> 16);
  if (!bank) return f_wr((uint16_t)a, v, c);
  volatile uint8_t* const p = scpuBankByte(bank, (uint16_t)a);
  if (p) *p = v;
  return false;
}

// ---- 3. the fast interpreter (turbo; its memory hooks are in turbo.h) ----
#define F_DUE() (copperDue && w80TurboRate)   // native mode is slower than the 80 columns' batches allow for
#include "65816/w65fast.h"

// What the native mode interpreter (emulator65816native.cpp) uses of this file's: second names, given in assembly,
// so the compiler doesn't see them and this file's code (the 1MHz core's too: its timing is sensitive) stays as it
// was. A name the compiler has changed is an undefined symbol: the link fails.
#define SHARE(name, as) __asm(".global " #as "\n .set " #as ", " #name)
SHARE(_ZL6rdPage, rdPage816);
SHARE(_ZL6wrPage, wrPage816);
SHARE(_ZL10statCycles, statCycles816);
SHARE(_ZL7scpuMem, scpuMem816);
SHARE(_ZL12scpuSimmSize, scpuSimmSize816);
SHARE(_ZL3cpu, cpu816);
SHARE(_ZL5f_rdlmm, f_rdl816);
SHARE(_ZL5f_wrlmhm, f_wrl816);
SHARE(_ZL12f_irqConfirmv, f_irqConfirm816);
__attribute__((section(".ovl816_native.general"), noinline)) bool w65fnGeneral816(uint32_t budget) { return w65fn_run(&cpu, budget); }

// ---- 3b. the cycle exact interpreter at 1MHz (w65cyc.h) ----
// The same 1MHz callouts as the full core (read map, IRQ/NMI samples, profiling).
// A $DD0D read's result: bit 7 set, CIA 2 lets _NMI go (w65cyc.h's RD_ACK()).
#define C_RD_NMI_ACK 0x100u
static uint32_t __attribute__((noinline)) __not_in_flash_func(icrResult816)() {
  nmiPulseWatch = false;
  const uint32_t v = readByteResult();
  return v & 0x80 ? v | C_RD_NMI_ACK : v;
}
#include "turboNmi.h"
uint8_t __attribute__((noinline)) __not_in_flash_func(turboRdSlow816)(uint16_t a, uint32_t c) { return turboNmiAfter(a, f_rdSlow(a, c), &cpu.nmi_line); }

static inline uint32_t C_RD(uint16_t a) {
  PROF_CYCLE()
  busSampleNeeded = false;
  readAt1MHz(a);
  W80_PLAN_HOOK()
  if (__builtin_expect(nmiPulseWatch, 0)) return icrResult816();
  const uint8_t v = readByteResult();
  PROF_READ_DONE()
  return v;
}
static inline void C_WR(uint16_t a, uint8_t v) { writeData(0, a, v); }
static inline void C_IO(uint16_t a) { internalCycle(0, a); }
static inline bool C_IRQ() { return isIRQ(); }
static inline bool C_NMI() { return isNMI(); }
static inline int C_PEEK(uint16_t a) {
  const uint8_t* const pg = rdPage[a >> 8];
  return (pg != nullptr && (a & 0xFFFE) != 0) ? pg[a & 0xFF] : -1;
}
// The full core's boundary hook has work: a reset, typed keys, a speed change, a reboot, the welcome screen.
// (vicRestorePending: the copper's group or a cart's VIC restore due: the full core's hook takes it.)
static inline bool C_STOP(uint16_t pc) { return w65Attention || vicRestorePending || reset || pc == 0xE444; }
#ifdef W65_PROFILE_LATE
#define C_INSN(pc) { profPC = (pc); profCyc = 0; }
#else
#define C_INSN(pc)
#endif
volatile uint32_t w65IrqCount = 0, w65NmiCount = 0;  // interrupts taken at 1MHz (console 't')
#define C_INTR(nmi) { if (nmi) w65NmiCount++; else w65IrqCount++; }

#include "65816/w65cyc.h"

// ---- 4. main loop --------------------------------------------------------------

void __not_in_flash_func(emulatorRunLoop65816)() {
  LOG("Create 65816 processor...\n");

  w65_reset(&cpu);
  buildMap();  // the read map is used at 1MHz too (readAt1MHz)
  scpuMemInit();
#ifdef W65_PROFILE_LATE
  m33_hw->demcr |= M33_DEMCR_TRCENA_BITS;           // the DWT cycle counter for the gap profile
  m33_hw->dwt_ctrl |= M33_DWT_CTRL_CYCCNTENA_BITS;
#endif

  LOG("RUN virtual 65816 processor...");

  LOG("started.\n");

  dumpCore = &dumpCore65816;
  cartMapHook = [] { checkMap(); };  // a cart's lines changed (cart.h)
  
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

  while (true) {

    // In turbo the fast interpreter runs batches of instructions; the full core runs whatever it stops at.
    // Between batches: the boundary hook's work (speed changes and the throttle, SHIFT+SHIFT+INST/DEL).
    uint32_t watchTick = 0;
    while (!isReset()) {
      if (__builtin_expect((++watchTick & 63) == 0 || !turbo, 0)) core1Watch();  // 1MHz batches are long
      if (turbo) {
        if (w65f_run(&cpu, w80Budget816())) {
          statFastBatches++;
          // Tripwire: core 0's interrupts must stay masked (a breakpoint: with no debugger, a recorded HardFault).
          // With it, 40 of 40 reboots were clean; without it, a core 0 HardFault (SP 32 bytes off after the
          // balanced scpuMirroredWrite()) came within a few: layout sensitive, cause not found (see git log).
          { uint32_t pm_; __asm volatile("mrs %0, primask" : "=r"(pm_)); if (!pm_) __asm volatile("bkpt #3"); }
          w65StatPC = cpu.pc;
          boundaryTurbo(!(cpu.p & W65_P_I));
          if (__builtin_expect(vicRestorePending, 0)) cartVICRestoreCheck();   // (boundaryWork()'s, per batch)
          kbdInject(cpu.p);
          if (__builtin_expect(softResetRequest, 0)) menuRebootNow();
          continue;
        }
      } else if (w65c_run(&cpu, 100000)) {
        // 1MHz: cycle exact, the full core only for what w65cyc.h stops at. Long batches: leaving and
        // re-entering w65c_run() (registers saved and restored, its checks) took long enough to miss a bus
        // cycle now and then (~1 in 3500), which flipped bits in JiffyDOS transfers. Everything that has
        // to end a batch does so from inside (C_STOP(): reset, typed keys, a speed change).
        continue;
      }
      if (cpu.poll && turbo) w65IrqCount++;  // the full core takes an interrupt in turbo (console 't')
      if (turbo) w80CoreGate816();
      if (!w65_exec(&cpu)) break;  // STP
    }

    // Exits if RESET or STP detected.

    if (isReset()) {
      doResetSwitchProcess();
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