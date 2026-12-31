// SPDX-License-Identifier: GPL-3.0-or-later
// Turbo for the virtual 6510 and 65816 (emulator6510.cpp, emulator65816.cpp; included by each: one runs per boot).
#ifndef TURBO_H_
#define TURBO_H_

// ---- Turbo (SuperCPU style) ----
// In turbo the CPU doesn't follow the C64's clock: RAM, ROM and cart reads, opcode fetches and internal cycles
// come straight from the Pico's copies with no bus cycle. Only these use the bus, as on a real SuperCPU:
//  - I/O ($D000-$DFFF with I/O mapped in) and anything not in the read map below: a real 1MHz bus cycle,
//  - writes to C64 RAM: kept in ram[] and, where the SuperCPU optimisation mode mirrors (superCPU.hpp), also
//    written to the real RAM (for the VIC-II) through the PIO's TX FIFO, which is the write buffer: the CPU
//    only waits when it is full.
// _IRQ/_NMI are read straight from the GPIOs. Turbo is off (cycle exact, as before) while
// restrictReadWriteSpeed (superCPU.hpp: $D07A, slowToNormal, disk access, reset).
extern volatile bool restrictReadWriteSpeed;
extern uint8_t romBASIC[8 * 1024];
extern uint8_t romKernal[8 * 1024];
extern uint8_t charROM[4 * 1024];

static bool turbo = false;

// Per 256 byte page of the 64K map (bank 0, the C64's map as the PLA has it now).
// rdPage: where a read comes from, or nullptr for the bus (readFromC64()).
// wrPage: WR_SLOW = writeToC64() (I/O, $FFxx with the REU's $FF00), WR_CACHE = ram[] only (not mirrored in the
// SuperCPU optimisation mode), WR_MIRROR = ram[] + C64 RAM.
enum { WR_SLOW = 0, WR_CACHE = 1, WR_MIRROR = 2 };
static const uint8_t* rdPage[256];
static uint8_t wrPage[256];
static uint8_t mapPla = 0xFF;
static const uint8_t* mapLo = nullptr;
static const uint8_t* mapHi = nullptr;
static MIRROR_MODES mapMirror = MIRROR_ALL_RAM;

// Is C64 RAM page p written through in this SuperCPU optimisation mode (superCPUModes.h)?
static bool mirrored(uint32_t p, MIRROR_MODES m) {
  if (p < 0x02) return m & MIRROR_1ST_TWO_PAGES;
  if (p >= 0x04 && p < 0x08 && (m & MIRROR_BASIC_SCREEN_RAM)) return true;
  if (p < 0x40) return m & MIRROR_VIC_BANK0_NO_21STP;
  if (p < 0x80) return m & MIRROR_VIC_BANK1;
  if (p < 0xC0) return m & MIRROR_VIC_BANK2_GEOS;
  return m & MIRROR_VIC_BANK3;
}

