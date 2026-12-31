// SPDX-License-Identifier: GPL-3.0-or-later
// Host test (not built for the Pico): the JIT (m65jit.h) against the fast interpreter (w65fast.h), the generated
// Thumb-2 code run in Unicorn (a Cortex-M33). Random code-like memory and memory maps (RAM, ROM, I/O, mirrored
// RAM, $00/$01), random states and budgets: both run a batch; the results, registers, cycles, RAM and every slow
// read / write and mirrored write (with its time) must be the same.
//   UC=<unicorn's include and lib>; cc -O2 -I$UC/include -o test_m65jit test_m65jit.c -L$UC/lib -lunicorn
// (pip's unicorn package has both: site-packages/unicorn/{include,lib}). JITDUMP=file writes the code cache.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <unicorn/unicorn.h>
#ifndef ITERS
#define ITERS 20000  // epochs: new memory, map and state; each runs several batches
#endif
#define __not_in_flash_func(f) f

static void readRequest(uint8_t bank, uint16_t a) { (void)bank; (void)a; }
static void writeData(uint8_t bank, uint16_t a, uint8_t d) { (void)bank; (void)a; (void)d; }
static void internalCycle(uint8_t bank, uint16_t a) { (void)bank; (void)a; }
static bool isIRQ(void) { return false; }
static bool isNMI(void) { return false; }
static bool isReset(void) { return false; }
#define W65_FETCH_RESPONSE()
#include "m6502.h"

enum { WR_SLOW = 0, WR_CACHE = 1, WR_MIRROR = 2 };

// The memory: one arena per side, A mapped into Unicorn at ARENA_T (the JIT's side), B the interpreter's.
#define ARENA_T    0x20000000u
#define ARENA_SIZE 0x100000u
#define OFF_RAM    0x00000u
#define OFF_ROM    0x10000u   // 16KB, pages mapped as ROM come from here
#define OFF_RDT    0x14000u   // rdPage as the generated code's addresses
#define OFF_WR     0x14400u
#define OFF_LINES  0x14500u
#define OFF_CTX    0x14600u
#define OFF_SHADOW 0x14800u
#define OFF_HASH   0x15000u
#define OFF_CODE   0x18000u
#define STACK_TOP  (ARENA_T + ARENA_SIZE - 64)
#define TRAMP      0x20200000u  // helper trampolines (bx lr), hooked
#define MAGIC      (TRAMP + 0x800)

typedef struct { uint32_t kind, a, v, t; } Acc;
typedef struct { uint8_t* ar; uint32_t nlog, ioCount, slowWrites; uint8_t port; Acc log[2048]; } Side;
static Side sA, sB, sC, *cur;
static uint8_t* ram;
static int banking;
static uint64_t prgCyc;
static uint32_t irqsTaken;  // PRG / SNAP mode: the cycles before this batch (both sides)
static uint8_t ciaMask = 1, vicMask;  // PRG mode: the IRQ sources on (CIA1 timer A, the VIC's)  // PRG mode: $01 switches BASIC / KERNAL / I/O like the C64's PLA
static void bankMap(Side* sd);
static uint32_t statCycles;
#define RDT(s) ((uint32_t*)((s)->ar + OFF_RDT))
#define WRP(s) ((s)->ar + OFF_WR)
static uint8_t* hp(uint32_t t) { return cur->ar + (t - ARENA_T); }

static void logAcc(uint32_t kind, uint32_t a, uint32_t v, uint32_t t) {
  if (cur->nlog < 2048) { Acc* const e = &cur->log[cur->nlog]; e->kind = kind; e->a = a; e->v = v; e->t = t; }
  cur->nlog++;
}
static uint8_t f_rd(uint16_t a, uint32_t c) {
  const uint32_t t = RDT(cur)[a >> 8];
  if (t && (a & 0xFFFE)) return hp(t)[a & 0xFF];
  // $00/$01: no side effects, so not logged (the interpreter's gather at $FFFD-$FFFF reads $0000 as a fetch)
  if (a < 2) return banking && a == 1 ? cur->port : (uint8_t)(0x5A ^ a);
  uint8_t v = (uint8_t)((a * 7) ^ ((statCycles + c) * 13));  // from what both sides must agree on
  if (banking) {  // a frame: 63 cycles a line, 312 lines; CIA1 timer B as Armalyte's check wants it
    const uint64_t now = prgCyc + statCycles + c, line = now / 63 % 312;
    if (a == 0xD012) v = (uint8_t)line;
    else if (a == 0xD011) v = (uint8_t)(0x1B | (line >> 1 & 0x80));
    else if (a == 0xDC06) v = 0x50;
    else if (a == 0xDC07) v = 0;
  }
  logAcc('R', a, v, statCycles + c);
  return v;
}
static bool f_wr(uint16_t a, uint8_t v, uint32_t c) {
  const uint8_t w = WRP(cur)[a >> 8];
  if (w != WR_SLOW && (a & 0xFFFE)) {
    ram[a] = v;
    if (w == WR_MIRROR) logAcc('M', a, v, statCycles + c);
    return false;
  }
  logAcc('W', a, v, statCycles + c);
  cur->slowWrites++;
  if (banking && a == 1) { cur->port = v; bankMap(cur); }
  if (banking && cur == &sA && a == 0xDC0D) ciaMask = v & 0x80 ? ciaMask | (v & 0x1F) : ciaMask & ~v;
  if (banking && cur == &sA && a == 0xD01A) vicMask = v & 15;
  return true;
}
static bool f_slowRMW(uint16_t a) { return !RDT(cur)[a >> 8] || WRP(cur)[a >> 8] == WR_SLOW || a < 2; }
static const uint8_t* f_codePage(uint32_t p) { const uint32_t t = RDT(cur)[p]; return t ? hp(t) : NULL; }
#define F_LINES() (*(uint32_t*)(cur->ar + OFF_LINES))
#define F_IRQ_LOW(g) (!((g) & 1))
#define F_NMI_LOW(g) (!((g) & 2))
#define F_NMI_BIT 2u
static bool f_extIrq(void) { return false; }
static bool f_irqConfirm(void) { return true; }
static bool f_extNmi(void) { return false; }
#define W65F_NMOS
#define W65F_THREADED
#include "../65816/w65fast.h"

