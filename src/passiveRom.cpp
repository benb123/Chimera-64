// SPDX-License-Identifier: GPL-3.0-or-later
// Passive mode with replaced ROMs: core 1's bus service and core 0's shadow 6510 (passiveRom.h). Linked into the CPU overlay's region
// (.ovlpassive, ld/section_copy_to_ram_text.incl: passive mode runs no virtual CPU), copied there by
// passiveRomSetup(). Its variables are in the overlay too (LATE: zeroed by the copy); it has no other data: nothing else in SRAM moves.
// Last in CMakeLists.txt: an inline function shared with other files is kept from theirs, not this overlay copy.
//
// Two layers:
//  - The bus service (busNext(), core 1 and nothing else: an answer is due ~120ns after the address; the shadow's
//    work between two instructions is longer than the gap between cycles): a read of a replaced bank is answered with the ROM's byte (the PIO has already pulled _GAME
//    LOW from its bank table), the REU's registers as in plain passive mode. The cycle goes in a ring.
//  - The shadow 6510 (m6502.h, core 0 between console polls) runs on the ring a cycle or so behind, as src/6502/test_shadow.c: it follows the real 6510 and knows
//    its port, so it keeps the bank table (bankRom[] and the PIO's instructions 0-7) right. Lost (a cycle it
//    didn't expect, after trying the interrupt decision the other way): no ROM replaced until it finds its feet
//    again (an interrupt's entry, or a reset: the port is all inputs then, every ROM banked in).

#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/structs/sio.h"
#include "interface/PicoHardware.h"
#include "REU/reu.h"
#include "util/scrn_utils.h"
#include "passiveRom.h"
#include "passiveRomShared.h"

#define LATE(name) __attribute__((section(".ovlpassive_vars." #name))) name

extern uint8_t ram[64 * 1024];                // resources.cpp: the RAM cache (no virtual CPU in passive mode)
extern volatile int16_t debugCartExit;        // emulator.cpp: a test program's result ($D7FF, '!exit')

PassiveRomShared LATE(passiveRomShared);
#define SH passiveRomShared
#define ST passiveRomShared.stats

#define PIO_ROM pio2_hw
#define RX_EMPTY (1u << (PIO_FSTAT_RXEMPTY_LSB + 0))
#define TX_EMPTY (1u << (PIO_FSTAT_TXEMPTY_LSB + 0))

// ---- The bus service (core 1) ----
// The sniffer's sample (in pins from RD, GPIO 19): bit 0 RD (HIGH = read), 2 _IRQ, 3 _NMI, 5-12 D0-D7, 13-28 A0-A15.
enum { CY_W = 1, CY_IRQ = 2, CY_NMI = 4, CY_SKIP = 8 };   // CY_SKIP: the shadow's, a stall duplicate
struct Cyc { uint16_t addr; uint8_t data; uint8_t flags; };
#define RING 16384u                           // 16ms: the shadow (core 0) is held up while the console prints (UART)
static Cyc LATE(ring)[RING];
static volatile uint32_t LATE(ringHead);     // cycles produced (core 1)
static volatile uint32_t LATE(portWriteEnd); // core 1: one past the last write to $00/$01
static volatile uint32_t LATE(portDoneEnd);  // core 0: one past the last $00/$01 write the shadow has applied
static uint32_t LATE(pos);                   // the shadow's next ring cycle (core 0)

// SHIFT+SHIFT+INST/DEL (as emulator.cpp's kbdObserveReal(), from the bus): core 1 records the program's own keyboard
// scans (the row selected through $DC00/$DC02, the keys from the $DC01 read), core 0 checks them.
static volatile uint8_t LATE(kbdPortA);
static volatile uint8_t LATE(kbdDDRA);
static volatile uint8_t LATE(kbdRows)[8];    // keys held per row (bit set = held), from the last scan of that row
static volatile uint8_t LATE(kbdSeen);       // rows seen since core 0 last checked
static inline void kbdScan(uint8_t portB) {
  const uint8_t rows = (uint8_t)~(kbdPortA | (uint8_t)~kbdDDRA);   // driven LOW: outputs that are 0
  if (rows == 0 || (rows & (rows - 1))) return;                     // none, or more than one row
  kbdRows[__builtin_ctz(rows)] = (uint8_t)~portB;
  kbdSeen |= rows;
}

static inline uint32_t popSample() {
  while (PIO_ROM->fstat & RX_EMPTY) tight_loop_contents();
  return PIO_ROM->rxf[0];
}
static inline uint8_t lines(uint32_t v) { return (uint8_t)(((v & 4) ? 0 : CY_IRQ) | ((v & 8) ? 0 : CY_NMI)); }
static inline bool io2Low() {                // _IO2 follows the address decode: polled a little (as getBusTx())
  for (int i = 0; i < 32; i++) if (!(sio_hw->gpio_in & (1u << _IO2))) return true;
  return false;
}

