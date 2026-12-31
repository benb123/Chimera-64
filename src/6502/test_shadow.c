// SPDX-License-Identifier: GPL-3.0-or-later
// Host test (not built for the Pico): the passive mode's shadow 6510.
//   cc -O2 -o /tmp/test_shadow test_shadow.c && /tmp/test_shadow [VICE's C64 ROM dir]   (or tools/run_host_tests.sh)
//   -DMAP36: the IRQ hook leaves BASIC off ($36); -DKCOPY: the KERNAL copied to RAM, $35 (the bytes can't tell)
// Exit 0 PASS, 1 FAIL, 2 the ROMs not found.
//
// In the passive mode the C64's own 6510 runs and the board only sees its bus. A second 6510 (the shadow) fed
// with what the bus shows can follow it instruction by instruction, and knows what the bus never shows: the
// values written to the 6510's own port, $00 (DDR) and $01 (the memory map). Here:
//   - the "real" 6510 is m6502.h on a minimal C64 (RAM, the ROMs banked by $01, a raster counter, CIA1's timer
//     IRQ, badline and sprite BA stalls) booting the KERNAL and BASIC. Each bus cycle is logged as the sniffer
//     sees it: address, R/W, data, BA, _IRQ, _NMI. The data of $00/$01 accesses is junk (the port is inside the
//     6510; the bus has whatever the VIC left there), and so is everything in a cycle the 6510 is halted in.
//   - the shadow is a second m6502.h, fed only that log. Every cycle must be the one it expects (address and
//     R/W, the data of its writes), and its $00/$01 must be the real one's.
// The ROMs: VICE's (kernal-901227-03.bin, basic-901226-01.bin, chargen-901225-01.bin).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#ifndef CYCLES
#define CYCLES 20000000ull   // ~20s of C64 time: boot, BASIC's banner, then the cursor blinking (IRQs)
#endif

// ---- One bus cycle as the sniffer sees it ----
typedef struct {
  uint16_t addr;
  uint8_t data;
  bool write, ba, irq, nmi;   // ba: BA HIGH (the 6510 may run); irq/nmi: the line asserted (LOW)
  uint8_t realDdr, realData;  // the test's own check: the real port after this cycle (the sniffer can't see it)
} Cycle;

// ---- The C64 ----
static uint8_t ram[65536], kernal[8192], basic[8192], chargen[4096];
static uint8_t portDdr, portData;                  // the real 6510's port
static uint64_t now;                               // cycles since reset
static bool ciaIrqFlag, ciaIrqMask;                // CIA1 timer A
static uint64_t nmiUntil;                          // RESTORE held down (_NMI LOW) until this cycle
static uint64_t nmiPresses;
static uint8_t vicReg[64];
static unsigned rng = 12345;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

// The memory map's bits (LORAM, HIRAM, CHAREN) as the PLA sees them: an input bit is pulled HIGH.
static uint8_t mapBits(uint8_t ddr, uint8_t data) { return (uint8_t)(((data & ddr) | ~ddr) & 7); }

static unsigned rasterLine(void) { return (unsigned)((now / 63) % 312); }
static unsigned lineCycle(void) { return (unsigned)(now % 63) + 1; }

// BA: badlines (every 8th line of 48-247, YSCROLL 3: cycles 12-54) and some sprite-like stalls.
static bool spriteLine[312];
static bool baHigh(void) {
  const unsigned l = rasterLine(), c = lineCycle();
  if (l >= 48 && l <= 247 && (l & 7) == 3 && c >= 12 && c <= 54) return false;
  if (spriteLine[l] && (c >= 55 || c <= 10)) return false;
  return true;
}

static uint8_t ioRead(uint16_t a) {
  if ((a & 0xFC00) == 0xD000) {                    // VIC-II
    const unsigned r = a & 0x3F;
    if (r == 0x12) return (uint8_t)rasterLine();
    if (r == 0x11) return (uint8_t)((vicReg[0x11] & 0x7F) | ((rasterLine() & 0x100) >> 1));
    return vicReg[r];
  }
  if ((a & 0xFF00) == 0xDC00) {                    // CIA1: no keys pressed
    const unsigned r = a & 0x0F;
    if (r == 0x0D) { const uint8_t v = ciaIrqFlag ? 0x81 : 0x00; ciaIrqFlag = false; return v; }
    if (r == 0x00 || r == 0x01) return 0xFF;
    return 0;
  }
  if ((a & 0xFF00) == 0xDD00) return (a & 0x0F) == 0 ? 0x97 : 0;  // CIA2
  if ((a & 0xFC00) == 0xD800) return ram[a] | 0xF0;               // colour RAM (kept in RAM here)
  return 0;
}

