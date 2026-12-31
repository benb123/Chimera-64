// SPDX-License-Identifier: GPL-3.0-or-later
// Host test (not built for the Pico): cc -O2 -o /tmp/test_w65fast test_w65fast.c && /tmp/test_w65fast
// Differential test: w65fast.h and w65fnative.h against the full w65816.h core, one instruction at a time, random
// states; native mode also in runs of random code.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/mman.h>
#ifndef ITERS
#define ITERS 3000000  // random cases (tools/run_host_tests.sh passes fewer)
#endif
#define __not_in_flash_func(f) f

static uint8_t memA[65536], memB[65536];   // A: fast interpreter, B: full core
static uint8_t *cur;                        // memory the core's callouts use
static void readRequest(uint8_t bank, uint16_t a);
static void writeData(uint8_t bank, uint16_t a, uint8_t d);
static void internalCycle(uint8_t bank, uint16_t a) { (void)bank; (void)a; }
static bool isIRQ(void) { return false; }
static bool isNMI(void) { return false; }
static bool isReset(void) { return false; }
#define W65_FETCH_RESPONSE()
#include "w65816.h"
static w65_t *curCpu;
// 64KB of memory for all 256 banks, each starting at another page: a wrong bank reads different data.
static uint16_t idx(uint8_t bank, uint16_t a) { return (uint16_t)(a + (bank * 0x2F00u)); }
// The bus accesses that reach the host, to compare (native mode's timing): bank 0's writes, and reads of I/O (bank 0's
// $Dxxx when ioOn). at: the cycle in the instruction, from 0. The fast interpreter passes its time less
// SCPU_IN_INSN (turbo.h: the host adds it).
#define SCPU_IN_INSN 3
typedef struct { uint32_t a; int at; uint8_t v; bool wr; } access_t;
static access_t logA[16], logB[16];
static int nA, nB;
static bool ioOn;
static bool isIO(uint32_t a) { return ioOn && (a >> 12) == 0xD; }
static void note(access_t *l, int *n, uint32_t a, uint8_t v, bool wr, int at) {
  if (a >= 0x10000) return;   // the SuperCPU's own memory: no bus
  if (*n < 16) { const access_t x = { a, at, v, wr }; l[*n] = x; }
  ++*n;
}
static bool mapped;     // bank 0's $A000-$A1FF read what is at $3000-$31FF (as ROM or a cart's bank can be anywhere)
static uint32_t mapPage(uint32_t p) { return mapped && (p == 0xA0 || p == 0xA1) ? p - 0x70 : p; }
static void readRequest(uint8_t bank, uint16_t a) {
  if (!bank) a = (uint16_t)(mapPage(a >> 8) << 8 | (a & 0xFF));
  curCpu->din = cur[idx(bank, a)];
  if (isIO((uint32_t)bank << 16 | a)) note(logB, &nB, (uint32_t)bank << 16 | a, curCpu->din, false, (int)curCpu->cycles - 1);
}
static void writeData(uint8_t bank, uint16_t a, uint8_t d) {
  cur[idx(bank, a)] = d;
  note(logB, &nB, (uint32_t)bank << 16 | a, d, true, (int)curCpu->cycles - 1);
}