// Answer a read (pio_sniff_rom's OSR: pins | pindirs << 9). Taken: -1. Too late: the sniffer's end of cycle sample
// (the read went ahead without us: for a replaced bank the 6510 got nothing, _GAME being LOW).
static inline int64_t answer(uint32_t word) {
  if (!((SH.okPCs >> PIO_ROM->sm[0].addr) & 1)) return popSample();   // past the PULL already
  PIO_ROM->txf[0] = word;
  while (true) {
    if (!(PIO_ROM->fstat & RX_EMPTY)) return PIO_ROM->rxf[0];        // it passed the PULL first (the stale answer
    if (PIO_ROM->fstat & TX_EMPTY) return -1;                         // is dropped by its next 'pull noblock')
  }
}

// ---- The bank table ----
// Which image answers each 8KB bank, from the port's map (LORAM, HIRAM) and the emulated cart's mode, as the PLA
// (resources.cpp PLA[]): KERNAL with HIRAM; 8K and 16K carts ROML at $8000 with LORAM and HIRAM; ROMH at $A000 with
// HIRAM in 16K mode, else BASIC with LORAM and HIRAM. Only reads that would otherwise see ROM, RAM or nothing can be
// ours (Ultimax: nothing else drives the bus then); not 16K mode's RAM at $D000 with $01 = x01 (the character ROM
// shows there instead). The map unknown (the shadow lost): nothing replaced (the C64's own ROMs, no cart).
// Core 0 (the shadow) writes it; core 1 only for Simons' BASIC's switch (a port write and a $DExx access at the
// same moment could leave bank 5 stale until the next change). Core 1 applying the map itself made answers late:
// it waited on the work when the next address came (~1 read in 2000 lost, the C64 crashed).
// The order matters (core 1 answers from bankRom[] what the PIO, a moment before, decided from its table): a bank
// coming in gets its image before the PIO's instruction; one going out loses its instruction first and its image only
// a bus cycle later. (Cleared at once, a read the PIO had already given to us, _GAME LOW, went unanswered: the C64
// read open bus, e.g. the Chimera cart's next opcode after its STA $01.) Core 1 (Simons' BASIC) is the answerer
// itself: no wait.
static void applyBanks() {
  const bool known = SH.mapKnown;
  const uint8_t m = SH.mapM, mode = SH.cartMode;
  const bool lo = known && (m & 1), hi = known && (m & 2);
  const uint8_t* want[8] = {};
  want[7] = hi ? SH.kernal : nullptr;
  want[4] = mode && lo && hi ? SH.cartLo : nullptr;
  want[5] = mode == 16 ? (hi ? SH.cartHi : nullptr) : (lo && hi ? SH.basic : nullptr);
  static const uint8_t banks[3] = { 4, 5, 7 };
  bool changed = false, out = false;
  for (const uint8_t b : banks) {
    const uint8_t* rom = want[b];
    if (SH.bankRom[b] == rom) continue;
    changed = true;
    if (rom) { SH.bankRom[b] = rom; PIO_ROM->instr_mem[b] = SH.setGame; }
    else { PIO_ROM->instr_mem[b] = SH.jmpDecided; out = true; }
  }
  if (!changed) return;
  ST.mapChanges++;
  if (!out) return;
  if (get_core_num() == 0) busy_wait_at_least_cycles(600);    // > a bus cycle (480MHz)
  for (const uint8_t b : banks) if (!want[b]) SH.bankRom[b] = nullptr;
}
// Core 0: the C64's own KERNAL (its copy) served, or the chip again, for typing (passiveRomBoot.cpp).
void passiveRomServeOwnKernal(bool on) {
  SH.kernal = on ? SH.ownKernal : nullptr;
  applyBanks();
}
static inline void cartModeSet(uint8_t mode) {     // Simons' BASIC (core 1, just after the $DExx access)
  if (SH.cartMode == mode) return;
  SH.cartMode = mode;
  ST.cartSwitches++;
  applyBanks();
}
// The I/O area is visible (a $DExx access reaches the cart): CHAREN and LORAM or HIRAM. Unknown: assume so.
static inline bool ioVisible() { const uint8_t m = SH.mapM; return !SH.mapKnown || ((m & 4) && (m & 3)); }

// The typing routine stored its key (passiveRomShared.h): the next one in its LDA #, or the hook out.
static inline void keyStored() {
  uint8_t* const k = (uint8_t*)SH.kernal;
  const uint8_t t = (uint8_t)(SH.keyTail + 1);
  SH.keyTail = t;
  SH.keysTyped++;
  if (t == SH.keyHead) {
    k[KEY_HOOK_HI] = 0x03;                                    // JMP ($0314) again
    SH.keyArmed = false;
  } else {
    const uint8_t ch = SH.keyQ[t];
    k[KEY_IMM] = ch;
    SH.keyCur = ch;
  }
}