static void ioWrite(uint16_t a, uint8_t v) {
  if ((a & 0xFC00) == 0xD000) vicReg[a & 0x3F] = v;
  else if ((a & 0xFF00) == 0xDC00 && (a & 0x0F) == 0x0D) {
    if (v & 0x80) { if (v & 1) ciaIrqMask = true; } else if (v & 1) ciaIrqMask = false;
  } else if ((a & 0xFC00) == 0xD800) ram[a] = v;
}

// The real 6510's read: what it gets, and what the bus shows (differs for $00/$01).
static uint8_t c64Read(uint16_t a, uint8_t* bus) {
  if (a == 0) { *bus = (uint8_t)rnd(); return portDdr; }
  if (a == 1) { *bus = (uint8_t)rnd(); return (uint8_t)((portData & portDdr) | (0x17 & ~portDdr)); }
  const uint8_t m = mapBits(portDdr, portData);
  uint8_t v;
  if (a >= 0xA000 && a < 0xC000 && (m & 3) == 3) v = basic[a - 0xA000];
  else if (a >= 0xE000 && (m & 2)) v = kernal[a - 0xE000];
  else if (a >= 0xD000 && a < 0xE000 && (m & 3)) v = (m & 4) ? ioRead(a) : chargen[a & 0xFFF];
  else v = ram[a];
  *bus = v;
  return v;
}

static void c64Write(uint16_t a, uint8_t v, uint8_t* bus) {
  if (a <= 1) {
    if (a == 0) portDdr = v; else portData = v;
    *bus = (uint8_t)rnd();                          // the bus doesn't show it
    ram[a] = *bus;                                  // (the RAM under it gets the bus's junk)
    return;
  }
  *bus = v;
  const uint8_t m = mapBits(portDdr, portData);
  if (a >= 0xD000 && a < 0xE000 && (m & 3) && (m & 4)) ioWrite(a, v);
  else ram[a] = v;
}

// ---- The log ----
static Cycle* log_;
static uint64_t logLen, logCap;
static void logCycle(uint16_t a, uint8_t d, bool w, bool ba) {
  if (logLen == logCap) { logCap = logCap ? logCap * 2 : 1 << 20; log_ = realloc(log_, logCap * sizeof *log_); }
  log_[logLen++] = (Cycle){ a, d, w, ba, ciaIrqFlag && ciaIrqMask, now < nmiUntil, portDdr, portData };
}

// One cycle of C64 time: the CIA's timer (every 1/60s here, PAL's 19656-cycle frame is close enough).
static void tick(void) {
  now++;
  if (now % 16421 == 0) ciaIrqFlag = true;
  if (now > 2600000 && now >= nmiUntil && rnd() % 90000 == 0) { nmiUntil = now + 500 + rnd() % 20000; nmiPresses++; }  // RESTORE
  if (now % 63 == 0 && rasterLine() == 0)          // new sprite-like stalls each frame
    for (int l = 0; l < 312; l++) spriteLine[l] = (rnd() % 23) == 0;
}

// The cycle's end: the lines are logged as they are then (the sniffer samples _IRQ/_NMI as PHI2 falls; the 6510
// decides on what they were at the end of an instruction's second last cycle).
static void tickLogged(void) {
  tick();
  log_[logLen - 1].irq = ciaIrqFlag && ciaIrqMask;
  log_[logLen - 1].nmi = now < nmiUntil;
}

// ---- Both cores share m6502.h's callouts: 'which' says whose call it is ----
enum { REAL, SHADOW };
static int which;
static void readRequest(uint8_t bank, uint16_t a);
static void writeData(uint8_t bank, uint16_t a, uint8_t d);
static void internalCycle(uint8_t bank, uint16_t a);
static bool isIRQ(void);
static bool isNMI(void);
static bool isReset(void);
#define W65_REAL_DUMMY_READS   // a dummy read is a read cycle on the bus like any other
// The real 6510 keeps latching IRQ/NMI while a read is held by RDY: an instruction whose last cycle was a stalled
// read decides again with the lines as they were in the last stalled cycle (as emulator6510.cpp). The shadow can't:
// the sniffer doesn't say which reads were stalled (it reconciles instead: step()).
static bool realStalled, stallIrq, stallNmi, repolling;
#define REAL_REPOLL(c, pf) do { if (which == REAL && realStalled) { realStalled = false; repolling = true; \
    w65i_poll((c), (pf)); repolling = false; } } while (0)