// The JIT's host: side A in Unicorn.
static uc_engine* uc;
typedef uint32_t (*Helper)(uint32_t, uint32_t, uint32_t);
static Helper helpers[64];
static uint32_t nHelpers;
static uint32_t testHelper(void* fn) {
  for (uint32_t i = 0; i < nHelpers; i++) if (helpers[i] == (Helper)fn) return (TRAMP + 4 * i) | 1;
  helpers[nHelpers] = (Helper)fn;
  return (TRAMP + 4 * nHelpers++) | 1;
}
static void testEnter(uint32_t t);
static void testSync(const void* a, const void* b);
#define JIT_HOST_TEST
static uint32_t jitThrashCycles = 4000000u;  // 0 in the random test (it flushes all the time)
#define JIT_THRASH jitThrashCycles
static uint32_t jitCovered[256];
static uint64_t jitInterpCycles;
static uint32_t jitMaxBlock;
static int jitTrace;
static int jitForceDyn;
static uint32_t linesLow;
static uint64_t jitBytes[4], jitBytesOp[64], jitNOp[64];
static uint16_t* jitQ0;
#define JIT_TA(p)            ((uint32_t)((const uint8_t*)(p) - sA.ar) + ARENA_T)
#define JIT_PAGE_HOST(p)     (RDT(&sA)[p] ? sA.ar + (RDT(&sA)[p] - ARENA_T) : NULL)
#define JIT_RDPAGE_T         (ARENA_T + OFF_RDT)
#define JIT_WRPAGE_T         (ARENA_T + OFF_WR)
#define JIT_RAM_HOST         (sA.ar + OFF_RAM)
#define JIT_IMMUTABLE(h)     ((h) >= sA.ar + OFF_ROM && (h) < sA.ar + OFF_ROM + 0x4000)
#define JIT_LINES_T          (ARENA_T + OFF_LINES)
#define JIT_IRQ_BIT          1u
#define JIT_NMI_BIT          2u
#define JIT_SLOW_WRITES()    (sA.slowWrites)
#define JIT_LINES()          F_LINES()
#define JIT_EXT()            (f_extIrq() || f_extNmi())
#define JIT_IRQ_CONFIRM()    f_irqConfirm()
#define JIT_RD(a, now)       f_rd((uint16_t)(a), (now))
#define JIT_WR(a, v, now)    f_wr((uint16_t)(a), (uint8_t)(v), (now))
#define JIT_INTERP(c, n)     w65f_run((c), (n))
#define JIT_STAT_CYCLES      statCycles
#ifndef JIT_CODE_KB
#define JIT_CODE_KB 40
#endif
#define JIT_CODE_BYTES       (JIT_CODE_KB * 1024)
#define JIT_HASH_BITS        10
#define JIT_CODE_HOST        ((uint16_t*)(sA.ar + OFF_CODE))
#define JIT_HASH_HOST        ((uint32_t*)(sA.ar + OFF_HASH))
#define JIT_CTX_HOST         ((uint32_t*)(sA.ar + OFF_CTX))
#define JIT_SHADOW_HOST      ((uint32_t*)(sA.ar + OFF_SHADOW))
#define JIT_HELPER_T(fn)     testHelper((void*)(fn))
#define JIT_SYNC_CODE(a, b)  testSync((a), (b))
static uint32_t fakeUs, fakeCost = 1;  // translating's time: ~20 bytes of code a microsecond (testSync()); 0: none
#define JIT_NOW_US()         (jitClock / 48 + fakeUs)
#define JIT_ENTER(t)         testEnter(t)
static uint32_t blkOff[4096], blkPc[4096], nBlk, blkFlush;
static void jitProfBlock(uint32_t pc);
#include "m65jit.h"

static void testSync(const void* a, const void* b) {
  if (fakeCost) fakeUs += (uint32_t)((const uint8_t*)b - (const uint8_t*)a) / 20;
  uc_ctl_remove_cache(uc, JIT_TA(a), JIT_TA(b) + 4);
}
static void dumpCode(void) {
  const char* const f = getenv("JITDUMP");
  if (!f) return;
  FILE* const o = fopen(f, "wb");
  if (o) { fwrite(JIT_CODE_HOST, 1, (size_t)((uint8_t*)jitP - (uint8_t*)JIT_CODE_HOST), o); fclose(o); }
  printf("code dumped to %s (base %08X; dispatch +%X enter +%X blocks +%X)\n", f, JIT_TA(JIT_CODE_HOST),
         (unsigned)((uint8_t*)jitDispatch - (uint8_t*)JIT_CODE_HOST), jitEnterT - JIT_TA(JIT_CODE_HOST),
         (unsigned)((uint8_t*)jitBlocks - (uint8_t*)JIT_CODE_HOST));
}
static void hookTramp(uc_engine* u, uint64_t addr, uint32_t size, void* ud) {
  (void)size; (void)ud;
  const uint32_t slot = (uint32_t)(addr - TRAMP) / 4;
  if (slot >= nHelpers) return;
  uint32_t r0, r1, r2;
  uc_reg_read(u, UC_ARM_REG_R0, &r0); uc_reg_read(u, UC_ARM_REG_R1, &r1); uc_reg_read(u, UC_ARM_REG_R2, &r2);
  const uint32_t res = helpers[slot](r0, r1, r2);
  const uint32_t junk = 0xDEADBEEF;  // a C function may change r1-r3, r12
  uc_reg_write(u, UC_ARM_REG_R0, &res);
  uc_reg_write(u, UC_ARM_REG_R1, &junk); uc_reg_write(u, UC_ARM_REG_R2, &junk);
  uc_reg_write(u, UC_ARM_REG_R3, &junk); uc_reg_write(u, UC_ARM_REG_R12, &junk);
}
static void testEnter(uint32_t t) {
  static const int saved[] = { UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8,
                               UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11 };
  uint32_t before[8];
  for (int i = 0; i < 8; i++) { before[i] = 0x11111111u * (uint32_t)(i + 1) + (uint32_t)rand(); uc_reg_write(uc, saved[i], &before[i]); }
  uint32_t sp = STACK_TOP, lr = MAGIC | 1, r0 = JIT_TA(JIT_CTX_HOST);
  uc_reg_write(uc, UC_ARM_REG_SP, &sp); uc_reg_write(uc, UC_ARM_REG_LR, &lr); uc_reg_write(uc, UC_ARM_REG_R0, &r0);
  const uc_err e = uc_emu_start(uc, t | 1, MAGIC, 0, 10000000);
  uint32_t pc, sp2;
  uc_reg_read(uc, UC_ARM_REG_PC, &pc); uc_reg_read(uc, UC_ARM_REG_SP, &sp2);
  if (e != UC_ERR_OK || pc != MAGIC || sp2 != STACK_TOP) {
    printf("Unicorn: %s at pc %08X (code +%X), sp %08X\n", uc_strerror(e), pc, pc - JIT_TA(JIT_CODE_HOST), sp2);
    dumpCode();
    exit(2);
  }
  for (int i = 0; i < 8; i++) {
    uint32_t v; uc_reg_read(uc, saved[i], &v);
    if (v != before[i]) { printf("r%d not preserved\n", i + 4); exit(2); }
  }
}