// Host side of w65fast.h, on memA.
static uint8_t *ram = memA;
static uint32_t statCycles;
static uint8_t f_rd(uint16_t a, uint32_t c) { (void)c; return memA[a]; }
static bool f_wr(uint16_t a, uint8_t v, uint32_t c) { (void)c; memA[a] = v; return false; }
static bool f_slowRMW(uint16_t a) { return a < 2; }
// A copy of the page with junk after it: on the Pico the next page can be elsewhere (RAM, cart, ROM), so a fetch
// past a page's end must not happen (w65f_maxLen too small would read the junk).
// (Two in turn: native mode asks for the page after too.) The runs use the memory itself: their code can change.
static uint8_t pageCopy[2][256 + 8];
static bool direct;
static const uint8_t *pageAt(const uint8_t *m) {
  static int n;
  if (direct) return m;
  uint8_t *p = pageCopy[n ^= 1];
  memcpy(p, m, 256); memset(p + 256, 0xEE, 8);
  return p;
}
static const uint8_t *f_codePage(uint32_t p) { return isIO(p << 8) ? 0 : pageAt(memA + (mapPage(p) << 8)); }
static bool noFast;   // the 16 bit accesses by bytes
static volatile uint8_t *f_bankPtr(uint32_t a) { return memA + idx((uint8_t)(a >> 16), (uint16_t)a); }
static volatile uint8_t *f_wrPage(uint32_t p) { return noFast ? 0 : memA + (p << 8); }
static bool f_wr8(uint16_t a, uint8_t v) { if (noFast || a < 2) return false; memA[a] = v; return true; }
static bool f_wr16(uint16_t a, uint16_t v) {
  if (noFast || a < 2 || (a & 0xFF) == 0xFF) return false;
  memA[a] = (uint8_t)v; memA[a + 1] = (uint8_t)(v >> 8);
  return true;
}
static uint8_t f_rdl(uint32_t a, uint32_t c) {
  const uint8_t v = memA[idx((uint8_t)(a >> 16), (uint16_t)a)];
  if (isIO(a)) note(logA, &nA, a, v, false, (int32_t)c + SCPU_IN_INSN);
  return v;
}
static bool f_wrl(uint32_t a, uint8_t v, uint32_t c) {
  memA[idx((uint8_t)(a >> 16), (uint16_t)a)] = v;
  note(logA, &nA, a, v, true, (int32_t)c + SCPU_IN_INSN);
  return false;
}
static uint32_t linesHigh = 0xFFFFFFFFu, linesThen = 0xFFFFFFFFu;   // reads of the lines until they are linesThen
static uint32_t testLines(void) { if (linesHigh == 0xFFFFFFFFu) return linesHigh; if (linesHigh) { linesHigh--; return 0xFFFFFFFFu; } return linesThen; }
#define F_LINES() testLines()
#define F_IRQ_LOW(g) (!((g) & 1))
#define F_NMI_LOW(g) (!((g) & 2))
#define F_NMI_BIT 2u
static bool f_extIrq(void) { return false; }
static bool f_irqConfirm(void) { return true; }
static bool f_extNmi(void) { return false; }
static w65_t *fnCpu;    // native mode's file has its own interface (w65fnative.h)
bool w65fNative(uint32_t budget);
#define W65F_NATIVE(c, budget) (fnCpu = (c), w65fNative(budget))
#include "w65fast.h"
#define FN_CPU fnCpu
static bool usedGeneral;
static bool f_general(uint32_t budget) { usedGeneral = true; return w65fn_run(fnCpu, budget); }
#include "w65fnative.h"

static unsigned rng = 1;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