#define W65_BOUNDARY_HOOK(cpu) REAL_REPOLL(cpu, (cpu)->p)
#define W65_BRANCH_NO_REPOLL() (realStalled = false)
#define W65_BRANCH_OFFSET_STALL_REPOLL() REAL_REPOLL(cpu, p)
#define W65_PLP_STALL_REPOLL() REAL_REPOLL(cpu, p)
#include "m6502.h"
static w65_t real, shadow;

// The real 6510: a read waits while BA is LOW (RDY), a write doesn't (the C64 gives it 3 cycles' notice).
static void realRead(uint16_t a) {
  realStalled = false;
  while (!baHigh()) {
    logCycle((uint16_t)rnd(), (uint8_t)rnd(), false, false); tickLogged();
    realStalled = true; stallIrq = ciaIrqFlag && ciaIrqMask; stallNmi = now < nmiUntil;
  }
  uint8_t bus;
  real.din = c64Read(a, &bus);
  logCycle(a, bus, false, true);
  tickLogged();
}
static void realWrite(uint16_t a, uint8_t d) {
  realStalled = false;   // (only a read as the last cycle re-polls)
  uint8_t bus;
  c64Write(a, d, &bus);
  logCycle(a, bus, true, baHigh());
  tickLogged();
}

// ---- The shadow ----
// SEARCH: no idea where the 6510 is: look for an interrupt's entry on the bus (search()). FOLLOW: every cycle must be
// the expected one; one that isn't (address, R/W, or a known register's written data) means it is lost: SEARCH again.
// What the bus doesn't show is tracked as "tainted": after a SEARCH, A/X/Y and the port; then a value read from the
// port while it is unknown, and whatever it goes into (loads, transfers, A's ALU ops, stores to the port). A store
// cleans a register: its real value is on the bus (STA/STX/STY/PHA: the shadow takes it). Everything else read comes
// from the bus, so it is right.
enum { SEARCH, FOLLOW };
static int mode;
static uint64_t pos;                       // the next log cycle
static uint8_t shDdr, shData;              // its idea of the port
static bool ddrKnown, dataKnown;
static bool tA, tX, tY;                    // the registers' taint
static bool lost;                          // this instruction didn't match
static bool atOpcode;                      // the next read is the instruction's opcode
static uint8_t opcode;
static bool readTaint;                     // the instruction's last data read was of the unknown port
static int fixReg; static uint8_t fixVal;  // a register's real value, seen on the bus (set after the instruction)
static uint64_t mismatches, firstMismatch = ~0ull;
static const Cycle* shLast;                // the cycle its last read or write was
// The map (LORAM/HIRAM/CHAREN) from the bus: a bit per possible value. A read under a ROM that doesn't match the ROM
// rules out every map showing that ROM there. (A match proves nothing: the RAM under it may hold a copy.) While the
// port is known it is a check of the shadow: the known map ruled out is an error.
static uint8_t mapCand = 0xFF;
static uint64_t mapErrors;
static void mapKnownNow(void) { mapCand = (uint8_t)(1u << mapBits(shDdr, shData)); }
// What a map shows at a: 1 and *v a ROM byte, 0 RAM or I/O.
static int romAt(unsigned m, uint16_t a, uint8_t* v) {
  if (a >= 0xA000 && a < 0xC000 && (m & 3) == 3) { *v = basic[a - 0xA000]; return 1; }
  if (a >= 0xE000 && (m & 2)) { *v = kernal[a - 0xE000]; return 1; }
  if (a >= 0xD000 && a < 0xE000 && (m & 3) && !(m & 4)) { *v = chargen[a & 0xFFF]; return 1; }
  return 0;
}
static void mapSee(uint16_t a, uint8_t d) {
  if (a < 0xA000 || (a >= 0xC000 && a < 0xD000)) return;
  uint8_t out = 0;
  for (unsigned m = 0; m < 8; m++) { uint8_t v; if ((mapCand >> m & 1) && romAt(m, a, &v) && v != d) out |= (uint8_t)(1u << m); }
  if (!out) return;
  if (ddrKnown && dataKnown && (out & mapCand)) mapErrors++;
  mapCand &= (uint8_t)~out;
  if (!mapCand) mapCand = 0xFF;   // (can't happen if the ROMs are right: start again)
}
static char lostWhy[128];
static void shadowMismatch(const char* what, uint16_t want, const Cycle* c) {
  if (lost) return;
  lost = true;
  snprintf(lostWhy, sizeof lostWhy, "cycle %llu: shadow expected %s %04X, the bus has %s %04X = %02X",
    (unsigned long long)pos, what, want, c->write ? "write" : "read", c->addr, c->data);
}
// The next cycle the 6510 really did something in: halted cycles (BA LOW, a read) are skipped.
static bool active(uint64_t i) { return log_[i].write || log_[i].ba; }
static const Cycle* nextCycle(bool wantWrite) {
  while (pos < logLen && !active(pos) && !wantWrite) pos++;
  if (pos >= logLen) return NULL;
  return &log_[pos++];
}
static uint8_t portRead(uint16_t a) {
  if (a == 0) return ddrKnown ? shDdr : 0x2F;                    // (a guess while unknown: the usual values)
  const uint8_t ddr = ddrKnown ? shDdr : 0x2F, data = dataKnown ? shData : 0x37;
  return (uint8_t)((data & ddr) | (0x17 & ~ddr));
}
static bool portKnown(uint16_t a) { return a == 0 ? ddrKnown : ddrKnown && dataKnown; }
static void shadowRead(uint16_t a) {
  const Cycle* c = nextCycle(false);
  if (!c) { shadow.din = 0; return; }
  shLast = c;
  if (c->write || c->addr != a) shadowMismatch("read", a, c);
  shadow.din = a <= 1 ? portRead(a) : c->data;
  if (a > 1 && !lost) mapSee(a, c->data);   // (only while the bus matches: its data is then really from a)
  if (atOpcode) { opcode = shadow.din; atOpcode = false; readTaint = false; }
  else readTaint = a <= 1 && !portKnown(a);
}
static bool isRMW(uint8_t op) {
  const uint8_t lo = op & 0x1F;   // the x6/xE/x3/x7/xF/x3 columns of rows 0-7 and C-F (not STx/LDx)
  const uint8_t row = op >> 5;
  if (row == 4 || row == 5) return false;                  // $80-$BF: stores and loads
  return lo == 0x06 || lo == 0x0E || lo == 0x16 || lo == 0x1E || lo == 0x03 || lo == 0x07 || lo == 0x0F ||
         lo == 0x13 || lo == 0x17 || lo == 0x1B || lo == 0x1F;
}
// The register a store's data came from: 1 A, 2 X, 3 Y, 0 none (pushes of PC/P, RMW), -1 several (SAX, SHA...).
static int storeSource(uint8_t op) {
  switch (op) {
    case 0x81: case 0x85: case 0x8D: case 0x91: case 0x95: case 0x99: case 0x9D: case 0x48: return 1;
    case 0x86: case 0x8E: case 0x96: return 2;
    case 0x84: case 0x8C: case 0x94: return 3;
    case 0x83: case 0x87: case 0x8F: case 0x97: case 0x93: case 0x9F: case 0x9B: case 0x9C: case 0x9E: return -1;
  }
  return 0;
}
static void shadowWrite(uint16_t a, uint8_t d) {
  const Cycle* c = nextCycle(true);
  if (!c) return;
  shLast = c;
  if (!c->write || c->addr != a) { shadowMismatch("write", a, c); return; }
  const int src = storeSource(opcode);
  const bool rmw = isRMW(opcode);
  const bool taint = src == 1 ? tA : src == 2 ? tX : src == 3 ? tY : src < 0 ? (tA || tX || tY) : rmw ? readTaint : false;
  if (a > 1) {
    if (c->data != d) {
      if (taint && src > 0) { fixReg = src; fixVal = c->data; }   // the register's real value
      else if (!taint) shadowMismatch("write", a, c);
    }
    return;
  }
  if (a == 0) { shDdr = d; ddrKnown = !taint; } else { shData = d; dataKnown = !taint; }
  if (ddrKnown && dataKnown) mapKnownNow(); else mapCand = 0xFF;
}