// One bus cycle: core 1 does nothing else, so it is always waiting when the sniffer's address comes.
static inline void busNext() {
  const uint32_t head = ringHead;
  Cyc& c = ring[head % RING];
  const uint32_t v = popSample();
  if (!(sio_hw->gpio_in & (1u << _RST))) {
    SH.resetSeen = true;
    if (SH.simons) cartModeSet(16);                          // the cart's power-on (reset) state
  }
  const uint16_t a = (uint16_t)(v >> 13);
  c.addr = a;
  if (v & 1) {                                                // READ
    const uint8_t* rom = SH.bankRom[a >> 13];
    if (rom) {
      const uint8_t b = rom[a & 0x1FFF];
      const int64_t r = answer((uint32_t)(b << 1) | (0x1FFu << 9));
      if (r < 0) { c.data = b; c.flags = lines(v); ST.romReads++; }
      else { c.data = (uint8_t)(r >> 5); c.flags = lines((uint32_t)r); ST.romLate++; }
      if (portDoneEnd < portWriteEnd) {                       // the shadow hadn't applied a port write yet
        ST.portRace++;
        SH.raceAt = head;
        SH.raceLag = head - pos;
      }
    } else if ((a >> 8) == 0xDF && SH.reu && io2Low()) {      // the REU's registers (as main_passive.cpp)
      const uint8_t b = preReadREURegister((uint8_t)a);
      const int64_t r = answer((uint32_t)(b << 1) | (0x1FEu << 9));
      if (r < 0) { postReadREURegister((uint8_t)a); c.data = b; c.flags = lines(v); ST.reuReads++; }
      else { c.data = (uint8_t)(r >> 5); c.flags = lines((uint32_t)r); ST.reuLate++; }
    } else {
      const uint32_t r = popSample();
      c.data = (uint8_t)(r >> 5);
      c.flags = lines(r);
      if ((a & 0xFF0F) == 0xDC01) kbdScan(c.data);           // CIA 1 port B: a keyboard scan
      else if ((a >> 8) == 0xDE && SH.simons && ioVisible()) cartModeSet(8);
    }
    if (a == 0xE444 && SH.welcomePending) {                   // the KERNAL's banner: ours too (once)
      SH.welcomePending = false;
      welcome(SH.reuOK, SH.reu, false, true);
    }
  } else {                                                    // WRITE
    const bool reuReg = (a >> 8) == 0xDF && SH.reu && io2Low();   // (while PHI2 is HIGH: before the data sample)
    const uint32_t r = popSample();
    c.data = (uint8_t)(r >> 5);
    c.flags = (uint8_t)(CY_W | lines(r));
    if (reuReg) { ST.reuWrites++; writeREURegister((uint8_t)a, c.data); }
    else if (a == 0xFF00 && SH.reu) reuFF00Decode();
    else if (a <= 1) portWriteEnd = head + 1;
    else if ((a & 0xFF0F) == 0xDC00) kbdPortA = c.data;     // CIA 1 port A: the keyboard's rows
    else if ((a & 0xFF0F) == 0xDC02) kbdDDRA = c.data;
    else if ((a >> 8) == 0xDE && SH.simons && ioVisible()) cartModeSet(16);
    else if (SH.keyArmed && (uint16_t)(a - 0x277u) < 10u && c.data == SH.keyCur) keyStored();
    else if (a == 0xD7FF) debugCartExit = c.data;             // VICE debug cartridge: a test's result
    ram[a] = c.data;                                          // the 6510's writes: the console's screen ('v')
  }
  __dmb();
  ringHead = head + 1;
}

void passiveRomCore1() {
  SH.resetSeen = true;                           // (passive mode starts with the C64 held in reset)
  // The reset's map (the port all inputs) in the bank table before the 6510 starts: the KERNAL looks for a cart's
  // CBM80 at $8004 within a few cycles, before the shadow (core 0, printing the log then) has caught up.
  SH.mapKnown = true;
  SH.mapM = 7;
  applyBanks();
  while (true) busNext();
}

// ---- The shadow's view of the ring (core 0) ----
// Waiting for a cycle past the end of its time (the C64 off or held, or cycles only trickling in): the shadow puts
// the instruction back and returns to the console (it is done again next time).
static bool LATE(stalled);
static Cyc LATE(stallCyc);
static uint32_t LATE(sliceStart);
static uint32_t LATE(sliceUs);
static inline const Cyc& cycleAt(uint32_t i) {
  if (i < ringHead) return ring[i % RING];
  if (stalled) return stallCyc;
  while (i >= ringHead) {
    if (timer_hw->timerawl - sliceStart > sliceUs) {
      stalled = true;
      stallCyc = Cyc{ 0xFFFF, 0, CY_W };                     // matches nothing the shadow wants: lost
      return stallCyc;
    }
  }
  __dmb();
  return ring[i % RING];
}

