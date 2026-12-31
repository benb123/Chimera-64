// SPDX-License-Identifier: GPL-3.0-or-later
// Host test (not built for the Pico): cc -O2 -o /tmp/test_m65fast test_m65fast.c && /tmp/test_m65fast
// Differential test: w65fast.h for the 6510 (W65F_NMOS) against the full m6502.h core, one instruction at a
// time, random states. Also counts the opcodes the fast interpreter runs itself.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#ifndef ITERS
#define ITERS 3000000  // random cases (tools/run_host_tests.sh passes fewer)
#endif
#define __not_in_flash_func(f) f

static uint8_t memA[65536], memB[65536];   // A: fast interpreter, B: full core
static void readRequest(uint8_t bank, uint16_t a);
static void writeData(uint8_t bank, uint16_t a, uint8_t d) { (void)bank; memB[a] = d; }
static void internalCycle(uint8_t bank, uint16_t a) { (void)bank; (void)a; }
static bool isIRQ(void) { return false; }
static bool isNMI(void) { return false; }
static bool isReset(void) { return false; }
#define W65_FETCH_RESPONSE()
#include "m6502.h"
static w65_t *curCpu;
static void readRequest(uint8_t bank, uint16_t a) { (void)bank; curCpu->din = memB[a]; }

// Host side of w65fast.h, on memA.
static uint8_t *ram = memA;
static uint32_t statCycles;
static uint8_t f_rd(uint16_t a, uint32_t c) { (void)c; return memA[a]; }
static bool f_wr(uint16_t a, uint8_t v, uint32_t c) { (void)c; memA[a] = v; return false; }
static bool f_slowRMW(uint16_t a) { return a < 2; }
// A copy of the page with junk after it: on the Pico the next page can be elsewhere (RAM, cart, ROM), so a fetch
// past a page's end must not happen (w65f_maxLen too small would read the junk).
static uint8_t pageCopy[256 + 8];
static const uint8_t *f_codePage(uint32_t p) { memcpy(pageCopy, memA + (p << 8), 256); memset(pageCopy + 256, 0xEE, 8); return pageCopy; }
#define F_LINES() 0xFFFFFFFFu
#define F_IRQ_LOW(g) (!((g) & 1))
#define F_NMI_LOW(g) (!((g) & 2))
#define F_NMI_BIT 2u
static bool f_extIrq(void) { return false; }
static bool f_irqConfirm(void) { return true; }
static bool f_extNmi(void) { return false; }
#define W65F_NMOS
#define W65F_THREADED
#include "../65816/w65fast.h"

static unsigned rng = 1;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

int main(void) {
  int fails = 0, ran = 0, bailed = 0, handled[256] = {0};
  for (int iter = 0; iter < ITERS && fails < 20; iter++) {
    w65_t a, b;
    memset(&a, 0, sizeof a);
    for (int i = 0; i < 65536; i++) memA[i] = (uint8_t)rnd();
    a.a = (uint8_t)rnd(); a.x = (uint8_t)rnd(); a.y = (uint8_t)rnd(); a.s = (uint8_t)rnd();
    a.p = (uint8_t)((rnd() | 0x10) & ~0x20); if (rnd() & 7) a.p &= ~0x08;  // decimal mostly off
    a.pc = (uint16_t)rnd();
    // Some cases: a NOP, then an instruction in the page's last 3 bytes (the code page is cached by then).
    const bool two = (iter & 7) == 3;
    if (two) { a.pc = (uint16_t)((a.pc & 0xFF00) | (0xFD + rnd() % 3)); memA[(uint16_t)(a.pc - 1)] = 0xEA; a.pc--; }
    memcpy(memB, memA, sizeof memA);
    b = a;

    const uint32_t cycBefore = statCycles;
    w65f_run(&a, two ? 3 : 1);
    const uint32_t fastCyc = statCycles - cycBefore;
    if (a.pc == b.pc && memcmp(memA, memB, sizeof memA) == 0 &&
        a.a == b.a && a.x == b.x && a.y == b.y && a.s == b.s && a.p == b.p) { bailed++; continue; }
    const uint8_t opc = memB[b.pc];
    handled[opc] = 1;
    curCpu = &b;
    b.cycles = 0;
    w65_exec(&b);
    if (two && fastCyc > b.cycles) w65_exec(&b);  // fast ran both (its cycles are more than the NOP's)
    ran++;
    if (fastCyc != b.cycles) {
      static int cycFails = 0;
      if (cycFails++ < 20) printf("op %02X: fast counted %u cycles, core %llu\n", opc, fastCyc, (unsigned long long)b.cycles);
      fails++;
    }
    if (a.pc != b.pc || a.a != b.a || a.x != b.x || a.y != b.y || a.s != b.s || a.p != b.p ||
        memcmp(memA, memB, sizeof memA)) {
      int at = -1; for (int i = 0; i < 65536; i++) if (memA[i] != memB[i]) { at = i; break; }
      printf("op %02X: fast pc=%04X a=%02X x=%02X y=%02X s=%02X p=%02X | core pc=%04X a=%02X x=%02X y=%02X s=%02X p=%02X mem@%d\n",
        opc, a.pc, a.a, a.x, a.y, a.s, a.p, b.pc, b.a, b.x, b.y, b.s, b.p, at);
      fails++;
    }
  }
  int nh = 0; for (int i = 0; i < 256; i++) nh += handled[i];
  printf("compared %d, bailed %d, opcodes covered %d, fails %d\nnot run fast:", ran, bailed, nh, fails);
  for (int i = 0; i < 256; i++) if (!handled[i]) printf(" %02X", i);
  printf("\n");
  return fails != 0;
}