// Native mode in runs: random code (loops made likely: registers and flags all mix) for a few hundred cycles, then
// the full core for as many: the same registers and memory at the same cycle.
static int nativeRunsPart(int n, unsigned seed, unsigned long long *total) {
  int fails = 0, stops = 0; unsigned long long insns = 0;
  rng = seed;
  direct = true;
  for (int iter = 0; iter < n && fails < 10; iter++) {
    w65_t a, b;
    memset(&a, 0, sizeof a);
    for (int i = 0; i < 65536; i++) memA[i] = (uint8_t)rnd();
    for (int i = 0; i < 65536; i++) {   // few BRK COP WAI STP WDM: a run ends at one
      const uint8_t o = memA[i];
      if (o == 0x00 || o == 0x02 || o == 0xCB || o == 0xDB || o == 0xFB) memA[i] = (uint8_t)(rnd() | 0x05);
    }
    a.a = (uint16_t)rnd(); a.p = (uint8_t)rnd(); a.x = (uint16_t)rnd(); a.y = (uint16_t)rnd(); a.s = (uint16_t)rnd();
    a.d = (rnd() & 1) ? (uint16_t)(rnd() & 0xFF00) : (uint16_t)rnd();
    a.dbr = (rnd() & 1) ? 0 : (uint8_t)rnd(); a.pbr = (rnd() & 1) ? 0 : (uint8_t)rnd();
    a.pc = (uint16_t)rnd();
    if (a.p & 0x10) { a.x &= 0xFF; a.y &= 0xFF; }
    noFast = iter & 1;
    // Some start with a block move (often near its own code, or from near to where it goes), or a loop over a page's end.
    const int kind = iter / 2 % 6;
#define CODE(k) memA[idx(a.pbr, (uint16_t)(a.pc + (k)))]
    if (kind <= 1) {
      CODE(0) = kind ? 0x44 : 0x54;
      CODE(1) = (rnd() & 1) ? a.pbr : (uint8_t)rnd();
      CODE(2) = (rnd() & 1) ? CODE(1) : (uint8_t)rnd();
      if (rnd() & 1) a.y = (uint16_t)(a.pc + rnd() % 700 - 350);
      if (rnd() & 1) a.x = (uint16_t)(a.y + rnd() % 9 - 4);
      if (rnd() & 3) a.a = (uint16_t)(rnd() % 300);
      if (a.p & 0x10) { a.x &= 0xFF; a.y &= 0xFF; }
    } else if (kind == 2) {
      a.pc = (uint16_t)((a.pc & 0xFF00) + 0x100 - rnd() % 4);
      CODE(0) = (rnd() & 1) ? 0xCA : 0xE8;
      CODE(1) = 0x1A; CODE(2) = 0xD0; CODE(3) = 0xFC;
    } else if (kind == 3) {   // calls between two pages: next to each other, or not
      const uint16_t to = (uint16_t)(a.pc + ((rnd() & 1) ? 0x100 : 0xFF00) * (1 + rnd() % 2));
      CODE(0) = 0x20; CODE(1) = (uint8_t)to; CODE(2) = (uint8_t)(to >> 8); CODE(3) = 0x80; CODE(4) = 0xFB;
      memA[idx(a.pbr, to)] = 0x60;
    }
    memcpy(memB, memA, sizeof memA);
    b = a;
    cur = memB; curCpu = &b; b.cycles = 0;
    for (int batch = 0; batch < 6 && fails < 10; batch++) {
      const w65_t was = b;
      const uint32_t before = statCycles;
      const bool go = !a.e && W65F_NATIVE(&a, 1 + rnd() % 256);
      const uint64_t end = b.cycles + (statCycles - before);
      while (b.cycles < end) { w65_exec(&b); insns++; }
      if (b.cycles != end || a.pc != b.pc || a.a != b.a || a.x != b.x || a.y != b.y || a.s != b.s || a.p != b.p ||
          a.d != b.d || a.dbr != b.dbr || a.pbr != b.pbr || a.e != b.e || memcmp(memA, memB, sizeof memA)) {
        printf("run %d batch %d from %02X:%04X p=%02X (%llu cycles, core %llu): fast %02X:%04X a=%04X x=%04X y=%04X s=%04X p=%02X d=%04X b=%02X | core %02X:%04X a=%04X x=%04X y=%04X s=%04X p=%02X d=%04X b=%02X\n",
          iter, batch, was.pbr, was.pc, was.p, (unsigned long long)end, (unsigned long long)b.cycles, a.pbr, a.pc, a.a, a.x, a.y, a.s, a.p, a.d, a.dbr,
          b.pbr, b.pc, b.a, b.x, b.y, b.s, b.p, b.d, b.dbr);
        fails++;
        break;
      }
      if (!go) { stops++; break; }
    }
  }
  direct = false; noFast = false;
  total[0] += insns; total[1] += (unsigned)stops;
  fflush(stdout);
  return fails;
}
// One instruction at a time, random states. total: compared, bailed, and from [2] on the opcodes covered.
static int singleSteps(int n, unsigned seed, unsigned long long *total) {
  int fails = 0, ran = 0, bailed = 0;
  rng = seed;
  for (int iter = 0; iter < n && fails < 20; iter++) {
    w65_t a, b;
    memset(&a, 0, sizeof a);
    for (int i = 0; i < 65536; i++) memA[i] = (uint8_t)rnd();
    a.a = (uint16_t)rnd();
    a.p = (uint8_t)rnd(); if (rnd() & 7) a.p &= ~0x08;  // decimal mostly off
    if (iter & 1) {  // native mode: any M/X widths, D (mostly page aligned), DBR, PBR, 16 bit S
      a.e = false; a.x = (uint16_t)rnd(); a.y = (uint16_t)rnd(); a.s = (uint16_t)rnd();
      a.d = (rnd() & 3) ? (uint16_t)(rnd() & 0xFF00) : (uint16_t)rnd();
      a.dbr = (uint8_t)rnd(); a.pbr = (uint8_t)rnd();
      if (a.p & 0x10) { a.x &= 0xFF; a.y &= 0xFF; }
      if ((iter & 3) == 1) {  // half of them as the 8 bit fast path takes (w65f_native8())
        a.p |= 0x30; a.x &= 0xFF; a.y &= 0xFF; a.s = (uint16_t)(0x100 | (a.s & 0xFF)); a.d = 0; a.dbr = 0; a.pbr = 0;
        if (rnd() & 1) a.s = (uint16_t)(0x100 | (rnd() & 3) | ((rnd() & 1) ? 0xFC : 0));  // near page 1's ends
      }
    } else {
      a.e = true; a.x = (uint8_t)rnd(); a.y = (uint8_t)rnd();
      a.s = (uint16_t)(0x100 | (uint8_t)rnd());
      a.p |= 0x30;
    }
    a.pc = (uint16_t)rnd();
    // Some cases: a NOP, then an instruction in the page's last 3 bytes (the code page is cached by then).
    const bool two = (iter & 7) == 3 && a.pbr == 0;
    if (two) { a.pc = (uint16_t)((a.pc & 0xFF00) | (0xFD + rnd() % 3)); memA[idx(0, (uint16_t)(a.pc - 1))] = 0xEA; a.pc--; }
    memcpy(memB, memA, sizeof memA);
    b = a;

    noFast = (rnd() & 3) == 0;
    const uint32_t cycBefore = statCycles;
    w65f_run(&a, two ? 3 : 1);
    const uint32_t fastCyc = statCycles - cycBefore;
#define SAME(u, v) ((u).pc == (v).pc && (u).a == (v).a && (u).x == (v).x && (u).y == (v).y && (u).s == (v).s && \
                    (u).p == (v).p && (u).d == (v).d && (u).dbr == (v).dbr && (u).pbr == (v).pbr && (u).e == (v).e)
    if (SAME(a, b) && memcmp(memA, memB, sizeof memA) == 0) { bailed++; continue; }
    const uint8_t opc = memB[idx(b.pbr, b.pc)];
    total[2 + opc] = 1;
    cur = memB; curCpu = &b;
    b.cycles = 0;
    w65_exec(&b);
    if (two && fastCyc > b.cycles) w65_exec(&b);  // fast ran both (its cycles are more than the NOP's)
    ran++;
    if (fastCyc != b.cycles) {
      static int cycFails = 0;
      if (cycFails++ < 20) printf("op %02X: fast counted %u cycles, core %llu\n", opc, fastCyc, (unsigned long long)b.cycles);
      fails++;
    }
    if (!SAME(a, b) ||
        memcmp(memA, memB, sizeof memA)) {
      int at = -1; for (int i = 0; i < 65536; i++) if (memA[i] != memB[i]) { at = i; break; }
      printf("op %02X: fast pc=%04X a=%04X x=%02X y=%02X s=%03X p=%02X | core pc=%04X a=%04X x=%02X y=%02X s=%03X p=%02X mem@%d\n",
        opc, a.pc, a.a, a.x, a.y, a.s, a.p, b.pc, b.a, b.x, b.y, b.s, b.p, at);
      if (!a.e) printf("   native: fast d=%04X dbr=%02X pbr=%02X e=%d | core d=%04X dbr=%02X pbr=%02X e=%d\n",
        a.d, a.dbr, a.pbr, a.e, b.d, b.dbr, b.pbr, b.e);
      fails++;
    }
  }
  total[0] = (unsigned)ran; total[1] = (unsigned)bailed;
  fflush(stdout);
  return fails;
}