// As readFromC64() / writeToC64() decide per access (emulator.cpp).
// Per 4K, so only what changed is written: programs that bank $01 around every KERNAL call (Chimera-C's
// GETIN loop) rebuilt all 256 pages each time, several C64 cycles at 1MHz: the CPU lost ~24% of its cycles
// and 80 column mode's line jobs came too late.
// (No new state: rdPage[] has each 4K's source in its first page, and wrPage[0] is WR_SLOW only before the first build.)
static void buildMap() {
  const bool all = wrPage[0] == WR_SLOW || mirrorMode != mapMirror;
  mapPla = pla; mapLo = cartLo; mapHi = cartHi; mapMirror = mirrorMode;
  if (all) {
    for (uint32_t p = 0; p < 256; p++) wrPage[p] = mirrored(p, mapMirror) ? WR_MIRROR : WR_CACHE;
    if (REU_ENABLED) wrPage[0xFF] = WR_SLOW;  // $FF00 can start an REU DMA
  }
  for (uint32_t r = 0; r < 16; r++) {
    const uint8_t* const m = ram + (r << 12);
    const uint8_t* rd = nullptr;
    switch (r) {
      case 0x0:
        rd = m;  // $00/$01 (the 6510 port) are checked for in the fast path
        break;
      case 0x1: case 0x2: case 0x3: case 0x4: case 0x5: case 0x6: case 0x7: case 0xC:
        if (pla & MAP_RAM) rd = m;
        break;
      case 0x8: case 0x9:
        if (pla & MAP_CARTLO) rd = cartLo + ((r - 0x8) << 12);
        else if (pla & MAP_RAM) rd = m;
        break;
      case 0xA: case 0xB:
        if (pla & MAP_BASIC) rd = romBASIC + ((r - 0xA) << 12);
        else if (pla & MAP_CARTHI) rd = cartHi + ((r - 0xA) << 12);
        else if (pla & MAP_RAM) rd = m;
        break;
      case 0xD:
        if (pla & MAP_IO) {
          if (wrPage[0xD0] != WR_SLOW) for (uint32_t p = 0xD0; p < 0xE0; p++) wrPage[p] = WR_SLOW;
        } else {
          if (wrPage[0xD0] == WR_SLOW) for (uint32_t p = 0xD0; p < 0xE0; p++) wrPage[p] = mirrored(p, mapMirror) ? WR_MIRROR : WR_CACHE;
          rd = (pla & MAP_CHARROM) ? charROM : m;
        }
        break;
      default:  // $E000-$FFFF
        if (pla & MAP_KERNEL) rd = romKernal + ((r - 0xE) << 12);
        else if (pla & MAP_CARTHI_UMAX) rd = cartHi + ((r - 0xE) << 12);
        else rd = m;
        break;
    }
    if (rd == rdPage[r << 4] && !all) continue;
    for (uint32_t i = 0; i < 16; i++) rdPage[(r << 4) + i] = rd ? rd + (i << 8) : nullptr;
  }
}

// After anything that can change the map: a write to $00/$01 or I/O (bank switched carts, SuperCPU mirror modes).
static inline void checkMap() {
  if (__builtin_expect(pla != mapPla || cartLo != mapLo || cartHi != mapHi || mirrorMode != mapMirror, 0)) buildMap();
}

// The SuperCPU's write buffer has ONE entry: a write waits until the one before is on the bus. The PIO's TX FIFO
// holds more, which let the CPU run several C64 cycles ahead of the bus. So a turbo write first waits for an empty
// FIFO (the write before is then being done by the PIO).
// And for BA HIGH: on sprite 0's first DMA line BA falls during PHI2 of cycle 55, the BA monitor counts its 3 notice
// cycles from 56 and a write in cycle 58 is lost, the VIC-II has the bus (src/tests/C64/timing/spr0wr.s). At 1MHz it
// takes 4 writes in a row to get there. Seen HIGH here, the write is done within 2 cycles: by 57 at the latest.
static inline void turboWriteSlot() {
  while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || !(sio_hw->gpio_in & (1u << BA))) { }
}

// Speed meter (console 'm', emulator.cpp). Counted on core 0, published once per instruction.
static uint32_t statCycles = 0, statBusWrites = 0, statBusReads = 0;
extern volatile uint32_t w65StatCycles, w65StatBusWrites, w65StatBusReads;   // emulator.cpp
extern volatile bool w65Turbo;
extern volatile uint32_t w65StatPC, w65StatFastBatches, w65StatCoreInsns;
static uint32_t statFastBatches = 0, statCoreInsns = 0;