// After each instruction: the registers' taint, by what the instruction did with them.
static void taintAfter(uint8_t op) {
  const uint8_t lo = op & 0x1F, row = op >> 5;
  const bool r = readTaint;
  switch (op) {
    case 0xAA: tX = tA; return;   case 0xA8: tY = tA; return;  // TAX TAY
    case 0x8A: tA = tX; return;   case 0x98: tA = tY; return;  // TXA TYA
    case 0xBA: tX = false; return;                             // TSX
    case 0x68: tA = r; return;                                 // PLA
    case 0xAB: tA = tX = false; return;                        // LAX #imm
    case 0xBB: tA = tX = r; return;                            // LAS
    case 0xCB: tX = tA || tX; return;                          // SBX
    case 0x8B: tA = tA || tX; return;                          // XAA
  }
  if (row == 5) {                                               // $A0-$BF: loads
    if (lo == 0x00 || lo == 0x04 || lo == 0x0C || lo == 0x14 || lo == 0x1C) { tY = r; return; }   // LDY
    if (lo == 0x02 || lo == 0x06 || lo == 0x0E || lo == 0x16 || lo == 0x1E) { tX = r; return; }   // LDX
    if (lo == 0x03 || lo == 0x07 || lo == 0x0F || lo == 0x13 || lo == 0x17 || lo == 0x1F) { tA = tX = r; return; } // LAX
    if (lo & 1) { tA = r; return; }                             // LDA
    return;
  }
  // ORA AND EOR ADC (rows 0-3) and SBC (row 7): A op= memory. (CMP, row 6, changes no register.)
  if ((row <= 3 || row == 7) && (lo & 1) && (lo & 3) == 1) { tA = tA || r; return; }
  // SLO RLA SRE RRA ISC: A op= the read-modify-write's result.
  if ((row <= 3 || row == 7) && isRMW(op) && (lo & 3) == 3) { tA = tA || r; return; }
}