// ---- The shadow ----
enum { SEARCH, FOLLOW, RESET_WAIT };
static int LATE(mode);
static uint8_t LATE(shDdr);
static uint8_t LATE(shData);
static bool LATE(ddrKnown);
static bool LATE(dataKnown);
// The registers' taint (unknown values).
static bool LATE(tA);
static bool LATE(tX);
static bool LATE(tY);
static bool LATE(lost);
static bool LATE(readTaint);
static bool LATE(atOpcode);
static uint8_t LATE(opcode);
static int LATE(fixReg);
static uint8_t LATE(fixVal);
static const Cyc* LATE(shLast);

static void readRequest(uint8_t bank, uint16_t address);
static void writeData(uint8_t bank, uint16_t address, uint8_t data);
static void internalCycle(uint8_t bank, uint16_t address);
static bool isIRQ();
static bool isNMI();
static bool isReset();
#define W65_REAL_DUMMY_READS
#include "6502/m6502.h"
static w65_t LATE(shadow);

static inline uint8_t mapBits(uint8_t ddr, uint8_t data) { return (uint8_t)(((data & ddr) | (uint8_t)~ddr) & 7); }
// The shadow's port: the bank table (core 0).
static inline void portChanged() {
  const bool known = ddrKnown && dataKnown;
  const uint8_t m = mapBits(shDdr, shData);
  if (known == SH.mapKnown && m == SH.mapM) return;
  SH.mapKnown = known;
  SH.mapM = m;
  applyBanks();
}

static uint8_t portRead(uint16_t a) {
  if (a == 0) return ddrKnown ? shDdr : 0x2F;
  const uint8_t ddr = ddrKnown ? shDdr : 0x2F, data = dataKnown ? shData : 0x37;
  return (uint8_t)((data & ddr) | (0x17 & ~ddr));
}
static inline bool portKnown(uint16_t a) { return a == 0 ? ddrKnown : ddrKnown && dataKnown; }

// The port unknown (lost, then $01 rewritten from itself: the stock KERNAL's IRQ does that every time, so it never
// comes back), but an interrupt's vector just read as the KERNAL's own: HIRAM is 1. Where only the KERNAL can be
// replaced (the C64's own served for typing: no BASIC or cart images) that is all the bank table needs: the port
// taken as the KERNAL leaves it ($2F / $37), known from here (the IRQ's rewrite of $01 then is too).
static void vectorSeen(uint8_t lo, uint8_t hi, uint16_t vectorAddr) {
  if ((ddrKnown && dataKnown) || !SH.ownKernal || SH.basic || SH.cartLo || SH.cartHi) return;
  const uint8_t* const k = SH.ownKernal;
  if (lo != k[vectorAddr & 0x1FFF] || hi != k[(vectorAddr + 1) & 0x1FFF]) return;
  shDdr = 0x2F; shData = 0x37;
  ddrKnown = dataKnown = true;
  portChanged();
  ST.portLearned++;
}
static uint8_t LATE(vecLo);                     // the data of the last read of $FFFA / $FFFE (readRequest())

// The shadow's first mismatch in the instruction: the ring index.
static uint32_t LATE(lostAt);
static inline void mismatch() { if (!lost) { lost = true; lostAt = pos - 1; } }
static inline const Cyc& nextCycle() {
  while (cycleAt(pos).flags & CY_SKIP) pos++;
  return cycleAt(pos++);
}
// A read's data: the next cycle's if that reads the same address (a VIC-II stall's duplicate holds what the 6510
// latched, the first copy whatever the bus had as the stall began; two real reads of one address agree anyway).
static inline uint8_t readData(const Cyc& c) {
  const Cyc& d = cycleAt(pos);                     // (skipped or not: a dropped duplicate still has the data)
  return (!(d.flags & CY_W) && d.addr == c.addr && !stalled) ? d.data : c.data;
}
// A read's address now and then comes wrong (seen: a dummy read at the fixed up page, just after a stall: the
// VIC-II still on the address bus?). One per instruction is let go if it isn't a stall duplicate (the address of
// the read before) and the rest of the instruction agrees.
static bool LATE(glitched);
// The port learned from the bus: A as read from $01 ($01's output bits, DDR known), stored to memory (PHA, STA ...)
// shows it. E.g. "LDA $01 / PHA" in an IRQ handler, "LDA $01 / STA save": after a loss, or a KERNAL IRQ's
// "LDA $01 / ORA #$20 / STA $01" (tainted), the port's value comes back from there.
static bool LATE(lastRead01);                // the instruction's data read was of $01
static bool LATE(aFromPort);                 // A holds what was read from $01 (aPortVal while it does)
static uint8_t LATE(aPortVal);
static void readRequest(uint8_t bank, uint16_t a) {
  (void)bank;
  const Cyc& c = nextCycle();
  shLast = &c;
  if (c.flags & CY_W) mismatch();
  else if (c.addr != a) {
    uint32_t p = pos - 2;
    while (p > 0 && (cycleAt(p).flags & CY_SKIP)) p--;
    const Cyc& prev = ring[p % RING];
    if (glitched || (!(prev.flags & CY_W) && prev.addr == c.addr)) mismatch();
    else glitched = true;
  }
  shadow.din = a <= 1 ? portRead(a) : readData(c);
  if (a == 0xFFFA || a == 0xFFFE) vecLo = shadow.din;
  else if ((a == 0xFFFB || a == 0xFFFF) && !lost) vectorSeen(vecLo, shadow.din, (uint16_t)(a - 1));
  if (atOpcode) { opcode = shadow.din; atOpcode = false; readTaint = false; }
  else { readTaint = a <= 1 && !portKnown(a); lastRead01 = a == 1; }
}
__attribute__((unused)) static void internalCycle(uint8_t bank, uint16_t a) { readRequest(bank, a); }
static bool isIRQ() { return shLast && (shLast->flags & CY_IRQ); }
static bool isNMI() { return shLast && (shLast->flags & CY_NMI); }
static bool isReset() { return false; }