// ---- SuperCPU bus timing in turbo, as VICE (src/scpu64/scpu64cpu.c, GPL-2.0-or-later) ----
// From VICE, the Versatile Commodore Emulator, by Kajtar Zsolt and the VICE team; changed for this board in 2026.
// VICE runs a C64 clock off the 20MHz one (scpu64_clock_inc(): each 20MHz cycle adds the C64 rate to an
// accumulator; past 20000000 a C64 cycle has gone) and stretches the 20MHz CPU on C64 bus accesses:
//  - a mirrored write goes into a ONE entry buffer that completes at the next C64 cycle (+1 if already late in
//    this one); the next mirrored write or I/O access first waits for it, to ~half way into the C64 cycle
//    after (wait_buffer(), scpu64_clock_write_stretch()),
//  - an I/O read / write waits for the buffer, syncs to the C64 clock and costs about a C64 cycle (CIA writes
//    and the REU's $FF00 / command register more) (scpu64_clock_*_stretch_io*()).
// Here that clock and those rules give the stall in CPU cycles, added to statCycles: the throttle then takes the
// time. The CPU's clock is TURBO_MHZ (MAX: as 20MHz): each of its cycles is scpuStep accumulator units. (Waiting on the real bus instead could only stall in whole C64 cycles: back to back mirrored
// writes ended up 1 or 2 cycles apart where VICE's are ~1.5: 69 or 128 jiffies for "mirror everything" in the
// FOR loop benchmark, VICE 84, a real SuperCPU 81.) The accumulator values are VICE's "measured" ones.
#define SCPU_HZ     20000000u
#define SCPU_C64_HZ 985248u              // PAL (VICE: machine_get_cycles_per_second())
#define SCPU_LATE   18000000u            // 0 + SHIFT + 20000000: too late in this C64 cycle
#define SCPU_HALF    9500000u            // 11500000 + SHIFT
#define SCPU_CIA    14800000u            // 16800000 + SHIFT
#define SCPU_LONG   15600000u            // 17600000 + SHIFT
// The fast interpreter passes its batch's cycles at the instruction's start (statCycles has those before the batch);
// its bus accesses are mostly at the instruction's last cycle, ~3 later.
#define SCPU_IN_INSN 3
static uint32_t vClk = 0, vAccu = 0, vTicks = 0;   // the C64 clock; the CPU cycles it has been run to
static uint32_t bufFinish = 0, bufHalf = 0;
static uint32_t scpuStep = SCPU_C64_HZ;             // SCPU_C64_HZ * 20 / MHz

static inline void scpuAdvance(uint32_t batchCycles) {
  const uint32_t now = statCycles + batchCycles;
  const uint64_t acc = (uint64_t)vAccu + (uint64_t)(now - vTicks) * scpuStep;
  vTicks = now;
  vClk += (uint32_t)(acc / SCPU_HZ);
  vAccu = (uint32_t)(acc % SCPU_HZ);
}

// The C64 clock moved on from clk0/accu0 by a stall: the CPU loses that time.
static inline void scpuCharge(uint32_t clk0, uint32_t accu0) {
  const int64_t units = (int64_t)(int32_t)(vClk - clk0) * SCPU_HZ + ((int64_t)vAccu - accu0);  // 1/20M C64 cycle
  if (units <= 0) return;
  const uint32_t ticks = (uint32_t)((units + scpuStep - 1) / scpuStep);
  statCycles += ticks;
  vTicks += ticks;
}

static inline void scpuWaitBuffer() {  // wait_buffer()
  if ((int32_t)(bufFinish - vClk) > 0 || (bufFinish == vClk && bufHalf > vAccu)) {
    vAccu = bufHalf;
    vClk = bufFinish;
  }
}

static void __not_in_flash_func(scpuMirroredWrite)(uint32_t batchCycles) {  // scpu64_clock_write_stretch()
  scpuAdvance(batchCycles);
  const uint32_t c0 = vClk, a0 = vAccu;
  scpuWaitBuffer();
  bufFinish = vClk + 1 + (vAccu >= SCPU_LATE ? 1 : 0);
  bufHalf = SCPU_HALF;
  scpuCharge(c0, a0);
}