// SEARCH: an interrupt's (or BRK's) entry: 3 stack writes ($01xx, down), then the vector's two reads. From it:
// PC (the vector), S, P (the pushed one, with I set). True if found (the shadow then FOLLOWs, A/X/Y tainted).
static uint64_t nextActive(uint64_t i) { while (i < logLen && !active(i)) i++; return i; }
static bool search(void) {
  for (uint64_t i = nextActive(pos); i < logLen; i = nextActive(i + 1)) {
    uint64_t j[5];
    j[0] = i;
    for (int k = 1; k < 5; k++) { j[k] = nextActive(j[k - 1] + 1); if (j[k] >= logLen) return false; }
    const Cycle *c0 = &log_[j[0]], *c1 = &log_[j[1]], *c2 = &log_[j[2]], *c3 = &log_[j[3]], *c4 = &log_[j[4]];
    if (!c0->write || !c1->write || !c2->write || c3->write || c4->write) continue;
    if ((c0->addr >> 8) != 1 || c1->addr != c0->addr - 1 || c2->addr != c1->addr - 1) continue;
    if ((c3->addr != 0xFFFE && c3->addr != 0xFFFA) || c4->addr != c3->addr + 1) continue;
    memset(&shadow, 0, sizeof shadow);
    shadow.pc = (uint16_t)(c3->data | (c4->data << 8));
    shadow.s = (uint8_t)(c2->addr - 1);
    shadow.p = (uint8_t)(c2->data | 0x04);
    shadow.nmi_line = c4->nmi;
    pos = j[4] + 1;
    shLast = c4;
    tA = tX = tY = true;
    if (!(ddrKnown && dataKnown)) mapCand = 0xFF;
    mode = FOLLOW;
    return true;
  }
  pos = logLen;
  return false;
}

// One instruction. If the bus doesn't match, the instruction's start is tried again once, the interrupt decision
// put right from the bus: an interrupt's entry there (two reads of PC, PCH PCL P pushed, the vector read) is taken
// (IRQ or NMI by the vector); an interrupt the shadow took that isn't there is dropped. (The real 6510 decides
// again after a read stalled by RDY; the sniffer doesn't show stalls. And _IRQ may change near the sample.)
typedef struct { w65_t cpu; uint64_t pos; uint8_t ddr, data, mapCand; bool ddrKnown, dataKnown, tA, tX, tY;
                 const Cycle* last; } Snap;
