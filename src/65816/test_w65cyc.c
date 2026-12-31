// SPDX-License-Identifier: GPL-3.0-or-later
// Host test (not built for the Pico): cc -O2 -o /tmp/test_w65cyc test_w65cyc.c && /tmp/test_w65cyc
//
// w65cyc.h against the full w65816.h core, cycle by cycle: one instruction from random states (emulation mode,
// D=0, DBR=PBR=0, any P including decimal) and random memory, recording every bus cycle (read / write / internal,
// address, data) and every interrupt poll. The traces and the final states must be identical. The IRQ/NMI levels
// a poll sees are pseudo random by position in the trace, so different poll timing gives different decisions.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#ifndef ITERS
#define ITERS 3000000  // random cases (tools/run_host_tests.sh passes fewer)
#endif
#define __not_in_flash_func(f) f

typedef struct { char type; uint16_t addr; uint8_t data; } ev_t;
static ev_t trace[64];
static int ntrace;
static uint8_t *mem;
static uint8_t memA[65536], memB[65536];
static unsigned levelSeed;

static void ev(char t, uint16_t a, uint8_t d) { if (ntrace < 64) trace[ntrace] = (ev_t){ t, a, d }; ntrace++; }
static bool level(int salt) {  // the line level for the poll at this trace position
    unsigned h = (levelSeed ^ (unsigned)(ntrace * 2654435761u) ^ (unsigned)salt) * 2246822519u;
    return ((h >> 13) & 7) == 0;  // asserted 1 time in 8
}

static void readRequest(uint8_t bank, uint16_t a);
static void writeData(uint8_t bank, uint16_t a, uint8_t d) { (void)bank; ev('W', a, d); mem[a] = d; }
static void internalCycle(uint8_t bank, uint16_t a) { (void)bank; ev('I', a, 0); }
static bool isIRQ(void) { bool v = level(1); ev('P', 0, v); return v; }
static bool isNMI(void) { bool v = level(2); ev('N', 0, v); return v; }
static bool isReset(void) { return false; }
#define W65_FETCH_RESPONSE()
#include "w65816.h"
static w65_t *curCpu;
static void readRequest(uint8_t bank, uint16_t a) { (void)bank; ev('R', a, mem[a]); curCpu->din = mem[a]; }

static uint8_t C_RD(uint16_t a) { ev('R', a, mem[a]); return mem[a]; }
static void C_WR(uint16_t a, uint8_t v) { ev('W', a, v); mem[a] = v; }
static void C_IO(uint16_t a) { ev('I', a, 0); }
static bool C_IRQ(void) { return isIRQ(); }
static bool C_NMI(void) { return isNMI(); }
static int C_PEEK(uint16_t a) { return mem[a]; }
static bool C_STOP(uint16_t pc) { (void)pc; return false; }
#define C_INSN(pc)
#define C_INTR(nmi)
#define C_RD_NMI_ACK 0x100u   // (no CIA here: never set)
#include "w65cyc.h"

static unsigned rng = 7;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

static void show(const char *who, const ev_t *t, int n) {
    printf("  %s:", who);
    for (int i = 0; i < n && i < 64; i++) printf(" %c%04X:%02X", t[i].type, t[i].addr, t[i].data);
    printf("\n");
}

int main(void) {
    int fails = 0, ran = 0, bailed = 0, covered[257] = {0};
    ev_t ta[64];
    for (int iter = 0; iter < ITERS && fails < 10; iter++) {
        w65_t a;
        memset(&a, 0, sizeof a);
        for (int i = 0; i < 65536; i++) memA[i] = (uint8_t)rnd();
        a.e = true; a.a = (uint16_t)rnd(); a.x = (uint8_t)rnd(); a.y = (uint8_t)rnd();
        a.s = (uint16_t)(0x100 | (uint8_t)rnd());
        a.p = (uint8_t)(rnd() | 0x30);
        a.pc = (uint16_t)rnd();
        a.nmi_line = (rnd() & 3) == 0;
        if ((rnd() & 7) == 0) { a.poll = true; a.nmi_edge = (rnd() & 1) != 0; }  // an interrupt is taken first
        memcpy(memB, memA, sizeof memA);
        w65_t b = a;
        levelSeed = rnd();
        const int opc = a.poll ? 256 : memA[a.pc];  // 256: the interrupt entry

        mem = memA; ntrace = 0;
        const bool more = w65c_run(&a, 1);
        if (!more && ntrace == 0) { bailed++; continue; }  // not handled: the full core's job
        const int na = ntrace;
        memcpy(ta, trace, sizeof ta);

        mem = memB; ntrace = 0; curCpu = &b;
        w65_exec(&b);
        const int nb = ntrace;
        covered[opc] = 1;
        ran++;

        bool same = na == nb && memcmp(ta, trace, sizeof(ev_t) * (na < 64 ? na : 64)) == 0;
        same = same && a.pc == b.pc && a.a == b.a && a.x == b.x && a.y == b.y && a.s == b.s && a.p == b.p &&
               a.poll == b.poll && a.nmi_line == b.nmi_line && a.nmi_edge == b.nmi_edge &&
               memcmp(memA, memB, sizeof memA) == 0;
        if (!same) {
            printf("op %02X: cyc pc=%04X a=%04X x=%02X y=%02X s=%03X p=%02X poll=%d nl=%d ne=%d | "
                   "core pc=%04X a=%04X x=%02X y=%02X s=%03X p=%02X poll=%d nl=%d ne=%d\n",
                   opc, a.pc, a.a, a.x, a.y, a.s, a.p, a.poll, a.nmi_line, a.nmi_edge,
                   b.pc, b.a, b.x, b.y, b.s, b.p, b.poll, b.nmi_line, b.nmi_edge);
            show("cyc ", ta, na);
            show("core", trace, nb);
            fails++;
        }
    }
    int nc = 0;
    for (int i = 0; i < 256; i++) nc += covered[i];
    printf("compared %d instructions cycle by cycle, bailed %d, opcodes covered %d, interrupt entry %s, fails %d\n",
           ran, bailed, nc, covered[256] ? "yes" : "no", fails);
    return fails != 0;
}