static void __not_in_flash_func(scpuIORead)(uint32_t batchCycles) {  // scpu64_clock_read_stretch_io()
  scpuAdvance(batchCycles);
  const uint32_t c0 = vClk, a0 = vAccu;
  scpuWaitBuffer();
  if (vAccu >= SCPU_LATE) vClk++;
  vClk++;
  vAccu = SCPU_HALF;
  scpuCharge(c0, a0);
}

enum { SCPU_IO = 0, SCPU_IO_CIA, SCPU_IO_LONG };
static void __not_in_flash_func(scpuIOWrite)(int kind, uint32_t batchCycles) {  // ..._io_start*() + _io*()
  scpuAdvance(batchCycles);
  const uint32_t c0 = vClk, a0 = vAccu;
  scpuWaitBuffer();
  if (vAccu >= SCPU_LATE) vClk++;
  if (kind == SCPU_IO_CIA) vClk++;
  vAccu = kind == SCPU_IO_CIA ? SCPU_CIA : kind == SCPU_IO_LONG ? SCPU_LONG : SCPU_HALF;
  vClk++;
  scpuCharge(c0, a0);
}

// Turbo was just switched on: the C64 clock starts here, nothing buffered.
extern uint8_t TURBO_MHZ;
static inline void scpuTimingReset() {
  scpuStep = SCPU_C64_HZ * 20u / (TURBO_MHZ ? TURBO_MHZ : 20u);
  vTicks = statCycles;
  bufFinish = vClk;
  bufHalf = 0;
}

// Which turbo bus accesses stretch: the C64's I/O (not the SuperCPU's own registers), and the REU's $FF00.
static inline bool scpuIsIO(uint16_t a) {
  if ((a >> 12) != 0xD || !(pla & MAP_IO)) return false;
  const uint8_t page = a >> 8;
  if (page == 0xD0 && ((a & 0xF0) == 0x70 || (a & 0xF0) == 0xB0)) return false;  // $D07x / $D0Bx: SuperCPU's own
  return page != 0xD2 && page != 0xD3;                                             // $D200-$D3FF: its RAM
}
static inline void scpuWriteTiming(uint16_t a, uint32_t batchCycles) {
  if (a == 0xFF00 && REU_ENABLED) { scpuIOWrite(SCPU_IO_LONG, batchCycles); return; }
  if (!scpuIsIO(a)) return;
  const uint8_t page = a >> 8;
  if (page == 0xDC || page == 0xDD) scpuIOWrite(SCPU_IO_CIA, batchCycles);
  else if (REU_ENABLED && page == 0xDF && (a & 0x1F) == 0x01) scpuIOWrite(SCPU_IO_LONG, batchCycles);  // REU command
  else scpuIOWrite(SCPU_IO, batchCycles);
}


// ---- Throttle: turbo held to TURBO_MHZ (0 = flat out) ----
// The cycles run are compared with the us timer every THROTTLE_CYCLES (~12us at 20MHz) and we wait while ahead.
// Short: a wait pauses whatever runs, and the fast interpreter is faster than 20MHz: at 1000 (~50us) it ran ~26MHz
// and then paused up to ~20us, and timed raster code (Metal Dust's scoreboard split) slipped during play.
// The SuperCPU's bus stalls are charged by its timing model (scpu*()) as cycles. Cycles are the CPU's (exact in
// the fast interpreter too: test_w65fast.c, test_m65fast.c).
#define THROTTLE_CYCLES 256
static uint32_t thrBaseUs = 0, thrBaseCycles = 0;

static inline void throttleRebase() {
  thrBaseUs = timer_hw->timerawl;
  thrBaseCycles = statCycles;
}