static uint64_t reconciled, reconcileFailed;
static bool interruptEntryAt(uint64_t i, uint16_t pc, uint8_t sp, uint16_t* vector) {
  uint64_t j[7];
  j[0] = nextActive(i);
  for (int k = 1; k < 7; k++) { j[k] = nextActive(j[k - 1] + 1); if (j[k] >= logLen) return false; }
  const Cycle* c[7];
  for (int k = 0; k < 7; k++) c[k] = &log_[j[k]];
  if (c[0]->write || c[0]->addr != pc || c[1]->write || c[1]->addr != pc) return false;
  if (!c[2]->write || c[2]->addr != (0x100 | sp) || c[2]->data != pc >> 8) return false;
  if (!c[3]->write || c[3]->addr != (0x100 | (uint8_t)(sp - 1)) || c[3]->data != (pc & 0xFF)) return false;
  if (!c[4]->write || c[4]->addr != (0x100 | (uint8_t)(sp - 2))) return false;
  if (c[5]->write || (c[5]->addr != 0xFFFE && c[5]->addr != 0xFFFA)) return false;
  *vector = c[5]->addr;
  return true;
}
static void stepOnce(void) {
  lost = false; atOpcode = true; fixReg = 0;
  w65_exec(&shadow);
}
static bool step(void) {
  const Snap snap = { shadow, pos, shDdr, shData, mapCand, ddrKnown, dataKnown, tA, tX, tY, shLast };
  stepOnce();
  if (!lost) return true;
  char why[sizeof lostWhy];
  memcpy(why, lostWhy, sizeof why);
  shadow = snap.cpu; pos = snap.pos; shDdr = snap.ddr; shData = snap.data; mapCand = snap.mapCand;
  ddrKnown = snap.ddrKnown; dataKnown = snap.dataKnown; tA = snap.tA; tX = snap.tX; tY = snap.tY; shLast = snap.last;
  uint16_t vector;
  const uint8_t was = shadow.pend;
  if (interruptEntryAt(pos, shadow.pc, shadow.s, &vector)) {
    shadow.pend = (uint8_t)((shadow.pend & ~(W65_PEND_IRQ | W65_PEND_NMI)) | (vector == 0xFFFA ? W65_PEND_NMI : W65_PEND_IRQ));
    if (vector == 0xFFFA) shadow.nmi_line = true;
  } else shadow.pend &= (uint8_t)~(W65_PEND_IRQ | W65_PEND_NMI);
  if (shadow.pend != was) {
    stepOnce();
    if (!lost) { reconciled++; return true; }
  }
  reconcileFailed++;
  if (mismatches++ < 10) printf("%s\n", why);
  if (firstMismatch == ~0ull) firstMismatch = pos;
  return false;
}

static void readRequest(uint8_t bank, uint16_t a) { (void)bank; if (which == REAL) realRead(a); else shadowRead(a); }
static void internalCycle(uint8_t bank, uint16_t a) { (void)bank; readRequest(0, a); }
// Ends a JAM (the core repeats a dummy read until RESET): the real 6510's run at CYCLES, the shadow's at the log's end.
static bool isReset(void) { return which == REAL ? now >= CYCLES : pos >= logLen; }
static void writeData(uint8_t bank, uint16_t a, uint8_t d) { (void)bank; if (which == REAL) realWrite(a, d); else shadowWrite(a, d); }
// The lines as the 6510 sees them in the cycle it is in: the real one's now, the shadow's from the log.
static bool isIRQ(void) {
  if (which == REAL) return repolling ? stallIrq : ciaIrqFlag && ciaIrqMask;
  return shLast ? shLast->irq : false;
}
static bool isNMI(void) {
  if (which == REAL) return repolling ? stallNmi : now < nmiUntil;
  return shLast ? shLast->nmi : false;
}

static bool loadRom(const char* dir, const char* name, uint8_t* to, size_t len) {
  char path[512];
  snprintf(path, sizeof path, "%s/%s", dir, name);
  FILE* f = fopen(path, "rb");
  if (!f) { printf("can't open %s\n", path); return false; }
  const size_t n = fread(to, 1, len, f);
  fclose(f);
  if (n != len) { printf("%s: %zu bytes, not %zu\n", path, n, len); return false; }
  return true;
}