// ---- Random memory ----
static unsigned rng = 12345;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }
static uint8_t codePages[8], dataPages[8], ioPages[4], romPages[4];
static uint32_t nCode, nData, nIo, nRom;

static uint8_t pickPage(void) {
  const unsigned r = rnd() % 100;
  if (r < 30 && nCode) return codePages[rnd() % nCode];
  if (r < 55 && nData) return dataPages[rnd() % nData];
  if (r < 68 && nIo) return ioPages[rnd() % nIo];
  if (r < 78 && nRom) return romPages[rnd() % nRom];
  if (r < 85) return (uint8_t)(rnd() & 1);
  return (uint8_t)rnd();
}
static uint8_t pickZp(void) {
  const unsigned r = rnd() % 100;
  if (r < 45) return (uint8_t)(2 + rnd() % 0x40);
  if (r < 55) return (uint8_t)(rnd() & 1);
  if (r < 62) return (uint8_t)(0xFE + (rnd() & 1));
  return (uint8_t)rnd();
}
// Code-like bytes: mostly the instructions the JIT translates.
static void genCode(uint8_t* m, uint32_t n) {
  uint32_t i = 0;
  while (i < n) {
    uint8_t o = (uint8_t)rnd();
    if (rnd() % 100 < 85) while (!jitMode[o]) o = (uint8_t)rnd();
    else if (rnd() % 16 == 0) o = 0x00;  // BRK: the full core
    m[i++] = o;
    const uint32_t md = jitMode[o], len = jitLen(md);
    if (i >= n) break;
    if (len == 2) {
      if (md == JM_REL) m[i++] = (uint8_t)(int8_t)((int)(rnd() % 40) - 16);
      else if (md == JM_IMM) m[i++] = (uint8_t)rnd();
      else m[i++] = pickZp();
    } else if (len == 3) {
      if (i + 1 >= n) break;
      const uint32_t op = jitOp[o];
      uint8_t pg = (op == JO_JMP || op == JO_JSR) && nCode && rnd() % 4 ? codePages[rnd() % nCode] : pickPage();
      m[i++] = (uint8_t)(md == JM_IND && rnd() % 4 == 0 ? 0xFF : rnd());
      m[i++] = pg;
    }
  }
}

static void genMap(void) {
  nCode = nData = nIo = nRom = 0;
  for (uint32_t p = 0; p < 256; p++) {
    uint32_t rd = ARENA_T + OFF_RAM + (p << 8);
    uint8_t wr = rnd() % 3 ? WR_CACHE : WR_MIRROR;
    if (p >= 0x10) {
      const unsigned r = rnd() % 100;
      if (r < 55) { }
      else if (r < 70) rd = ARENA_T + OFF_ROM + (((p * 7) & 0x3F) << 8);
      else if (r < 80) { rd = 0; wr = WR_SLOW; }
      else if (r < 88) wr = WR_SLOW;
      else if (r < 94) { rd = ARENA_T + OFF_ROM + (((p * 5) & 0x3F) << 8); wr = WR_SLOW; }
      else rd = 0;
      if (rd >= ARENA_T + OFF_ROM && rd < ARENA_T + OFF_ROM + 0x4000) { if (nRom < 4) romPages[nRom++] = (uint8_t)p; }
      else if (!rd) { if (nIo < 4) ioPages[nIo++] = (uint8_t)p; }
      else if (wr != WR_SLOW && rnd() % 2) { if (nCode < 8) codePages[nCode++] = (uint8_t)p; }
      else if (nData < 8) dataPages[nData++] = (uint8_t)p;
    }
    RDT(&sA)[p] = rd;
    WRP(&sA)[p] = wr;
  }
}

static bool sameSide(const w65_t* a, const w65_t* b, bool ra, bool rb, uint32_t ca, uint32_t cb) {
  bool ok = ra == rb && ca == cb && a->pc == b->pc && a->a == b->a && a->x == b->x && a->y == b->y &&
            a->s == b->s && a->p == b->p && a->pend == b->pend && a->nmi_line == b->nmi_line;
  ok = ok && sA.nlog == sB.nlog && !memcmp(sA.log, sB.log, sizeof(Acc) * (sA.nlog < 2048 ? sA.nlog : 2048));
  ok = ok && !memcmp(sA.ar + OFF_RAM, sB.ar + OFF_RAM, 0x10000);
  return ok;
}