static bool isRMW(uint8_t op) {
  const uint8_t lo = op & 0x1F, row = op >> 5;
  if (row == 4 || row == 5) return false;
  return lo == 0x06 || lo == 0x0E || lo == 0x16 || lo == 0x1E || lo == 0x03 || lo == 0x07 || lo == 0x0F ||
         lo == 0x13 || lo == 0x17 || lo == 0x1B || lo == 0x1F;
}
// The register a store's data came from: 1 A, 2 X, 3 Y, 0 none, -1 several.
static int storeSource(uint8_t op) {
  switch (op) {
    case 0x81: case 0x85: case 0x8D: case 0x91: case 0x95: case 0x99: case 0x9D: case 0x48: return 1;
    case 0x86: case 0x8E: case 0x96: return 2;
    case 0x84: case 0x8C: case 0x94: return 3;
    case 0x83: case 0x87: case 0x8F: case 0x97: case 0x93: case 0x9F: case 0x9B: case 0x9C: case 0x9E: return -1;
  }
  return 0;
}
// A port write's map goes in the bank table before the write's cycle comes: the shadow, caught up, waits for it
// while the next instruction's fetch follows straight after (a ROM read answered from the old map otherwise).
static inline void mapAhead(bool known, uint8_t m) {
  if (known == SH.mapKnown && m == SH.mapM) return;
  SH.mapKnown = known;
  SH.mapM = m;
  applyBanks();
}
static void writeData(uint8_t bank, uint16_t a, uint8_t d) {
  (void)bank;
  const int src = storeSource(opcode);
  const bool taint = src == 1 ? tA : src == 2 ? tX : src == 3 ? tY : src < 0 ? (tA || tX || tY) :
                     isRMW(opcode) ? readTaint : false;
  const bool ahead = a <= 1 && !lost;
  if (ahead) {
    if (a == 0) mapAhead(ddrKnown && dataKnown && !taint, mapBits(d, shData));
    else mapAhead(ddrKnown && !taint, mapBits(shDdr, d));
    if (pos + 1 > portDoneEnd) portDoneEnd = pos + 1;     // (the write's cycle will be at pos)
  }
  const Cyc& c = nextCycle();
  shLast = &c;
  // (Stalled: the write is still to come, its map stays.)
  if (!(c.flags & CY_W) || c.addr != a) { mismatch(); if (ahead && !stalled) portChanged(); return; }
  if (lost) { if (ahead) portChanged(); return; }
  if (a > 1) {
    if (src == 1 && aFromPort && ddrKnown && !dataKnown) {
      shData = (uint8_t)((shData & ~shDdr) | (c.data & shDdr));
      dataKnown = true;
      portChanged();
      ST.portLearned++;
    }
    if (c.data != d) {
      if (taint && src > 0) { fixReg = src; fixVal = c.data; }
      else if (!taint) mismatch();
    }
    return;
  }
  if (a == 0) { shDdr = d; ddrKnown = !taint; } else { shData = d; dataKnown = !taint; }
  portChanged();                                  // the bank table, before the next read
  if (pos > portDoneEnd) portDoneEnd = pos;
  ST.portWrites++;
}