#define SAME_ALL(u, v) (SAME(u, v) && memcmp(memA, memB, sizeof memA) == 0)
// Operands read after a push, which can be over them: JSL's bank, JSR (abs,X)'s high byte. In the page, and at the
// end of one (gathered: w65fnative.h's cb[]; $E4xx is never kept as a page).
static int lateOperands(int n, unsigned seed, unsigned long long *total) {
  static const struct { uint16_t pc; uint8_t code[4]; uint16_t s; uint16_t at[2]; uint8_t v[2]; } T[] = {
    { 0x2000, { 0x22, 0x50, 0x30, 0x42 }, 0x2003, { 0x8000, 0x8000 }, { 0, 0 } },
    { 0x2000, { 0xFC, 0x50, 0x30, 0x00 }, 0x2002, { 0x3050, 0x2050 }, { 0xAA, 0xBB } },
    { 0xE400, { 0x22, 0x50, 0x30, 0x42 }, 0xE403, { 0x8000, 0x8000 }, { 0, 0 } },
    { 0xE400, { 0xFC, 0x50, 0x30, 0x00 }, 0xE402, { 0x3050, 0xE450 }, { 0xAA, 0xBB } },
    { 0x20FE, { 0x22, 0x50, 0x30, 0x42 }, 0x2101, { 0x8000, 0x8000 }, { 0, 0 } },
    { 0x20FE, { 0xFC, 0x50, 0x30, 0x00 }, 0x2100, { 0x3050, 0x2150 }, { 0xAA, 0xBB } },
  };
  int fails = 0;
  if (seed != 1000003u) return 0;   // (the same in each process)
  for (unsigned i = 0; i < sizeof T / sizeof *T; i++) for (int d = 0; d < 2; d++) {
    direct = d;
    memset(memA, 0, sizeof memA);
    memcpy(memA + T[i].pc, T[i].code, 4);
    for (int k = 0; k < 2; k++) memA[T[i].at[k]] = T[i].v[k];
    memcpy(memB, memA, sizeof memA);
    w65_t a, b;
    memset(&a, 0, sizeof a);
    a.pc = T[i].pc; a.s = T[i].s;
    b = a; cur = memB; curCpu = &b;
    const uint32_t before = statCycles;
    W65F_NATIVE(&a, 1);
    w65_exec(&b);
    total[0]++;
    if (!SAME_ALL(a, b) || statCycles - before != b.cycles) {
      printf("late operand, op %02X at %04X: fast %02X:%04X, core %02X:%04X\n", T[i].code[0], T[i].pc, a.pbr, a.pc, b.pbr, b.pc);
      fails++;
    }
  }
  return fails;
}
// Native mode's accesses that the host times (turbo.h): each write to bank 0, and each data read of I/O, at the full core's bus
// cycle, in its order. Straight from the batch's start and after a NOP.
static int busTiming(int n, unsigned seed, unsigned long long *total) {
  int fails = 0;
  rng = seed;
  direct = true; noFast = true; ioOn = true;
  for (int i = 0; i < 65536; i++) memA[i] = (uint8_t)rnd();
  memcpy(memB, memA, sizeof memA);
  for (int iter = 0; iter < n && fails < 10; iter++) {
    w65_t a, b;
    memset(&a, 0, sizeof a);
    a.a = (uint16_t)rnd(); a.p = (uint8_t)rnd() & ~0x08; a.x = (uint16_t)rnd(); a.y = (uint16_t)rnd();
    a.s = (uint16_t)rnd(); a.d = (uint16_t)(rnd() & 0x7FFF); if (rnd() & 1) a.d &= 0xFF00;
    a.dbr = (rnd() & 3) ? 0 : (uint8_t)rnd(); a.pbr = (rnd() & 3) ? 0 : (uint8_t)rnd();
    if (a.p & 0x10) { a.x &= 0xFF; a.y &= 0xFF; }
    a.pc = (uint16_t)(0x0200 + rnd() % 0xC000);
    const bool nop = iter & 1;
    uint16_t at = idx(a.pbr, a.pc);
    if (nop) memA[at] = memB[at] = 0xEA;
    const uint8_t op = memA[idx(a.pbr, (uint16_t)(a.pc + nop))];
    // Data in I/O more often: absolute and pointer high bytes $Dx.
    if (rnd() & 1) { at = idx(a.pbr, (uint16_t)(a.pc + nop + 2)); memA[at] = memB[at] = (uint8_t)(0xD0 | (rnd() & 15)); }
    b = a; cur = memB; curCpu = &b;
    nA = nB = 0; usedGeneral = false;
    const uint32_t before = statCycles;
    const bool went = W65F_NATIVE(&a, nop ? 3 : 1);
    const uint32_t cyc = statCycles - before;
    if (cyc) { w65_exec(&b); if (b.cycles < cyc) w65_exec(&b); }
    const bool skip = !went || usedGeneral || !cyc;
    // A pointer in I/O (a jump's, or the direct page's: D + X), or the stack's pulls: only the data's timing is exact.
    bool same = nA == nB && nA <= 16;
    for (int k = 0; same && k < nA; k++) same = logA[k].a == logB[k].a && logA[k].v == logB[k].v && logA[k].wr == logB[k].wr;
    bool timed = same;
    for (int k = 0; same && k < nA; k++) {
      if (logA[k].at == logB[k].at) continue;
      const bool jump = op == 0x6C || op == 0x7C || op == 0xDC || op == 0xFC, pull = op == 0x40 || op == 0x60 || op == 0x6B ||
        op == 0x28 || op == 0x68 || op == 0x7A || op == 0xAB || op == 0x2B || op == 0xFA;
      const int lo = op & 0x1F;
      const bool ind = lo == 0x01 || lo == 0x07 || lo == 0x11 || lo == 0x12 || lo == 0x13 || lo == 0x17 || op == 0xD4;
      if (!logA[k].wr && (jump || pull || (ind && k < (lo == 0x07 || lo == 0x17 ? 3 : 2)))) continue;
      timed = false;
    }
    if (!skip) {
      total[0]++;
      total[1] += (unsigned)nA;
      if (!timed) {
        printf("bus timing, op %02X p=%02X%s: fast", op, b.p, nop ? " after a NOP" : "");
        for (int k = 0; k < nA && k < 8; k++) printf(" %c%06X=%02X@%d", logA[k].wr ? 'W' : 'R', logA[k].a, logA[k].v, logA[k].at);
        printf(" | core");
        for (int k = 0; k < nB && k < 8; k++) printf(" %c%06X=%02X@%d", logB[k].wr ? 'W' : 'R', logB[k].a, logB[k].v, logB[k].at);
        printf("\n");
        fails++;
      }
    }
    if (skip || memcmp(memA, memB, 64) != 0 || (iter & 1023) == 0) {   // the memories the same again
      for (int i = 0; i < 65536; i++) memA[i] = memB[i] = (uint8_t)rnd();
    }
  }
  direct = noFast = ioOn = false;
  return fails;
}