// ---- Real code: the C64's KERNAL boots, BASIC runs a FOR loop (ROMs from a directory: basic-901226-01.bin,
// kernal-901227-03.bin). Lockstep with the interpreter as above; I/O reads give the test's values (no IRQs).
static uint64_t ucIns, ucDispatchIns, ucDispatches;
static uint32_t dispLo, dispHi;
static uint64_t perPc[0x10001]; static int profOn;
static void jitProfBlock(uint32_t pc) {
  if (blkFlush != jitStatFlushes) { nBlk = 0; blkFlush = jitStatFlushes; }
  if (nBlk < 4096) { blkOff[nBlk] = (uint32_t)((uint8_t*)jitP - (uint8_t*)JIT_CODE_HOST); blkPc[nBlk++] = pc; }
}
static void hookCount(uc_engine* u, uint64_t addr, uint32_t size, void* ud) {
  (void)u; (void)size; (void)ud; ucIns++;
  if (profOn) {
    const uint32_t off = (uint32_t)(addr - (ARENA_T + OFF_CODE));
    uint32_t lo = 0, hi = nBlk;  // the last block starting at or before off
    while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (blkOff[m] <= off) lo = m + 1; else hi = m; }
    if (lo == 0) perPc[0x10000]++; else perPc[blkPc[lo - 1]]++;
  }
  if (addr >= dispLo && addr < dispHi) { ucDispatchIns++; if (addr == dispLo) ucDispatches++; }
}
static bool loadRom(const char* dir, const char* name, uint8_t* to) {
  char path[512]; snprintf(path, sizeof path, "%s/%s", dir, name);
  FILE* const f = fopen(path, "rb");
  if (!f) { printf("can't open %s\n", path); return false; }
  const size_t n = fread(to, 1, 0x2000, f); fclose(f);
  return n == 0x2000;
}
static void bankMap(Side* sd) {
  const uint32_t lo = sd->port & 1, hi = sd->port & 2, ch = sd->port & 4;
  for (uint32_t p = 0; p < 256; p++) {
    uint32_t rd = ARENA_T + OFF_RAM + (p << 8);
    uint8_t wr = WR_CACHE;
    if (p >= 0xA0 && p < 0xC0 && lo && hi) rd = ARENA_T + OFF_ROM + ((p - 0xA0) << 8);
    if (p >= 0xE0 && hi) rd = ARENA_T + OFF_ROM + 0x2000 + ((p - 0xE0) << 8);
    if (p >= 0xD0 && p < 0xE0 && (lo || hi)) {
      if (ch) { rd = 0; wr = WR_SLOW; }  // I/O
      // the character ROM: not loaded, RAM stands in for reads
    }
    if (p >= 2 && wr == WR_CACHE) wr = WR_MIRROR;  // as the Chimera: RAM written through to the C64's
    if (p == 0xFF) wr = WR_SLOW;  // the REU: $FF00 can start a DMA
    RDT(sd)[p] = rd; WRP(sd)[p] = wr;
  }
}
static int basicMode(const char* dir, uint32_t loops) {
  if (!loadRom(dir, "basic-901226-01.bin", sA.ar + OFF_ROM) || !loadRom(dir, "kernal-901227-03.bin", sA.ar + OFF_ROM + 0x2000)) return 2;
  for (uint32_t p = 0; p < 256; p++) {
    uint32_t rd = ARENA_T + OFF_RAM + (p << 8);
    uint8_t wr = WR_CACHE;
    if (p >= 0xA0 && p < 0xC0) rd = ARENA_T + OFF_ROM + ((p - 0xA0) << 8);
    if (p >= 0xE0) rd = ARENA_T + OFF_ROM + 0x2000 + ((p - 0xE0) << 8);
    if (p >= 0xD0 && p < 0xE0) { rd = 0; wr = WR_SLOW; }
    if (p >= 0x04 && p < 0x08) wr = WR_MIRROR;  // the screen
    RDT(&sA)[p] = rd; WRP(&sA)[p] = wr;
  }
  memcpy(sB.ar, sA.ar, OFF_CTX);
  w65_t ca, cb;
  memset(&ca, 0, sizeof ca);
  ca.pc = (uint16_t)(sA.ar[OFF_ROM + 0x3FFC] | sA.ar[OFF_ROM + 0x3FFD] << 8); ca.s = 0xFD; ca.p = 0x34;
  const char* const snap = getenv("SNAP");
  if (snap) {  // a 64KB RAM snapshot (the Chimera's RAM cache), started at SNAPPC with the port at its $01
    FILE* const f = fopen(snap, "rb");
    if (!f || fread(sA.ar + OFF_RAM, 1, 0x10000, f) != 0x10000) { printf("can't read %s\n", snap); return 2; }
    fclose(f);
    banking = 1; vicMask = 1; ciaMask = 0;
    sA.port = sA.ar[OFF_RAM + 1]; bankMap(&sA);
    memcpy(sB.ar, sA.ar, OFF_CTX); sB.port = sA.port;
    ca.pc = (uint16_t)strtoul(getenv("SNAPPC") ? getenv("SNAPPC") : "B30A", 0, 16);
    ca.a = 0x8A; ca.x = 0x0E; ca.y = 0x06; ca.s = 0x12; ca.p = 0x90;
    printf("SNAP %s: port %02X, pc %04X\n", snap, sA.port, ca.pc);
    jitTrace = getenv("JITTRACE") != 0;
    profOn = getenv("PROFILE") != 0;
  }
  cb = ca;
  uc_hook hc;
  uc_hook_add(uc, &hc, UC_HOOK_CODE, (void*)hookCount, NULL, ARENA_T + OFF_CODE, ARENA_T + OFF_CODE + JIT_CODE_BYTES);
  uint64_t cyc = 0, cycLoop = 0, insLoop = 0, interpLoop = 0, dIns0 = 0, dN0 = 0, ic0 = 0, fl0 = 0, bl0 = 0;
  int phase = snap ? 1 : 0;  // 0: booting, 1: the program typed (or the snapshot), running
  uint32_t fails = 0, batches = 0;
  for (uint32_t bt = 0; bt < 4000000 && fails < 5; bt++) {
    const uint32_t budget = 256;
    {  // PRG mode, IRQ=n: the IRQ line LOW for one batch every n cycles (both sides see the same)
      static uint64_t nextIrq; const char* const ir = getenv("IRQ");
      uint32_t lines = 3;
      if (banking && ir && cyc >= nextIrq) { if (nextIrq && ((ciaMask & 1) || (vicMask & 1))) { lines = 2; if (getenv("IRQDBG")) printf("  IRQ at pc=%04X p=%02X port=%02X cia=%02X vic=%02X vec=%02X%02X\n", ca.pc, ca.p, sA.port, ciaMask, vicMask, sA.ar[0xFFFF], sA.ar[0xFFFE]); } nextIrq = cyc + strtoul(ir, 0, 0); }
      *(uint32_t*)(sA.ar + OFF_LINES) = 0xFFFFFFFCu | lines;
      *(uint32_t*)(sB.ar + OFF_LINES) = 0xFFFFFFFCu | lines;
    }
    prgCyc = cyc;
    cur = &sA; ram = sA.ar; sA.nlog = 0; statCycles = 0;
    const uint64_t i0 = ucIns; const uint32_t n0 = jitStatInterp;
    const bool ra = jitRun(&ca, budget);
    const uint32_t cycA = statCycles;
    cur = &sB; ram = sB.ar; sB.nlog = 0; statCycles = 0;
    const bool rb = w65f_run(&cb, ra ? cycA : cycA + 1);
    batches++;
    cyc += cycA;
    if (phase == 1) { cycLoop += cycA; insLoop += ucIns - i0; interpLoop += jitStatInterp - n0; }
    if (!sameSide(&ca, &cb, ra, rb, cycA, statCycles)) {
      fails++;
      printf("batch %u: jit %d pc=%04X a=%02X x=%02X y=%02X s=%02X p=%02X cyc %u | intp %d pc=%04X a=%02X x=%02X y=%02X s=%02X p=%02X cyc %u\n",
             bt, ra, ca.pc, ca.a, ca.x, ca.y, ca.s, ca.p, cycA, rb, cb.pc, cb.a, cb.x, cb.y, cb.s, cb.p, statCycles);
      for (int i = 0; i < 0x10000; i++)
        if (sA.ar[i] != sB.ar[i]) { printf("  ram %04X: jit %02X intp %02X\n", i, sA.ar[i], sB.ar[i]); break; }
      memcpy(sB.ar, sA.ar, 0x10000); cb = ca;
    }
    if (!ra && ca.pc == 0xE444 && cb.pc == 0xE444) {  // the welcome screen hook (the full core's): JMP $A644
      ca.pc = cb.pc = 0xA644;
      continue;
    }
    if (banking && phase == 1 && (bt & 0xFFFF) == 0) printf("  batch %u: pc=%04X port=%02X cycles %llu flushes %u blocks %u fails %u\n", bt, ca.pc, sA.port, (unsigned long long)cycLoop, jitStatFlushes, jitStatBlocks, fails);
    if (banking && cycLoop > (getenv("CYCLES") ? strtoull(getenv("CYCLES"), 0, 0) : 200000000ull)) { if (getenv("BLOCKS")) for (uint32_t i = 0; i < nBlk; i++) {
      const uint32_t end = i + 1 < nBlk ? blkOff[i + 1] : (uint32_t)((uint8_t*)jitP - (uint8_t*)JIT_CODE_HOST);
      printf("  blk %04X %u\n", blkPc[i], end - blkOff[i]);
    }
    printf("bytes: entry checks %llu, cold %llu (%llu paths), instructions %llu;", (unsigned long long)jitBytes[0], (unsigned long long)jitBytes[1], (unsigned long long)jitBytes[2], (unsigned long long)jitBytes[3]);
    for (int i = 0; i < 64; i++) if (jitNOp[i]) printf(" op%d:%llu/%.1f", i, (unsigned long long)jitNOp[i], (double)jitBytesOp[i] / jitNOp[i]);
    printf("\n");
    if (profOn) {  // blocks by host instructions run: how many make up 50/90/99/99.9%, and their code
      static uint32_t sz[0x10000];
      for (uint32_t i = 0; i < nBlk; i++) sz[blkPc[i]] = (i + 1 < nBlk ? blkOff[i + 1] : (uint32_t)((uint8_t*)jitP - (uint8_t*)JIT_CODE_HOST)) - blkOff[i];
      uint64_t tot = 0; int n = 0; static uint32_t idx[0x10000];
      for (int j = 0; j < 0x10000; j++) if (perPc[j]) { tot += perPc[j]; idx[n++] = j; }
      for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (perPc[idx[j]] > perPc[idx[i]]) { uint32_t t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
      const double q[] = {0.5, 0.9, 0.99, 0.999, 1.0}; uint64_t acc = 0; uint32_t bytes = 0; int qi = 0;
      for (int i = 0; i < n && qi < 5; i++) {
        acc += perPc[idx[i]]; bytes += sz[idx[i]];
        while (qi < 5 && acc >= q[qi] * tot) { printf("  %.1f%%: %d blocks, %u bytes\n", q[qi] * 100, i + 1, bytes); qi++; }
      }
    }
    if (getenv("STALE")) {
      printf("stale PCs:");
      for (int i = 0; i < 256; i++) if (jitSmcTab[i]) printf(" %04X:%u", jitSmcTab[i] & 0xFFFF, jitSmcTab[i] >> 16);
      printf("\n");
    }
    printf("PRG: %llu cycles, pc=%04X, fails %u, IRQs %u; JIT: blocks %u, flushes %u, misses %u, links %u, backoffs %u, deferred %u, longest translation %u us\n", (unsigned long long)cycLoop, ca.pc, fails, irqsTaken, jitStatBlocks, jitStatFlushes, jitStatMiss, jitStatLinks, jitStatBackoffs, jitStatDeferred, jitStatTransMax); return fails != 0; }
    if (banking && !ra && !rb && (ca.pend & W65_PEND_IRQ) && ca.pend == cb.pend && ca.pc == cb.pc) {  // take the IRQ
      for (int k = 0; k < 2; k++) {
        Side* const sd = k ? &sB : &sA; w65_t* const c = k ? &cb : &ca;
        uint8_t* const r = sd->ar + OFF_RAM;
        r[0x100 + c->s--] = (uint8_t)(c->pc >> 8); r[0x100 + c->s--] = (uint8_t)c->pc;
        r[0x100 + c->s--] = (uint8_t)((c->p & ~0x10) | 0x20);
        c->p |= 0x04;
        const uint8_t* const pg = sd->ar + (RDT(sd)[0xFF] - ARENA_T);
        c->pc = (uint16_t)(pg[0xFE] | pg[0xFF] << 8);
        c->pend = 0;
      }
      cyc += 7; irqsTaken++;
      continue;
    }
    if (banking && !ra && !rb && ca.pc == cb.pc) {  // INC / DEC $00/$01 (the full core's): done here, on both sides
      const uint8_t o = sA.ar[OFF_RAM + ca.pc], z = sA.ar[OFF_RAM + ((ca.pc + 1) & 0xFFFF)];
      if ((o == 0xE6 || o == 0xC6) && z < 2) {
        for (int k = 0; k < 2; k++) {
          Side* const sd = k ? &sB : &sA; w65_t* const c = k ? &cb : &ca;
          cur = sd; ram = sd->ar;
          const uint8_t old = z ? sd->port : 0x2F, v = (uint8_t)(o == 0xE6 ? old + 1 : old - 1);
          if (z) { sd->port = v; bankMap(sd); }
          c->p = (uint8_t)((c->p & 0x7D) | (v & 0x80) | (v ? 0 : 2));
          c->pc = (uint16_t)(c->pc + 2);
        }
        continue;
      }
    }
    if (!ra) {  // the full core's: BRK, decimal mode, ... (not expected here)
      printf("full core needed at %04X (opcode %02X)\n", ca.pc, sA.ar[ca.pc]);
      return 2;
    }
    // At BASIC's input loop (waiting for a key, $E5CD-$E5D6): type the program's RUN; then, back there, done.
    if (ca.pc >= 0xE5CD && ca.pc <= 0xE5D6) {
      if (phase == 0) {
        printf("booted: %llu cycles, at %04X\n", (unsigned long long)cyc, ca.pc);
        // 10 FORI=1TO<loops>:NEXT
        char num[16]; snprintf(num, sizeof num, "%u", loops);
        uint8_t prg[64]; uint32_t n = 0;
        prg[n++] = 0; prg[n++] = 0; prg[n++] = 10; prg[n++] = 0;
        prg[n++] = 0x81; prg[n++] = 'I'; prg[n++] = 0xB2; prg[n++] = '1'; prg[n++] = 0xA4;
        for (const char* q = num; *q; q++) prg[n++] = (uint8_t)*q;
        prg[n++] = ':'; prg[n++] = 0x82; prg[n++] = 0;
        const uint32_t next = 0x0801 + n;
        prg[0] = (uint8_t)next; prg[1] = (uint8_t)(next >> 8);
        prg[n++] = 0; prg[n++] = 0;
        static uint8_t file[0x10000]; const uint8_t* src = prg; uint32_t at = 0x0801;
        const char* const pf = getenv("PRG");
        if (pf) {
          FILE* const f = fopen(pf, "rb");
          if (!f) { printf("can't open %s\n", pf); return 2; }
          n = (uint32_t)fread(file, 1, sizeof file, f); fclose(f);
          at = file[0] | file[1] << 8; src = file + 2; n -= 2;
          printf("PRG %s: $%04X-$%04X\n", pf, at, at + n - 1);
          banking = 1; sA.port = sB.port = 0x37;
        }
        for (Side* sd = &sA; sd; sd = sd == &sA ? &sB : NULL) {
          memcpy(sd->ar + at, src, n);
          const uint32_t end = at + n;
          sd->ar[0x2D] = sd->ar[0x2F] = sd->ar[0x31] = (uint8_t)end;  // VARTAB ARYTAB STREND
          sd->ar[0x2E] = sd->ar[0x30] = sd->ar[0x32] = (uint8_t)(end >> 8);
          memcpy(sd->ar + 0x0277, "RUN\r", 4); sd->ar[0xC6] = 4;
        }
        phase = 1;
        jitTrace = getenv("JITTRACE") != 0;
        profOn = 1;
        jitStatInterp = 0;
        dispLo = JIT_TA(jitDispatch); dispHi = jitEnterT;
        dIns0 = ucDispatchIns; dN0 = ucDispatches; ic0 = jitInterpCycles; fl0 = jitStatFlushes; bl0 = jitStatBlocks;
      } else if (cycLoop > 1000 && !banking) {
        printf("FOR loop to %u: %llu cycles (C64 at 1MHz: %.1f s); in batches: %llu\n", loops, (unsigned long long)cycLoop,
               cycLoop / 1e6, (unsigned long long)batches);
        printf("generated code: %llu instructions, %.2f per 6502 cycle; interpreter: %llu instructions (pages 0-1 x24 cycles, others x1)\n",
               (unsigned long long)insLoop, (double)insLoop / cycLoop, (unsigned long long)interpLoop);
        printf("bytes: entry checks %llu, body %llu, cold %llu (%llu paths), instructions %llu\n", (unsigned long long)jitBytes[0],
               0ull, (unsigned long long)jitBytes[1], (unsigned long long)jitBytes[2], (unsigned long long)jitBytes[3]);
        for (int i = 0; i < 64; i++) if (jitNOp[i]) printf(" op%d:%llu/%.1f", i, (unsigned long long)jitNOp[i], (double)jitBytesOp[i] / jitNOp[i]);
        printf("\n");
        if (getenv("PROFILE")) {  // instructions per block, by its PC
          printf("  stubs %llu (%.1f%%)\n", (unsigned long long)perPc[0x10000], 100.0 * perPc[0x10000] / insLoop);
          for (int t = 0; t < 30; t++) {
            int best = -1;
            for (int j = 0; j < 0x10000; j++) if (perPc[j] && (best < 0 || perPc[j] > perPc[best])) best = j;
            if (best < 0) break;
            printf("  %04X %llu (%.1f%%)\n", best, (unsigned long long)perPc[best], 100.0 * perPc[best] / insLoop);
            if (t < 8) {  // the 6502 code
              static const char* const nm[] = {"ORA","AND","EOR","ADC","STA","LDA","CMP","SBC","ASL","ROL","LSR","ROR","DEC","INC",
                "LDX","LDY","STX","STY","CPX","CPY","BIT","LAX","SAX","B??","JMP","JSR","RTS","RTI","PHP","PLP","PHA","PLA",
                "CLC","SEC","CLI","SEI","CLV","CLD","SED","TAX","TAY","TXA","TYA","TSX","TXS","INX","INY","DEX","DEY","NOP"};
              static const char* const br[] = {"BPL","BMI","BVC","BVS","BCC","BCS","BNE","BEQ"};
              uint32_t q = (uint32_t)best;
              for (int i = 0; i < 32; i++) {
                const uint8_t* const pg = f_codePage(q >> 8);
                if (!pg) break;
                const uint8_t o = pg[q & 0xFF], md = jitMode[o];
                if (!md) { printf("      %04X ???\n", q); break; }
                const uint32_t len = jitLen(md), a1 = pg[(q + 1) & 0xFF], a2 = a1 | pg[(q + 2) & 0xFF] << 8;
                const char* const n = jitOp[o] == JO_BR ? br[o >> 5] : nm[jitOp[o]];
                static const char* const fm[] = {"", "", " A", " #$%02X", " $%02X", " $%02X,X", " $%02X,Y", " $%04X", " $%04X,X",
                  " $%04X,Y", " ($%02X,X)", " ($%02X),Y", " $%04X", " ($%04X)"};
                printf("      %04X %s", q, n);
                if (md == JM_REL) printf(fm[md], (q + 2 + (int8_t)a1) & 0xFFFF);
                else if (len == 2) printf(fm[md], a1); else if (len == 3) printf(fm[md], a2);
                printf("\n");
                q += len;
                const uint32_t op = jitOp[o];
                if (op == JO_JMP || op == JO_JSR || op == JO_RTS || op == JO_RTI || (q & 0xFF) < len) break;
              }
            }
            perPc[best] = 0;
          }
        }
        printf("blocks in the loop %llu, largest %u bytes\n", (unsigned long long)(jitStatBlocks - bl0), jitMaxBlock);
        printf("JIT: blocks %u, links %u, flushes %u (%llu in the loop), misses %u; fails %u\n", jitStatBlocks, jitStatLinks, jitStatFlushes,
               (unsigned long long)(jitStatFlushes - fl0), jitStatMiss, fails);
        const double d = (double)(ucDispatches - dN0);
        printf("dispatches %.0f (one per %.1f cycles), %.1f instructions each; the interpreter ran %llu cycles (%.1f%%)\n",
               d, cycLoop / d, (ucDispatchIns - dIns0) / d, (unsigned long long)(jitInterpCycles - ic0),
               100.0 * (jitInterpCycles - ic0) / cycLoop);
        return fails != 0;
      }
    }
  }
  printf("didn't finish (phase %d, pc %04X)\n", phase, ca.pc);
  return 2;
}

int main(int argc, char** argv) {
  jitForceDyn = getenv("JITDYN") != 0;
  sA.ar = aligned_alloc(4096, ARENA_SIZE); sB.ar = aligned_alloc(4096, ARENA_SIZE);
  memset(sA.ar, 0, ARENA_SIZE); memset(sB.ar, 0, ARENA_SIZE);
  if (uc_open(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS, &uc) != UC_ERR_OK) { printf("uc_open\n"); return 2; }
  uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_M33);
  if (uc_mem_map_ptr(uc, ARENA_T, ARENA_SIZE, UC_PROT_ALL, sA.ar) != UC_ERR_OK) { printf("map\n"); return 2; }
  uc_mem_map(uc, TRAMP, 0x1000, UC_PROT_ALL);
  static uint16_t tramp[0x800];
  for (int i = 0; i < 0x800; i += 2) { tramp[i] = 0x4770; tramp[i + 1] = 0xBF00; }  // bx lr; nop
  uc_mem_write(uc, TRAMP, tramp, sizeof tramp);
  uc_hook hk;
  uc_hook_add(uc, &hk, UC_HOOK_CODE, (void*)hookTramp, NULL, TRAMP, TRAMP + 0x7FF);
  *(uint32_t*)(sA.ar + OFF_LINES) = 0xFFFFFFFFu;
  jitDefs();
  cur = &sA;
  if (argc > 1) return basicMode(argv[1], argc > 2 ? (uint32_t)atoi(argv[2]) : 1000);
  jitThrashCycles = 0; fakeCost = 0;
  genMap();
  genCode(sA.ar + OFF_ROM, 0x4000);  // the ROM: the same all along (blocks there aren't checked)

  uint32_t batches = 0, bails = 0, fails = 0, stops = 0, quirks = 0;
  for (int it = 0; it < ITERS && fails < 5; it++) {
    genMap();
    genCode(sA.ar + OFF_RAM, 0x10000);
    for (uint32_t i = 0; i < 0x100; i++) sA.ar[OFF_RAM + 0x100 + i] = (uint8_t)rnd();  // the stack
    memcpy(sB.ar, sA.ar, OFF_CTX);  // RAM, ROM, map, lines
    w65_t ca, cb;
    memset(&ca, 0, sizeof ca);
    ca.a = (uint8_t)rnd(); ca.x = (uint8_t)rnd(); ca.y = (uint8_t)rnd(); ca.s = (uint8_t)rnd();
    ca.p = (uint8_t)((rnd() | 0x10) & ~0x20); if (rnd() & 7) ca.p &= ~0x08;
    ca.pc = (uint16_t)(nCode && rnd() % 4 ? (codePages[rnd() % nCode] << 8 | (rnd() & 0xFF)) : rnd());
    cb = ca;
    for (int bt = 0; bt < 12; bt++) {
      const uint32_t budget = 1 + rnd() % (rnd() % 4 ? 300 : 3000);
      // The lines: now and then IRQ and / or NMI LOW for the batch (bit 0 IRQ, bit 1 NMI; LOW = asserted)
      const uint32_t lines = rnd() % 10 ? 3u : rnd() % 3;
      *(uint32_t*)(sA.ar + OFF_LINES) = 0xFFFFFFFCu | lines;
      *(uint32_t*)(sB.ar + OFF_LINES) = 0xFFFFFFFCu | lines;
      if (lines != 3) linesLow++;
      const w65_t before = ca;
      const char* const tr = getenv("TRACE");
      jitTrace = tr && atoi(tr) == it && atoi(strchr(tr, ':') + 1) == bt;
      if (jitTrace) {  // the interpreter, one instruction at a time, on a copy
        memcpy(&sC, &sB, sizeof sC); cur = &sC; ram = sC.ar; statCycles = 0;
        w65_t cc = cb;
        for (int i = 0; i < 200 && statCycles < budget; i++) {
          const uint32_t c0 = statCycles; const uint16_t pc = cc.pc;
          const bool r = w65f_run(&cc, 1);
          fprintf(stderr, "I %04X %02X %02X %02X  @%u +%u  a=%02X x=%02X y=%02X s=%02X p=%02X%s\n", pc, ram[pc],
                  ram[(pc + 1) & 0xFFFF], ram[(pc + 2) & 0xFFFF], c0, statCycles - c0, cc.a, cc.x, cc.y, cc.s, cc.p, r ? "" : " (stop)");
          if (!r) break;
        }
      }
      cur = &sA; ram = sA.ar; sA.nlog = 0; statCycles = 0;
      const bool ra = jitRun(&ca, budget);
      const uint32_t cycA = statCycles;
      cur = &sB; ram = sB.ar; sB.nlog = 0; statCycles = 0;
      const bool rb = w65f_run(&cb, ra ? cycA : cycA + 1);
      const uint32_t cycB = statCycles;
      batches++;
      // w65f_run() starting (or jumping) into a page's last 3 bytes gathers 4 bytes: with the next page unmapped
      // it leaves even a 1 byte instruction to the full core. Either side may stop at such a spot first.
#define GATHER_QUIRK(c, r) (!(r) && ((c).pc & 0xFF) >= 0xFD && !RDT(&sA)[(((c).pc >> 8) + 1) & 0xFF])
      if (!sameSide(&ca, &cb, ra, rb, cycA, cycB) && (GATHER_QUIRK(ca, ra) || GATHER_QUIRK(cb, rb))) {
        quirks++;
        memcpy(sB.ar, sA.ar, 0x10000); cb = ca;
        if (rb != ra) { ca.pc = cb.pc = (uint16_t)(ca.pc + 3); continue; }
      } else if (!sameSide(&ca, &cb, ra, rb, cycA, cycB)) {
        fails++;
        printf("epoch %d batch %d: from pc=%04X a=%02X x=%02X y=%02X s=%02X p=%02X budget %u lines %u nmi_line %d\n", it, bt,
               before.pc, before.a, before.x, before.y, before.s, before.p, budget, lines, before.nmi_line);
        printf("  jit : %d pc=%04X a=%02X x=%02X y=%02X s=%02X p=%02X pend=%d cyc=%u log=%u\n", ra, ca.pc, ca.a, ca.x,
               ca.y, ca.s, ca.p, ca.pend, cycA, sA.nlog);
        printf("  intp: %d pc=%04X a=%02X x=%02X y=%02X s=%02X p=%02X pend=%d cyc=%u log=%u\n", rb, cb.pc, cb.a, cb.x,
               cb.y, cb.s, cb.p, cb.pend, cycB, sB.nlog);
        for (uint32_t i = 0; i < sA.nlog || i < sB.nlog; i++) {
          if (i >= 2048) break;
          const Acc* const x = &sA.log[i]; const Acc* const y = &sB.log[i];
          if (i >= sA.nlog || i >= sB.nlog || memcmp(x, y, sizeof *x)) {
            printf("  log %u: jit %c %04X %02X @%u | intp %c %04X %02X @%u\n", i, i < sA.nlog ? x->kind : '-', x->a, x->v,
                   x->t, i < sB.nlog ? y->kind : '-', y->a, y->v, y->t);
            break;
          }
        }
        for (int i = 0; i < 0x10000; i++)
          if (sA.ar[i] != sB.ar[i]) { printf("  ram %04X: jit %02X intp %02X\n", i, sA.ar[i], sB.ar[i]); break; }
        dumpCode();
        // carry on from the same state
        memcpy(sB.ar, sA.ar, 0x10000); cb = ca;
      }
      if (!ra) {  // the full core is next: go elsewhere
        bails++;
        ca.pc = cb.pc = (uint16_t)(nCode ? (codePages[rnd() % nCode] << 8 | (rnd() & 0xFF)) : rnd());
        ca.pend = cb.pend = 0; ca.nmi_line = cb.nmi_line = false;
      }
      if (ra && sA.nlog && sA.log[sA.nlog < 2048 ? sA.nlog - 1 : 0].kind == 'W') stops++;
    }
  }
  printf("batches %u (lines LOW in %u), bails %u, I/O stops %u, gather quirks %u, fails %u\n", batches, linesLow, bails, stops, quirks, fails);
  printf("JIT: blocks %u, flushes %u, interpreted %u, misses %u\n", jitStatBlocks, jitStatFlushes, jitStatInterp, jitStatMiss);
  printf("translated, not covered:");
  for (int o = 0; o < 256; o++) if (jitMode[o] && !jitCovered[o]) printf(" %02X", o);
  printf("\n");
  return fails != 0;
}