int main(int argc, char** argv) {
  const char* vice = argc > 1 ? argv[1] : getenv("VICE_ROMS") ? getenv("VICE_ROMS") : "/Applications/vice-arm64-gtk3-3.10/VICE.app/Contents/Resources/share/vice/C64";
  if (!loadRom(vice, "kernal-901227-03.bin", kernal, 8192) || !loadRom(vice, "basic-901226-01.bin", basic, 8192) ||
      !loadRom(vice, "chargen-901225-01.bin", chargen, 4096))
    return 2;
  for (int i = 0; i < 65536; i++) ram[i] = (uint8_t)((i & 64) ? 0xFF : 0x00);  // a C64's power on pattern

  // The real 6510 boots.
  which = REAL;
  memset(&real, 0, sizeof real);
  w65_reset(&real);
  uint64_t realInsns = 0, portChanges = 0;
  uint8_t lastMap = 0xFF;
  bool hooked = false;
  while (now < CYCLES) {
    // At READY: an IRQ hook in RAM that changes the map a dozen ways each IRQ (the shadow doesn't see this: it
    // has no memory, only the bus).
    if (!hooked && now >= 3000000) {
      static const uint8_t hook[] = {
        0xA5, 0x01, 0x48,             // LDA $01, PHA
        0xA9, 0x30, 0x85, 0x01,       // all RAM
        0xAD, 0x00, 0xA0, 0x8D, 0x00, 0xC1,  // LDA $A000 (RAM now), STA $C100
        0xA9, 0x33, 0x85, 0x01,       // the character ROM at $D000
        0xAD, 0x00, 0xD0, 0x8D, 0x01, 0xC1,  // LDA $D000, STA $C101
        0xE6, 0x01, 0xC6, 0x01,       // INC $01, DEC $01 (read-modify-write: the port is written twice)
        0xA2, 0x36, 0x86, 0x01,       // LDX #$36, STX $01
        0xA0, 0x35, 0x84, 0x01,       // LDY #$35, STY $01
        0xA9, 0x2E, 0x85, 0x00,       // DDR bit 0 an input: LORAM pulled HIGH
        0xA2, 0x01, 0xA9, 0x36, 0x95, 0x00,  // LDX #1, LDA #$36, STA $00,X
        0xA9, 0x2F, 0x85, 0x00,       // DDR back
        0x46, 0x01, 0x26, 0x01,       // LSR $01, ROL $01
#if defined(MAP36)
        0x68, 0x29, 0xFE, 0x85, 0x01, // PLA, AND #$FE, STA $01: BASIC off from the first IRQ on ($36)
#elif defined(KCOPY)
        0x68, 0x29, 0xFD, 0x85, 0x01, // PLA, AND #$FD, STA $01: the KERNAL's RAM copy from the first IRQ on ($35)
#else
        0x68, 0x85, 0x01,             // PLA, STA $01
#endif
        0x4C, 0x31, 0xEA };           // JMP $EA31 (the KERNAL's IRQ)
      memcpy(ram + 0xC000, hook, sizeof hook);
#ifdef KCOPY
      memcpy(ram + 0xE000, kernal, 8192);   // a program copied the KERNAL to RAM (the hook leaves $01 at $35)
#endif
      ram[0x0314] = 0x00; ram[0x0315] = 0xC0;
      hooked = true;
    }
    const uint16_t pcWas = real.pc;
    w65_exec(&real);
    realInsns++;
    if (now >= CYCLES && real.pc == pcWas + 1 && realInsns < 100000000ull) printf("(real 6510 stopped near %04X)\n", pcWas);
    const uint8_t m = mapBits(portDdr, portData);
    if (m != lastMap) { portChanges++; lastMap = m; }
  }
  printf("real 6510: %llu instructions, %llu cycles, PC %04X, the map changed %llu times\n",
    (unsigned long long)realInsns, (unsigned long long)logLen, real.pc, (unsigned long long)portChanges);
  printf("screen: \"");
  for (int i = 0; i < 40 * 4; i++) {
    const uint8_t c = ram[0x0400 + i];
    putchar(c < 32 ? c + 64 : (c < 64 ? c : '.'));
    if (i % 40 == 39 && i < 159) printf("\"\n         \"");
  }
  printf("\"\n");

  // 1. The shadow follows from the same reset, the port as a reset leaves it (known: all inputs, 0).
  which = SHADOW;
  memset(&shadow, 0, sizeof shadow);
  w65_reset(&shadow);
  mode = FOLLOW; ddrKnown = dataKnown = true; tA = tX = tY = false; mapKnownNow();
  uint64_t shInsns = 0, portWrong = 0;
  while (pos < logLen) {
    if (!step()) break;
    taintAfter(opcode);
    shInsns++;
    if (shLast) {   // after each instruction: its port is the real one's as of the last cycle it used
      if ((shDdr != shLast->realDdr || shData != shLast->realData) && portWrong++ < 10)
        printf("cycle %llu: shadow port %02X/%02X, real %02X/%02X\n", (unsigned long long)pos, shDdr, shData,
          shLast->realDdr, shLast->realData);
    }
  }
  const bool portOk = shDdr == portDdr && shData == portData;
  printf("from reset: %llu instructions, %llu mismatches, PC %04X (real %04X), port %02X/%02X (real %02X/%02X), "
    "checked after every instruction: %llu wrong\n", (unsigned long long)shInsns, (unsigned long long)mismatches,
    shadow.pc, real.pc, shDdr, shData, portDdr, portData, (unsigned long long)portWrong);
  printf("  interrupt decisions put right from the bus: %llu\n", (unsigned long long)reconciled);
  printf("  %llu RESTORE presses, the map ruled out by the ROM bytes while known: %llu times\n",
    (unsigned long long)nmiPresses, (unsigned long long)mapErrors);
  bool ok = mapErrors == 0 && mismatches == 0 && portOk && portWrong == 0 && shadow.pc == real.pc &&
            shadow.a == real.a && shadow.x == real.x && shadow.y == real.y && shadow.s == real.s;

  // 2. Started part way (the board boots with the C64 already running): at random cycles, nothing known.
  for (int run = 0; run < 8; run++) {
    const uint64_t start = 3000000 + (uint64_t)(rnd() % (unsigned)(logLen - 4000000));
    pos = start; mode = SEARCH; ddrKnown = dataKnown = false; shLast = NULL; mapCand = 0xFF;
    mismatches = 0; firstMismatch = ~0ull; mapErrors = 0;
    uint64_t kernalAt = 0, kernalWrong = 0, kernalDecided = 0, portUnknown = 0;   // the KERNAL's $E000-$FFFF decided by the ROM bytes, before the port
    uint64_t strictAt = 0, knownAt = 0, losses = 0, wrongKnown = 0, checks = 0;
    while (pos < logLen) {
      if (mode == SEARCH) { if (!search()) break; continue; }
      if (!step()) { losses += strictAt != 0; mode = SEARCH; continue; }
      taintAfter(opcode);
      if (fixReg == 1) { shadow.a = fixVal; tA = false; }
      else if (fixReg == 2) { shadow.x = fixVal; tX = false; }
      else if (fixReg == 3) { shadow.y = fixVal; tY = false; }
      if (!strictAt && !tA && !tX && !tY) strictAt = pos;        // every register known
      if (!(ddrKnown && dataKnown)) {   // the port not known (yet, or again): is the KERNAL area RAM, by the bytes?
        portUnknown++;
        const uint8_t kRom = 0xCC;   // the maps with HIRAM (m & 2): 2, 3, 6, 7
        if (!(mapCand & kRom)) {     // RAM there, for sure
          if (!kernalAt && !knownAt) kernalAt = pos;
          kernalDecided++;
          if (mapBits(shLast->realDdr, shLast->realData) & 2) kernalWrong++;
        }
      }
      if (ddrKnown && dataKnown) {
        if (!knownAt) knownAt = pos;
        checks++;
        if (shDdr != shLast->realDdr || shData != shLast->realData) wrongKnown++;
      }
    }
    const bool regsOk = mode == FOLLOW && shadow.a == real.a && shadow.x == real.x && shadow.y == real.y &&
                        shadow.s == real.s && shadow.pc == real.pc;
    printf("from cycle %8llu: registers known after %6lld cycles, the port known after %6lld, lost %llu times, port wrong %llu "
      "of %llu instructions, registers at the end %s%s\n", (unsigned long long)start,
      strictAt ? (long long)(strictAt - start) : -1ll, knownAt ? (long long)(knownAt - start) : -1ll,
      (unsigned long long)losses, (unsigned long long)wrongKnown, (unsigned long long)checks, regsOk ? "right" : "WRONG",
      kernalAt ? ", KERNAL RAM seen from the bytes first" : "");
    printf("  instructions with the port unknown: %llu, of them the KERNAL area known to be RAM from the bytes: %llu\n",
      (unsigned long long)portUnknown, (unsigned long long)kernalDecided);
    if (kernalWrong || mapErrors) printf("  map: %llu wrong KERNAL decisions, %llu errors\n", (unsigned long long)kernalWrong,
      (unsigned long long)mapErrors);
    ok = ok && !kernalWrong && !mapErrors && strictAt && knownAt && losses == 0 && wrongKnown == 0 && regsOk;
  }
  printf("compared %llu cycles: %s\n", (unsigned long long)logLen, ok ? "PASS" : "FAIL");
  return ok ? 0 : 1;
}