static void taintAfter(uint8_t op) {
  const uint8_t lo = op & 0x1F, row = op >> 5;
  const bool r = readTaint;
  switch (op) {
    case 0xAA: tX = tA; return;   case 0xA8: tY = tA; return;
    case 0x8A: tA = tX; return;   case 0x98: tA = tY; return;
    case 0xBA: tX = false; return;
    case 0x68: tA = r; return;
    case 0xAB: tA = tX = false; return;
    case 0xBB: tA = tX = r; return;
    case 0xCB: tX = tA || tX; return;
    case 0x8B: tA = tA || tX; return;
  }
  if (row == 5) {
    if (lo == 0x00 || lo == 0x04 || lo == 0x0C || lo == 0x14 || lo == 0x1C) { tY = r; return; }
    if (lo == 0x02 || lo == 0x06 || lo == 0x0E || lo == 0x16 || lo == 0x1E) { tX = r; return; }
    if (lo == 0x03 || lo == 0x07 || lo == 0x0F || lo == 0x13 || lo == 0x17 || lo == 0x1F) { tA = tX = r; return; }
    if (lo & 1) { tA = r; return; }
    return;
  }
  if ((row <= 3 || row == 7) && (lo & 1) && (lo & 3) == 1) { tA = tA || r; return; }
  if ((row <= 3 || row == 7) && isRMW(op) && (lo & 3) == 3) { tA = tA || r; return; }
}

// Find its feet: a reset (_RST seen LOW, then the vector's reads: the port is all inputs) or an interrupt's entry
// (3 stack writes down, the vector's reads: PC, S, P; A/X/Y unknown).
static void resetSeen() {
  // _RST LOW: the port is all inputs at once (every ROM banked in); then wait for the reset vector.
  SH.resetSeen = false;
  shDdr = 0; shData = 0; ddrKnown = dataKnown = true;
  portChanged();
  mode = RESET_WAIT;
}
static void resetWaitStep() {
  const Cyc& c0 = cycleAt(pos);
  if (!(c0.flags & CY_W) && c0.addr == 0xFFFC) {
    const Cyc& c1 = cycleAt(pos + 1);
    if (!(c1.flags & CY_W) && c1.addr == 0xFFFD) {
      shadow = w65_t{};
      shadow.pc = (uint16_t)(c0.data | (c1.data << 8));
      shadow.s = 0xFD;                         // (unknown: code sets it before it uses the stack)
      shadow.p = 0x34;
      pos += 2;
      shLast = &c1;
      tA = tX = tY = true;
      mode = FOLLOW;
      aFromPort = false;
      ST.resets++;
      return;
    }
  }
  if (!stalled) pos++;
}
static bool searchInterrupt() {
  const Cyc *c[5];
  for (int k = 0; k < 5; k++) c[k] = &cycleAt(pos + k);
  if (!(c[0]->flags & CY_W) || !(c[1]->flags & CY_W) || !(c[2]->flags & CY_W) || (c[3]->flags & CY_W) ||
      (c[4]->flags & CY_W)) return false;
  if ((c[0]->addr >> 8) != 1 || c[1]->addr != c[0]->addr - 1 || c[2]->addr != c[1]->addr - 1) return false;
  if ((c[3]->addr != 0xFFFE && c[3]->addr != 0xFFFA) || c[4]->addr != c[3]->addr + 1) return false;
  shadow = w65_t{};
  shadow.pc = (uint16_t)(c[3]->data | (c[4]->data << 8));
  shadow.s = (uint8_t)(c[2]->addr - 1);
  shadow.p = (uint8_t)(c[2]->data | 0x04);
  shadow.nmi_line = (c[4]->flags & CY_NMI) != 0;
  vectorSeen(c[3]->data, c[4]->data, c[3]->addr);
  pos += 5;
  shLast = c[4];
  tA = tX = tY = true;
  mode = FOLLOW;
  aFromPort = false;
  ST.syncs++;
  return true;
}

