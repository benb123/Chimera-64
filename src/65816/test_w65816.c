// SPDX-License-Identifier: GPL-3.0-or-later
/* Test harness for w65816.c: cycle counts, ALU, interrupts, async reads, RDY. */
#include "w65816.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static uint8_t *mem;
static int fails, checks;
static unsigned rng = 12345;
static int async_mode;   /* 1: random read latency */
static int stall_mode;   /* 1: random RDY low periods */

static void put(uint32_t a, int n, ...)
{
    va_list ap; va_start(ap, n);
    for (int i = 0; i < n; i++) mem[a + i] = (uint8_t)va_arg(ap, int);
    va_end(ap);
}

static void cpu_init(w65_t *c, int e, uint8_t p)
{
    memset(c, 0, sizeof *c);
    memset(mem, 0, 1 << 24);
    c->e = e; c->p = p; c->s = 0x01FF; c->pc = 0x2000;
    if (e) c->p |= 0x30;
    w65_start_at(c, 0, 0x2000);
}

/* Run until `nsync` opcode fetches have been seen (the last one is NOT
 * executed).  Returns total cycles including the first fetch up to, but not
 * including, the final SYNC cycle. */
static int run(w65_t *c, int nsync)
{
    w65_bus_t b; int syncs = 0, n = 0, delay = 0, guard = 0;
    for (;;) {
        if (++guard > 2000000) { printf("runaway\n"); exit(2); }
        if (stall_mode && !(rng = rng * 1103515245u + 12345u, (rng >> 16) & 3)) w65_set_rdy(c, false);
        else if (stall_mode && ((rng >> 18) & 1)) w65_set_rdy(c, true);
        if (!stall_mode) w65_set_rdy(c, true);
        w65_step_t r = w65_step(c, &b);
        if (r == W65_STEP_WAIT_DATA) {
            if (async_mode && delay > 0) { delay--; continue; }
            w65_data(c, mem[b.addr]);   /* b still holds the read from last cycle */
            continue;
        }
        if (r == W65_STEP_STALL_RDY) {
            if (stall_mode && (rng & 1)) w65_set_rdy(c, true);
            continue;
        }
        if (r == W65_STEP_STOPPED) return n;
        if ((b.flags & W65_SYNC) == W65_SYNC) {
            if (++syncs == nsync) return n;
        }
        n++;
        if (b.type == W65_CYC_WRITE) mem[b.addr] = b.data;
        if (b.type == W65_CYC_READ && async_mode) { rng = rng * 1103515245u + 12345u; delay = (rng >> 16) % 5; }
    }
}

static void check(const char *name, long got, long exp)
{
    checks++;
    if (got != exp) { fails++; printf("FAIL %-34s got %ld expected %ld\n", name, got, exp); }
}

#define CYCN(name, exp, E, P, ns, setup)                               \
    do { w65_t cpu; cpu_init(&cpu, E, P); setup; check(name, run(&cpu, ns), exp); } while (0)
#define CYC(name, exp, E, P, setup)                                    \
    do { w65_t cpu; cpu_init(&cpu, E, P); setup; check(name, run(&cpu, 2), exp); } while (0)