// Pages that follow each other in memory but not by address ($A000, $A100, then $A200, which is elsewhere: mapPage()),
// come to from the pages in memory next to them: the code past $A1FF is $A200's, not what follows in memory.
static int mappedPages(int n, unsigned seed, unsigned long long *total) {
  static const struct { uint16_t at; uint8_t code[3]; } T[] = {
    { 0x31FF, { 0xE8, 0x4C, 0xF0 } }, { 0x3202, { 0xA0, 0xEA, 0xEA } },     // INX, $3200 JMP $A0F0
    { 0x30F0, { 0x4C, 0xFF, 0xA1 } }, { 0xA200, { 0xC8, 0x80, 0xFD } } };   // $A0F0 JMP $A1FF; $A200 INY, BRA $A200
  if (seed != 1000003u) return 0;
  memset(memA, 0xEA, sizeof memA);
  for (int i = 0; i < 4; i++) memcpy(memA + T[i].at, T[i].code, 3);
  memcpy(memB, memA, sizeof memA);
  direct = mapped = true;
  w65_t a, b;
  memset(&a, 0, sizeof a);
  a.pc = 0x31FF; a.s = 0x1FF;
  b = a; cur = memB; curCpu = &b;
  const uint32_t before = statCycles;
  W65F_NATIVE(&a, 100);
  while (b.cycles < statCycles - before) w65_exec(&b);
  direct = mapped = false;
  total[0]++;
  if (SAME_ALL(a, b) && a.y > 5) return 0;
  printf("mapped pages: fast pc=%04X x=%u y=%u, core pc=%04X x=%u y=%u\n", a.pc, a.x, a.y, b.pc, b.x, b.y);
  return 1;
}
// An interrupt in a block move: after the byte then being moved, unless it is an IRQ with I set.
static int moveInterrupts(int n, unsigned seed, unsigned long long *total) {
  int fails = 0;
  if (seed != 1000003u) return 0;
  direct = true;
  for (int slow = 0; slow < 2; slow++) for (int kind = 0; kind < 3; kind++) for (uint32_t at = 1; at < 30; at++) {
    memset(memA, 0xEA, sizeof memA);
    memA[0x2000] = 0x54; memA[0x2001] = 0; memA[0x2002] = 0;
    w65_t a;
    memset(&a, 0, sizeof a);
    a.pc = 0x2000; a.s = 0x1FF; a.x = 0x4000; a.y = 0x5000; a.a = 99; a.p = kind == 1 ? 0x04 : 0;   // I set in 1
    noFast = slow;
    linesHigh = at; linesThen = kind == 2 ? ~2u : ~1u;   // NMI in 2
    const uint32_t before = statCycles;
    const bool went = W65F_NATIVE(&a, 7 * 40);
    const uint32_t moved = a.y - 0x5000u, want = kind == 1 ? 40 : at;
    total[0]++;
    if (moved != want || a.x != 0x4000 + want || a.a != 99 - want || a.pc != 0x2000 || statCycles - before != 7 * want ||
        went != (kind == 1) || a.poll != (kind != 1)) {
      printf("interrupt in a block move, kind %d%s, after %u: %u bytes moved, want %u\n", kind, slow ? " (slow)" : "", at, moved, want);
      fails++;
    }
    linesHigh = 0xFFFFFFFFu;
  }
  direct = noFast = false;
  return fails;
}