// One instruction; on a mismatch, tried again once with the interrupt decision taken from the bus.
struct Snap { w65_t cpu; uint32_t pos; uint8_t ddr, data; bool ddrKnown, dataKnown, tA, tX, tY; const Cyc* last; };
static Snap LATE(snap);
static bool interruptEntryAt(uint32_t i, uint16_t pc, uint8_t sp, uint16_t* vector) {
  const Cyc* c[7];
  for (int k = 0; k < 7; k++) c[k] = &cycleAt(i + k);
  if ((c[0]->flags & CY_W) || c[0]->addr != pc || (c[1]->flags & CY_W) || c[1]->addr != pc) return false;
  if (!(c[2]->flags & CY_W) || c[2]->addr != (0x100 | sp) || c[2]->data != pc >> 8) return false;
  if (!(c[3]->flags & CY_W) || c[3]->addr != (0x100 | (uint8_t)(sp - 1)) || c[3]->data != (pc & 0xFF)) return false;
  if (!(c[4]->flags & CY_W) || c[4]->addr != (0x100 | (uint8_t)(sp - 2))) return false;
  if ((c[5]->flags & CY_W) || (c[5]->addr != 0xFFFE && c[5]->addr != 0xFFFA)) return false;
  *vector = c[5]->addr;
  return true;
}
static inline void execOnce() {
  lost = false; atOpcode = true; fixReg = 0; glitched = false; lastRead01 = false;
  w65_exec(&shadow);
  if (glitched && !lost) ST.addrGlitches++;
}
static void restoreSnap() {
  shadow = snap.cpu; pos = snap.pos; shDdr = snap.ddr; shData = snap.data; ddrKnown = snap.ddrKnown;
  dataKnown = snap.dataKnown; tA = snap.tA; tX = snap.tX; tY = snap.tY; shLast = snap.last;
  if (!stalled) portChanged();                    // (stalled: a port write's map put in ahead stays)
}
// A JAM (KIL) opcode: m6502.h's jammed CPU reads $FFFF forever, inside w65_exec(), so core 0 would never get back
// to the console. Lost instead (the real 6510 doesn't fetch one unless the program has crashed).
static inline bool isJam(uint8_t op) { return (op & 0x0F) == 0x02 && op != 0x82 && op != 0xA2 && op != 0xC2 && op != 0xE2; }
static bool step() {
  const Cyc& next = cycleAt(pos);
  if (stalled) return true;
  if (isJam(next.data)) {
    ST.lostCount++;
    SH.lastLostPC = shadow.pc;
    return false;
  }
  snap = Snap{ shadow, pos, shDdr, shData, ddrKnown, dataKnown, tA, tX, tY, shLast };
  execOnce();
  if (!lost) return true;
  if (stalled) { restoreSnap(); return true; }    // no more cycles yet: the same instruction next time
  // A read the VIC-II stalled (BA LOW) can reach the ring twice: as the stall starts, and when the 6510 completes it.
  // Failed on a read of the address the read before it had (perhaps the last of the instruction before): drop it
  // (its data was used already: readData()), and again.
  uint32_t dropped[3];
  int nDropped = 0;
  while (nDropped < 3) {
    const uint32_t i = lostAt;
    if (i == 0 || i < snap.pos) break;
    uint32_t p = i - 1;
    while (p > 0 && (cycleAt(p).flags & CY_SKIP)) p--;
    Cyc& cur = ring[i % RING];
    const Cyc& prev = ring[p % RING];
    if ((cur.flags & CY_W) || (prev.flags & (CY_W | CY_SKIP)) || cur.addr != prev.addr) break;
    cur.flags |= CY_SKIP;
    dropped[nDropped++] = i;
    restoreSnap();
    execOnce();
    if (!lost) { ST.stallDups++; return true; }
    if (stalled) { for (int k = 0; k < nDropped; k++) ring[dropped[k] % RING].flags &= (uint8_t)~CY_SKIP; restoreSnap(); return true; }
  }
  for (int k = 0; k < nDropped; k++) ring[dropped[k] % RING].flags &= (uint8_t)~CY_SKIP;   // not that: put back
  shadow = snap.cpu; pos = snap.pos; shDdr = snap.ddr; shData = snap.data; ddrKnown = snap.ddrKnown;
  dataKnown = snap.dataKnown; tA = snap.tA; tX = snap.tX; tY = snap.tY; shLast = snap.last;
  portChanged();
  uint16_t vector;
  const uint8_t was = shadow.pend;
  if (interruptEntryAt(pos, shadow.pc, shadow.s, &vector)) {
    shadow.pend = (uint8_t)((shadow.pend & ~(W65_PEND_IRQ | W65_PEND_NMI)) |
                            (vector == 0xFFFA ? W65_PEND_NMI : W65_PEND_IRQ));
    if (vector == 0xFFFA) shadow.nmi_line = true;
  } else {
    shadow.pend &= (uint8_t)~(W65_PEND_IRQ | W65_PEND_NMI);
  }
  if (shadow.pend != was) {
    execOnce();
    if (!lost) { ST.reconciled++; return true; }
    if (stalled) { restoreSnap(); return true; }
  }
  if (stalled) return true;
  ST.lostCount++;
  SH.lastLostPC = snap.cpu.pc;
  if (!SH.loss.valid && snap.pos >= LOSS_BEFORE) {
    PassiveRomLoss& L = SH.loss;
    for (int k = 0; k < LOSS_CYCLES; k++) {
      const Cyc& c = cycleAt(snap.pos - LOSS_BEFORE + (uint32_t)k);
      L.cyc[k] = (uint32_t)c.addr << 16 | (uint32_t)c.data << 8 | c.flags;
    }
    L.pc = snap.cpu.pc; L.a = snap.cpu.a; L.x = snap.cpu.x; L.y = snap.cpu.y; L.s = snap.cpu.s; L.p = snap.cpu.p;
    L.pend = snap.cpu.pend;
    L.taint[0] = snap.tA; L.taint[1] = snap.tX; L.taint[2] = snap.tY;
    L.valid = !stalled;
  }
  return false;
}