extern bool vicRestorePending;   // cart.h
// irqOpen: the CPU would take an IRQ (I clear). The wait ends early for one (or an NMI): held off until the end of
// the wait (up to ~20us with the fast interpreter at ~26MHz in a 20MHz batch), Metal Dust's raster IRQ came late
// and the scoreboard split showed higher up every few seconds. The rest of the wait comes at the next batch end.
static void __not_in_flash_func(throttle)(bool irqOpen) {
  const uint32_t us = (statCycles - thrBaseCycles) / TURBO_MHZ;
  const uint32_t target = thrBaseUs + us;
  const int32_t behind = (int32_t)(timer_hw->timerawl - target);
  if (behind >= 0) {
    // Behind: the SuperCPU timing model (scpu*()) already charges the bus's time, so catch up on what the real
    // bus took on top (it queues, then catches up). Not after a long stall (e.g. a REU DMA): start from now.
    if (behind > 2000) throttleRebase();
    return;
  }
  while ((int32_t)(timer_hw->timerawl - target) < 0) {
    const uint32_t g = sio_hw->gpio_in;
    if (!(g & (1u << _NMI)) || (irqOpen && !(g & (1u << _IRQ)))) return;
#ifdef TURBO_W80_LINE_JOBS
    if (*(volatile bool*)&vicRestorePending) return;   // the boundary check (cart.h): the 80 column line jobs
#endif
  }
  thrBaseUs = target;
  thrBaseCycles += us * TURBO_MHZ;
}

// At every boundary. At 1MHz this must stay tiny: the full core only just keeps up with the bus there, and a
// few dozen more instructions per instruction lost ~14% of the C64's cycles (818 jiffies against 720 in
// the FOR loop benchmark). So the stats (console 'm') and the throttle are turbo only.
static inline void boundaryTurbo(bool irqOpen) {
  const bool t = !restrictReadWriteSpeed;
  if (__builtin_expect(t != turbo, 0)) {
    turbo = t;
    w65Turbo = t;
    if (t) {
      buildMap();
      throttleRebase();
      scpuTimingReset();
    }
  }
  if (turbo) {
    w65StatFastBatches = statFastBatches;
    w65StatCoreInsns = statCoreInsns;
    w65StatCycles = statCycles;
    w65StatBusWrites = statBusWrites;
    w65StatBusReads = statBusReads;
    extern volatile bool turboRestart;  // emulator.cpp: the speed changed ($D031)
    if (__builtin_expect(turboRestart, 0)) {
      turboRestart = false;
      throttleRebase();
      scpuTimingReset();
    }
    if (!TURBO_MHZ) throttleRebase();  // flat out: kept current, so a speed set later (live, over SWD) starts afresh
    else if (statCycles - thrBaseCycles >= THROTTLE_CYCLES) throttle(irqOpen);
  }
}

// ---- The fast interpreter's memory (w65fast.h) ----
// Bank 0 memory as the turbo callouts above see it, without the per-cycle callout machinery.

// The 80 columns showing: before an I/O read or a store to the C64, W80_BUS_GATE() (6502/w80plan.h: w80BusGateBody())
// does a line job that is due (cycle 40 on; its writes from 55), and keeps the bus clear for the side borders' $D016
// pair in 56 and 57. These accesses are what makes code slow (each waits for the bus), so the batches can be sized for
// the rest (vicFeed.cpp: W80_TURBO_RATE). The CPU just loses the time, as to a stall.
extern volatile uint32_t w80TurboRate;
#ifndef W80_BUS_GATE
__attribute__((long_call)) void w80BusGate();   // 6502/m65jit.cpp
#define W80_BUS_GATE() w80BusGate()
__attribute__((long_call)) void w80WriteToC64(uint16_t a, uint8_t v);   // the gate, then writeToC64()
#define W80_WRITE_TO_C64(a, v) w80WriteToC64((a), (v))
#endif
// (Not inlined, and its gate in another file: more code here changed the inlining in the 1MHz core, w65_exec().)
static void __attribute__((noinline)) __not_in_flash_func(turboLineJob)() {
  if (__builtin_expect(*(volatile uint8_t*)&w80TurboRate, 0) && w80TurboRate) W80_BUS_GATE();
}