// Each test in 4 processes, with their own random numbers.
#define PARTS 4
#define TOTALS (2 + 256)
typedef struct { int (*run)(int, unsigned, unsigned long long*); int n; pid_t pid[PARTS]; unsigned long long (*total)[TOTALS]; } split_t;
static void splitStart(split_t *s) {
  s->total = mmap(0, sizeof(unsigned long long[PARTS][TOTALS]), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
  fflush(stdout);
  for (int i = 0; i < PARTS; i++) if ((s->pid[i] = fork()) == 0) {
    const int f = s->run(s->n / PARTS, 1000003u * (unsigned)(i + 1), s->total[i]);
    fflush(stdout);
    _exit(f != 0);
  }
}
static int splitEnd(split_t *s) {   // the totals in total[0]; the processes that failed (or didn't end)
  int bad = 0;
  for (int i = 0; i < PARTS; i++) {
    int st = 0;
    if (s->pid[i] < 0 || waitpid(s->pid[i], &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) bad++;
    for (int k = 0; i && k < TOTALS; k++) s->total[0][k] += s->total[i][k];
  }
  return bad;
}

int main(void) {
  split_t one = { singleSteps, ITERS }, runs = { nativeRunsPart, ITERS / 10 }, late = { lateOperands, 1 }, ints = { moveInterrupts, 1 }, maps = { mappedPages, 1 }, bus = { busTiming, ITERS };
  int bad = splitEnd((splitStart(&late), &late));
  const int badInts = splitEnd((splitStart(&ints), &ints)), badMaps = splitEnd((splitStart(&maps), &maps));
  splitStart(&one); splitStart(&runs); splitStart(&bus);
  const int badOne = splitEnd(&one), badRuns = splitEnd(&runs), badBus = splitEnd(&bus);
  int nh = 0; for (int i = 0; i < 256; i++) nh += one.total[0][2 + i] != 0;
  printf("compared %llu, bailed %llu, opcodes covered %d; native runs %llu instructions; bus timing %llu (%llu accesses); processes that failed: %d, %d, late operands %d, timing %d, interrupts in moves %d, mapped pages %d\n",
    one.total[0][0], one.total[0][1], nh, runs.total[0][0], bus.total[0][0], bus.total[0][1], badOne, badRuns, bad, badBus, badInts, badMaps);
  return badOne || badRuns || bad || badBus || badInts || badMaps;
}