int main(void)
{
    mem = calloc(1 << 24, 1);

    /* ===== emulation mode cycle counts (6502 compatible) ===== */
    CYC("E NOP",              2, 1, 0, put(0x2000,1,0xEA));
    CYC("E LDA #",            2, 1, 0, put(0x2000,2,0xA9,1));
    CYC("E LDA zp",           3, 1, 0, put(0x2000,2,0xA5,1));
    CYC("E LDA zp,X",         4, 1, 0, put(0x2000,2,0xB5,1));
    CYC("E LDA abs",          4, 1, 0, put(0x2000,3,0xAD,0,0x30));
    CYC("E LDA abs,X nocross",4, 1, 0, put(0x2000,3,0xBD,0x10,0x30); cpu.x=1);
    CYC("E LDA abs,X cross",  5, 1, 0, put(0x2000,3,0xBD,0xF0,0x30); cpu.x=0x20);
    CYC("E STA abs,X",        5, 1, 0, put(0x2000,3,0x9D,0x10,0x30));
    CYC("E INC zp",           5, 1, 0, put(0x2000,2,0xE6,1));
    CYC("E INC abs",          6, 1, 0, put(0x2000,3,0xEE,0,0x30));
    CYC("E INC abs,X",        7, 1, 0, put(0x2000,3,0xFE,0,0x30));
    CYC("E LDA (zp),Y",       5, 1, 0, put(0x2000,2,0xB1,0x10); put(0x10,2,0x00,0x30));
    CYC("E LDA (zp),Y cross", 6, 1, 0, put(0x2000,2,0xB1,0x10); put(0x10,2,0xF0,0x30); cpu.y=0x20);
    CYC("E STA (zp),Y",       6, 1, 0, put(0x2000,2,0x91,0x10));
    CYC("E LDA (zp,X)",       6, 1, 0, put(0x2000,2,0xA1,0x10));
    CYC("E JSR",              6, 1, 0, put(0x2000,3,0x20,0,0x30));
    CYC("E RTS",              6, 1, 0, put(0x2000,1,0x60); cpu.s=0x1FD; put(0x1FE,2,0xFF,0x2F));
    CYC("E JMP abs",          3, 1, 0, put(0x2000,3,0x4C,0,0x30));
    CYC("E JMP (abs)",        5, 1, 0, put(0x2000,3,0x6C,0,0x30));
    CYC("E BRK",              7, 1, 0, put(0x2000,2,0x00,0));
    CYC("E RTI",              6, 1, 0, put(0x2000,1,0x40); cpu.s=0x1FC);
    CYC("E PHA",              3, 1, 0, put(0x2000,1,0x48));
    CYC("E PLA",              4, 1, 0, put(0x2000,1,0x68); cpu.s=0x1FE);
    CYC("E PHP",              3, 1, 0, put(0x2000,1,0x08));
    CYC("E PLP",              4, 1, 0, put(0x2000,1,0x28); cpu.s=0x1FE);
    CYC("E BNE not taken",    2, 1, 0x02, put(0x2000,2,0xD0,5));
    CYC("E BNE taken",        3, 1, 0, put(0x2000,2,0xD0,5));
    CYC("E BNE taken+cross",  4, 1, 0, put(0x20FC,2,0xD0,5); w65_start_at(&cpu,0,0x20FC));
    CYC("E BNE taken same page", 3, 1, 0, put(0x20FE,2,0xD0,5); w65_start_at(&cpu,0,0x20FE));
    CYC("E IRQ-free LDA #",   2, 1, 0, put(0x2000,2,0xA9,1));

    /* ===== native mode, 16 bit M/X ===== */
    CYC("N LDA #16",          3, 0, 0, put(0x2000,3,0xA9,1,2));
    CYC("N LDA #8 (M=1)",     2, 0, 0x20, put(0x2000,2,0xA9,1));
    CYC("N LDA abs 16",       5, 0, 0, put(0x2000,3,0xAD,0,0x30));
    CYC("N INC abs 16",       8, 0, 0, put(0x2000,3,0xEE,0,0x30));
    CYC("N INC abs 8",        6, 0, 0x20, put(0x2000,3,0xEE,0,0x30));
    CYC("N LDA abs,X x16",    6, 0, 0, put(0x2000,3,0xBD,0,0x30));
    CYC("N LDA abs,X x8 nocr",4, 0, 0x30, put(0x2000,3,0xBD,0,0x30));
    CYC("N LDA dp 16",        4, 0, 0, put(0x2000,2,0xA5,1));
    CYC("N LDA dp 16 DL!=0",  5, 0, 0, put(0x2000,2,0xA5,1); cpu.d=1);
    CYC("N STA al 16",        6, 0, 0, put(0x2000,4,0x8F,0,0x30,0x01));
    CYC("N LDA al,X 8",       5, 0, 0x30, put(0x2000,4,0xBF,0,0x30,0x01));
    CYC("N LDA [dp] 8",       6, 0, 0x30, put(0x2000,2,0xA7,0x10));
    CYC("N LDA [dp],Y 16",    7, 0, 0, put(0x2000,2,0xB7,0x10));
    CYC("N LDA (dp) 8",       5, 0, 0x30, put(0x2000,2,0xB2,0x10));
    CYC("N LDA d,S 16",       5, 0, 0, put(0x2000,2,0xA3,1));
    CYC("N LDA (d,S),Y 16",   8, 0, 0, put(0x2000,2,0xB3,1));
    CYC("N JSL",              8, 0, 0, put(0x2000,4,0x22,0,0x30,0));
    CYC("N RTL",              6, 0, 0, put(0x2000,1,0x6B); cpu.s=0x1F0);
    CYC("N JSR (a,X)",        8, 0, 0, put(0x2000,3,0xFC,0,0x30));
    CYC("N JMP (a,X)",        6, 0, 0, put(0x2000,3,0x7C,0,0x30));
    CYC("N JML [a]",          6, 0, 0, put(0x2000,3,0xDC,0,0x30));
    CYC("N JML al",           4, 0, 0, put(0x2000,4,0x5C,0,0x30,0));
    CYC("N BRK",              8, 0, 0, put(0x2000,2,0x00,0));
    CYC("N COP",              8, 0, 0, put(0x2000,2,0x02,0));
    CYC("N RTI",              7, 0, 0, put(0x2000,1,0x40); cpu.s=0x1F0);
    CYC("N PHA 16",           4, 0, 0, put(0x2000,1,0x48));
    CYC("N PLA 16",           5, 0, 0, put(0x2000,1,0x68));
    CYC("N PHD",              4, 0, 0, put(0x2000,1,0x0B));
    CYC("N PLD",              5, 0, 0, put(0x2000,1,0x2B));
    CYC("N PEA",              5, 0, 0, put(0x2000,3,0xF4,1,2));
    CYC("N PEI",              6, 0, 0, put(0x2000,2,0xD4,0x10));
    CYC("N PER",              6, 0, 0, put(0x2000,3,0x62,1,0));
    CYC("N XBA",              3, 0, 0, put(0x2000,1,0xEB));
    CYC("N REP",              3, 0, 0, put(0x2000,2,0xC2,0x30));
    CYC("N WDM",              2, 0, 0, put(0x2000,2,0x42,0));
    CYC("N BRL",              4, 0, 0, put(0x2000,3,0x82,0x10,0));
    CYC("N BRA taken (no cross pen)", 3, 0, 0, put(0x20FE,2,0x80,5); w65_start_at(&cpu,0,0x20FE));
    CYC("N MVN (1 byte)",     7, 0, 0, put(0x2000,3,0x54,0,0); cpu.a=0);
    CYCN("N MVN (4 bytes)",  28, 0, 0, 5, put(0x2000,3,0x54,0,0); put(0x2003,1,0xEA); cpu.a=3);
    CYC("N TSB dp 16",        7, 0, 0, put(0x2000,2,0x04,1));
    CYC("N ASL abs,X 16",     9, 0, 0, put(0x2000,3,0x1E,0,0x30));

    /* ===== functional: ALU ===== */
    { w65_t c; cpu_init(&c,0,0x20|0x10); /* native, 8 bit */
      put(0x2000,8, 0xF8, 0x18, 0xA9,0x25, 0x69,0x38, 0xEA);   /* SED CLC LDA #25 ADC #38 */
      run(&c, 6); check("BCD 25+38=63", c.a & 0xFF, 0x63); check("BCD C clear", c.p & 1, 0); }
    { w65_t c; cpu_init(&c,0,0x30);
      put(0x2000,8, 0xF8, 0x18, 0xA9,0x99, 0x69,0x01, 0xEA);
      run(&c, 6); check("BCD 99+01=00", c.a & 0xFF, 0x00); check("BCD C set", c.p & 1, 1); check("BCD Z", !!(c.p&2), 1); }
    { w65_t c; cpu_init(&c,0,0x30);
      put(0x2000,8, 0xF8, 0x38, 0xA9,0x50, 0xE9,0x01, 0xEA);
      run(&c, 6); check("BCD 50-01=49", c.a & 0xFF, 0x49); check("BCD SBC C", c.p & 1, 1); }
    { w65_t c; cpu_init(&c,0,0x00); /* 16 bit */
      put(0x2000,8, 0xF8, 0x18, 0xA9,0x34,0x12, 0x69,0x21,0x43);
      put(0x2008,1,0xEA);
      run(&c, 5); check("BCD16 1234+4321", c.a, 0x5555); }
    { w65_t c; cpu_init(&c,0,0x30);
      put(0x2000,8, 0x18, 0xA9,0x50, 0x69,0x50, 0xEA);
      run(&c, 5); check("ADC 50+50 A", c.a & 0xFF, 0xA0); check("ADC 50+50 V", !!(c.p & 0x40), 1); check("ADC N", !!(c.p&0x80),1); }
    { w65_t c; cpu_init(&c,0,0x30);
      put(0x2000,8, 0x38, 0xA9,0x80, 0xE9,0x01, 0xEA);
      run(&c, 5); check("SBC 80-01 A", c.a & 0xFF, 0x7F); check("SBC 80-01 V", !!(c.p & 0x40), 1); }
    { w65_t c; cpu_init(&c,0,0x00); /* CMP 16 + LDX 16 + INX */
      put(0x2000,16, 0xA9,0x00,0x80, 0xC9,0x00,0x80, 0xA2,0xFF,0xFF, 0xE8, 0xEA);
      run(&c, 6); check("CMP16 Z", !!(c.p&2),1); check("INX16 wraps", c.x, 0); }

    /* XCE / REP / SEP / register width */
    { w65_t c; cpu_init(&c,1,0);
      put(0x2000,16, 0x18, 0xFB, 0xC2,0x30, 0xA9,0x34,0x12, 0xA2,0x78,0x56, 0xE2,0x10, 0xEA);
      run(&c, 7);
      check("XCE->native e", c.e, 0); check("REP LDA16", c.a, 0x1234); check("SEP x clears X high", c.x, 0x78); }
    { w65_t c; cpu_init(&c,0,0x00);
      put(0x2000,8, 0x38, 0xFB, 0xEA);   /* SEC XCE */
      c.x = 0x1234; c.y = 0xABCD; c.s = 0x4321;
      run(&c, 4);
      check("XCE->emu e", c.e, 1); check("emu X trunc", c.x, 0x34); check("emu S high", c.s, 0x0121); }

    /* RMW 16 bit ordering: high byte written first */
    { w65_t c; cpu_init(&c,0,0x00); put(0x2000,3,0xEE,0x00,0x30); put(0x3000,2,0xFF,0x00);
      w65_bus_t b; int w = 0; uint8_t order[2]; int guard = 0;
      w65_set_rdy(&c, true);
      while (w < 2 && guard++ < 100) {
        w65_step_t r = w65_step(&c,&b);
        if (r == W65_STEP_WAIT_DATA) w65_data(&c, mem[b.addr]);
        else if (r == W65_STEP_CYCLE && b.type == W65_CYC_WRITE) { order[w++] = (uint8_t)(b.addr & 0xFF); mem[b.addr]=b.data; }
      }
      check("RMW16 writes hi first", order[0], 0x01); check("RMW16 lo second", order[1], 0x00);
      check("INC16 result", mem[0x3000] | (mem[0x3001]<<8), 0x0100); }

    /* MVN copies */
    { w65_t c; cpu_init(&c,0,0x00);
      put(0x2000,9, 0xA9,0x03,0x00, 0xA2,0x00,0x30, 0xA0,0x00,0x40);
      put(0x2009,3, 0x54,0x01,0x01); put(0x200C,1,0xEA);
      put(0x13000,4, 1,2,3,4);
      run(&c, 8);
      check("MVN copy", mem[0x14000] | (mem[0x14001]<<8) | (mem[0x14002]<<16) | (mem[0x14003]<<24), 0x04030201);
      check("MVN DBR", c.dbr, 1); check("MVN A=FFFF", c.a, 0xFFFF); check("MVN X", c.x, 0x3004); }

    /* BRK / vectors / RTI roundtrip, emulation and native */
    { w65_t c; cpu_init(&c,1,0); put(0x2000,3,0x00,0xEA,0xEA); put(0xFFFE,2,0x00,0x50); put(0x5000,1,0x40);
      run(&c, 3); check("E BRK vector PC", c.pc, 0x2002 + 1 /* after fetch of 0x2002 */);
      check("E BRK I flag", !!(c.p&4), 0 /* restored by RTI */);
      check("E BRK pushed B", mem[0x1FD] & 0x10, 0x10); }
    { w65_t c; cpu_init(&c,0,0x30); put(0x2000,2,0x00,0xEA); put(0xFFE6,2,0x00,0x50);
      put(0x5000,1,0xEA); run(&c, 2);
      check("N BRK PBR pushed", mem[0x1FF], 0); check("N BRK PC lands", c.pc, 0x5001); }

    /* IRQ: level, masked by I, polled before last cycle */
    { w65_t c; cpu_init(&c,0,0x30); put(0x2000,4,0xEA,0xEA,0xEA,0xEA); put(0xFFEE,2,0x00,0x60);
      put(0x6000,1,0xEA);
      w65_set_irq(&c, true);
      int n = run(&c, 3);       /* NOP(2) + IRQ sequence(8) before handler opcode fetch */
      check("IRQ after NOP cycles", n, 2 + 8);
      check("IRQ PC at vector", c.pc, 0x6001);
      check("IRQ sets I", !!(c.p & 4), 1); }
    { w65_t c; cpu_init(&c,0,0x34); put(0x2000,4,0xEA,0xEA,0xEA,0xEA);
      w65_set_irq(&c, true); run(&c, 4); check("IRQ masked by I", c.pc, 0x2004); }
    { w65_t c; cpu_init(&c,0,0x34); put(0x2000,4,0x58,0xEA,0xEA,0xEA); put(0xFFEE,2,0x00,0x60);  /* CLI;NOP.. */
      w65_set_irq(&c, true); int n = run(&c, 4);
      check("CLI delays IRQ one instr", n, 2 + 2 + 8); }
    /* NMI edge */
    { w65_t c; cpu_init(&c,0,0x34); put(0x2000,4,0xEA,0xEA,0xEA,0xEA); put(0xFFEA,2,0x00,0x70); put(0x7000,1,0xEA);
      w65_set_nmi(&c, true); w65_set_nmi(&c, true);      /* only one edge */
      run(&c, 3); check("NMI vector", c.pc, 0x7001); }

    /* WAI wakes on IRQ even with I set, continues */
    { w65_t c; cpu_init(&c,0,0x34); put(0x2000,3,0xCB,0xEA,0xEA);
      w65_bus_t b; int idle = 0, guard = 0, syncs = 0;
      w65_set_rdy(&c, true);
      while (guard++ < 200 && syncs < 2) {
        if (guard == 50) w65_set_irq(&c, true);
        w65_step_t r = w65_step(&c, &b);
        if (r == W65_STEP_WAIT_DATA) { w65_data(&c, mem[b.addr]); continue; }
        if (r != W65_STEP_CYCLE) continue;
        if ((b.flags & W65_SYNC) == W65_SYNC) syncs++;
        if (c.wai) idle++;
      }
      check("WAI idled", idle > 10, 1); check("WAI resumed past", c.pc >= 0x2002, 1); }

    /* STP */
    { w65_t c; cpu_init(&c,0,0); put(0x2000,2,0xDB,0xEA); w65_bus_t b; int g=0; w65_step_t r;
      w65_set_rdy(&c,true);
      do { r = w65_step(&c,&b); if (r==W65_STEP_WAIT_DATA) w65_data(&c,mem[b.addr]); } while (r != W65_STEP_STOPPED && g++ < 50);
      check("STP stops", r, W65_STEP_STOPPED); }

    /* RESET sequence: 7 cycles, ends with vector read from FFFC */
    { w65_t c; memset(&c,0,sizeof c); memset(mem,0,1<<24); put(0xFFFC,2,0x00,0x80); put(0x8000,1,0xEA);
      w65_reset(&c);
      w65_set_rdy(&c, true);
      w65_bus_t b; int n = 0, syncs = 0, guard=0;
      while (syncs < 2 && guard++ < 100) {
        w65_step_t r = w65_step(&c,&b);
        if (r==W65_STEP_WAIT_DATA){ w65_data(&c,mem[b.addr]); continue; }
        if (b.flags & W65_VPB) { /* vector cycle */ }
        if ((b.flags & W65_SYNC)==W65_SYNC) syncs++;
        if (syncs==1 || (syncs==0)) n++;
        if (b.type == W65_CYC_WRITE) { check("reset does not write", 1, 0); }
      }
      check("RESET cycles to first opcode", n, 7); check("RESET PC", c.pc, 0x8001); }

    /* Async reads / RDY stalls must not change behaviour or cycle count */
    for (int pass = 0; pass < 3; pass++) {
        async_mode = (pass & 1); stall_mode = (pass == 2);
        w65_t c; cpu_init(&c,0,0);
        put(0x2000,3,0x22,0x00,0x30); put(0x2003,1,0x00);      /* JSL $003000 */
        put(0x3000,3,0xA9,0x34,0x12);                          /* LDA #$1234 */
        put(0x3003,3,0x8D,0x00,0x40);                          /* STA $4000 */
        put(0x3006,3,0xEE,0x00,0x40);                          /* INC $4000 */
        put(0x3009,1,0x6B);                                    /* RTL */
        put(0x2004,1,0xEA);
        run(&c, 6);
        char nm[64]; snprintf(nm, sizeof nm, "async/stall pass %d result", pass);
        check(nm, mem[0x4000] | (mem[0x4001]<<8), 0x1235);
        snprintf(nm, sizeof nm, "async/stall pass %d PC", pass);
        check(nm, c.pc, 0x2005);
    }
    async_mode = stall_mode = 0;

    /* RDY: writes proceed while RDY is low, reads are held */
    { w65_t c; cpu_init(&c,1,0); put(0x2000,3,0x8D,0x00,0x30); put(0x2003,1,0xEA); /* STA $3000 */
      w65_bus_t b; int got_write_while_stalled = 0, stalls = 0, cycles = 0;
      c.a = 0x5A;
      w65_set_rdy(&c, true);
      while (cycles < 3) {                 /* opcode, lo, hi */
          w65_step_t r = w65_step(&c,&b);
          if (r == W65_STEP_WAIT_DATA) w65_data(&c, mem[b.addr]); else cycles++;
      }
      w65_step_t r = w65_step(&c,&b);      /* answer the hi-byte read */
      if (r == W65_STEP_WAIT_DATA) w65_data(&c, mem[b.addr]);
      w65_set_rdy(&c, false);              /* BA goes low */
      r = w65_step(&c,&b);
      if (r == W65_STEP_CYCLE && b.type == W65_CYC_WRITE && b.data == 0x5A) got_write_while_stalled = 1;
      r = w65_step(&c,&b); if (r == W65_STEP_STALL_RDY) stalls++;
      r = w65_step(&c,&b); if (r == W65_STEP_STALL_RDY) stalls++;
      w65_set_rdy(&c, true);
      r = w65_step(&c,&b);
      check("write completes with RDY low", got_write_while_stalled, 1);
      check("read held while RDY low", stalls, 2);
      check("read released when RDY high", r, W65_STEP_CYCLE);
      check("released cycle is opcode fetch", (b.flags & W65_SYNC) == W65_SYNC, 1); }

    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