static uint8_t __attribute__((noinline, used)) __not_in_flash_func(f_rdSlow)(uint16_t a, uint32_t c) {
  statBusReads++;
  turboLineJob();
  if (scpuIsIO(a)) scpuIORead(c + SCPU_IN_INSN);
  busSampleNeeded = false;
  readFromC64(a);
  return readByteResult();
}

// f_rdSlow(), and _NMI after a $DD0D read (turboNmi.h). Each CPU's own, around it from another file: more or less code in
// f_rdSlow() itself changes what the compiler makes of w65_exec().
uint8_t TURBO_RD_SLOW(uint16_t a, uint32_t c);

static inline const uint8_t* f_codePage(uint32_t p) { return rdPage[p]; }

static inline __attribute__((always_inline)) uint8_t f_rd(uint16_t a, uint32_t c) {
  const uint8_t* const pg = rdPage[a >> 8];
  if (__builtin_expect(pg != nullptr && (a & 0xFFFE) != 0, 1)) return pg[a & 0xFF];
  return TURBO_RD_SLOW(a, c);
}

// I/O (or $00/$01, $FFxx with the REU). f_wr() then returns true: the fast loop stops after this instruction,
// so the boundary hook sees any change of speed or mode.
static void __attribute__((noinline)) __not_in_flash_func(f_wrSlow)(uint16_t a, uint8_t v, uint32_t c) {
  statBusWrites++;
  scpuWriteTiming(a, c + SCPU_IN_INSN);
  busSampleNeeded = true;
  turboWriteSlot();
  W80_WRITE_TO_C64(a, v);
  checkMap();
}

// To the C64's RAM too (for the VIC-II), with the SuperCPU's write buffer timing (scpuMirroredWrite()). The
// write itself just queues in the PIO's FIFO. Out of line, so the fast loop's stores stay small.
static void __attribute__((noinline)) __not_in_flash_func(f_wrMirror)(uint16_t a, uint8_t v, uint32_t c) {
  statBusWrites++;
  scpuMirroredWrite(c + SCPU_IN_INSN);
  turboLineJob();
  turboWriteSlot();
  writeByte(a, v);
}

// Inlined everywhere: called, every store cost a call and the registers it clobbers (X ended up on the stack).
static inline __attribute__((always_inline)) bool f_wr(uint16_t a, uint8_t v, uint32_t c) {
  const uint8_t w = wrPage[a >> 8];
  if (__builtin_expect(w != WR_SLOW && (a & 0xFFFE) != 0, 1)) {
    ram[a] = v;
    if (w == WR_MIRROR) f_wrMirror(a, v, c);
    return false;
  }
  f_wrSlow(a, v, c);
  return true;
}

// A read-modify-write of I/O (or $00/$01, unmapped) goes to the full core: its bus cycles have side effects.
static inline bool f_slowRMW(uint16_t a) {
  return rdPage[a >> 8] == nullptr || wrPage[a >> 8] == WR_SLOW || a < 2;
}

#define F_LINES()     (sio_hw->gpio_in)
#define F_IRQ_LOW(g)  (!((g) & (1u << _IRQ)))
#define F_NMI_LOW(g)  (!((g) & (1u << _NMI)))
#define F_NMI_BIT     (1u << _NMI)
static inline bool f_extIrq() { return reuIRQ; }
// An IRQ seen in turbo: still there once the bus has caught up? The CPU runs ahead of the bus: a handler's
// acknowledgement (a $D019 write still in the PIO's queue, a $DC0D read) may not have reached the chip, or the line
// may still be rising, when it gets to CLI or RTI; taken then, the handler runs again for the same IRQ (Metal Dust's
// raster handler does STA $D019 / CLI). Costs a few us per IRQ.
static bool __attribute__((noinline)) __not_in_flash_func(f_irqConfirm)() {
  while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm)) { }
  waitPHI2High(); waitPHI2Low();
  waitPHI2High(); waitPHI2Low();
  return F_IRQ_LOW(F_LINES());
}
static inline bool f_extNmi() { return cartNMI; }
#endif