// A joystick in port 1 pulls the same $DC01 bits LOW in every row (fire = right SHIFT's column, up = INST/DEL's),
// so each key also has to be up in row 3 (the same columns), which a joystick can't do.
static uint32_t LATE(kbdHeldSinceUs);
static bool LATE(kbdHeld);
static bool LATE(kbdSpent);                  // fired, not released since
bool passiveRomMenuKeys() {
  const uint8_t NEEDED = (1 << 0) | (1 << 1) | (1 << 3) | (1 << 6);
  if ((kbdSeen & NEEDED) != NEEDED) return false;
  kbdSeen = 0;
  const bool del = (kbdRows[0] & 0x01) && !(kbdRows[3] & 0x01);    // INST/DEL: row 0, col 0
  const bool lshift = (kbdRows[1] & 0x80) && !(kbdRows[3] & 0x80); // LSHIFT: row 1, col 7
  const bool rshift = (kbdRows[6] & 0x10) && !(kbdRows[3] & 0x10); // RSHIFT: row 6, col 4
  const uint32_t now = timer_hw->timerawl;
  if (!(del && lshift && rshift)) {
    kbdHeld = kbdSpent = false;
  } else if (!kbdHeld) {
    kbdHeld = true;
    kbdHeldSinceUs = now;
  } else if (!kbdSpent && now - kbdHeldSinceUs > 500000) {
    kbdSpent = true;
    return true;
  }
  return false;
}

// Core 0, from the console loop: the shadow, for about budgetUs (also when the bus has stopped).
static uint32_t LATE(leftAt);
static void shadowRun(uint32_t budgetUs) {
  sliceStart = timer_hw->timerawl;
  sliceUs = budgetUs;
  stalled = false;
  if (leftAt) {
    const uint32_t away = sliceStart - leftAt;
    if (away > ST.awayUsMax) { ST.awayUsMax = away; ST.awayBudget = budgetUs; }
  }
  if (mode == FOLLOW) {
    const uint32_t gap = ringHead - pos;
    if (gap > ST.gapMax) ST.gapMax = gap;
    if (gap > 8) ST.gapsOver8++;
  }
  for (uint32_t n = 1; !stalled; n++) {
    if (!(n & 63) && timer_hw->timerawl - sliceStart > budgetUs) return;
    // Too far behind (the ring wraps onto cycles still to read): start again from the newest.
    if (ringHead - pos > RING - 64) {
      ST.overruns++;
      const uint32_t to = ringHead;
      if (portWriteEnd > pos && (ddrKnown || dataKnown)) { ddrKnown = dataKnown = false; portChanged(); }  // skipped one
      mode = SEARCH; pos = to;
    }
    if (SH.resetSeen) resetSeen();
    const uint32_t ra = SH.raceAt;
    if (!SH.race.valid && ra >= RACE_BEFORE && ringHead > ra + (LOSS_CYCLES - RACE_BEFORE) && ringHead - ra < RING / 2) {
      for (int k = 0; k < LOSS_CYCLES; k++) {
        const Cyc& c = ring[(ra - RACE_BEFORE + (uint32_t)k) % RING];
        SH.race.cyc[k] = (uint32_t)c.addr << 16 | (uint32_t)c.data << 8 | (c.flags & 7);
      }
      SH.race.pc = (uint16_t)SH.raceLag;
      SH.race.valid = true;
    }
    if (mode != FOLLOW && pos > portDoneEnd) portDoneEnd = pos;   // (port writes skipped: not a race)
    if (mode == RESET_WAIT) { resetWaitStep(); continue; }
    if (mode == SEARCH) {
      // Lost: the port only changes on a write to $00/$01 (its address shows on the bus, its data doesn't), so
      // what was known stays known until one goes by (the KERNAL's IRQ rewrites $01 from $01: it never comes back).
      if (searchInterrupt() || stalled) continue;
      const Cyc& c = cycleAt(pos);
      if (stalled) continue;
      if ((c.flags & CY_W) && c.addr <= 1 && (ddrKnown || dataKnown)) {
        ddrKnown = dataKnown = false;
        portChanged();
      }
      pos++;
      continue;
    }
    const uint32_t before = pos;
    if (!step()) { mode = SEARCH; continue; }
    if (stalled || pos == before) continue;
    taintAfter(opcode);
    if (fixReg == 1) { shadow.a = fixVal; tA = false; }
    else if (fixReg == 2) { shadow.x = fixVal; tX = false; }
    else if (fixReg == 3) { shadow.y = fixVal; tY = false; }
    const bool lda = opcode == 0xA5 || opcode == 0xAD || opcode == 0xB5 || opcode == 0xBD || opcode == 0xB9 ||
                     opcode == 0xA1 || opcode == 0xB1;
    if (lda && lastRead01) { aFromPort = true; aPortVal = shadow.a; }
    else if (aFromPort && shadow.a != aPortVal) aFromPort = false;
    ST.instructions++;
  }
}
void passiveRomShadow(uint32_t budgetUs) {
  shadowRun(budgetUs);
  leftAt = timer_hw->timerawl;
}
