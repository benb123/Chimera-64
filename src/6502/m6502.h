// SPDX-License-Identifier: GPL-3.0-or-later AND Zlib
/*
 * w6502.h - 6502 / 6510 core (incl. undocumented opcodes), run-to-completion with bus callouts.
 *
 * Derived from the cycle-exact, tick based m6502.h (floooh/chips).  Same behaviour, but
 * w65_exec() executes ONE complete instruction as straight-line code instead of one
 * tick per call.  Every bus cycle of the real chip is still issued, in the real order,
 * through callouts that YOU provide, so the host can block in the middle of an
 * instruction (VIC-II BA low, cycle synchronisation ...).
 *
 * API-compatible with the w65816.h run-to-completion core (same names and hooks), so the
 * two can be swapped in the same main loop.  Include only one of them.
 *
 * Callouts (declare them BEFORE including this header, define them anywhere in the same
 * translation unit, e.g. as static inline functions after the include).  The 'bank'
 * argument is always 0 and is only there to keep the signatures identical to w65816.h:
 *
 *   void readRequest(uint8_t bank, uint16_t address);
 *        A READ cycle starts.  Afterwards the core executes W65_FETCH_RESPONSE(), which
 *        must end in w65_readDataReceived(cpu, data) (see below).
 *   void writeData(uint8_t bank, uint16_t address, uint8_t data);
 *        A WRITE cycle.  Fire and forget.
 *   void internalCycle(uint8_t bank, uint16_t address);
 *        A cycle in which the 6502 performs a "dummy" read whose data it ignores
 *        (implied/accumulator cycle 2, stack pull/push idle cycles, indexed page-fix
 *        cycles, the cycle before an indexed access ...).  You only need to burn the
 *        cycle (BA wait + cycle sync) - no bus read needed.  Define
 *        W65_REAL_DUMMY_READS to have these issued as real readRequest() calls instead
 *        (needed only if a dummy read of an I/O register has to have its side effect).
 *   bool isIRQ(void);    IRQ line asserted (level).
 *   bool isNMI(void);    NMI line asserted (level; the core detects the rising edge).
 *   bool isReset(void);  RESET asserted.  Used by w65_run() and while a JAM is hanging.
 *
 *   W65_FETCH_RESPONSE() - macro, evaluated right after every readRequest().  It must
 *        wait for the read data and hand it to the core:
 *          #define W65_FETCH_RESPONSE() { uint8_t d = readByteResult(); w65_readDataReceived(cpu, d); }
 *        (the core's pointer is called 'cpu' wherever the macro is expanded).  If you
 *        don't define it, the host must call w65_readDataReceived() from inside readRequest().
 *
 * Interrupts are sampled exactly like the tick core did: once per instruction, before
 * the last bus cycle (taken branches without page crossing: before cycle 2).  CLI/SEI/PLP
 * latency, branch quirks and the BRK/IRQ/NMI/RESET sequences are the same.  Because the
 * lines are only looked at about once per instruction, an NMI pulse must be longer than
 * one instruction (CIA2 NMIs and RESTORE are).
 *
 * The 6510 I/O port ($00/$01) is NOT handled here, do it in your read/write hooks.
 * Decimal mode is always on (it is on a 6510); define W65_NO_BCD for a Ricoh 2A03 style core.
 *
 * API
 *   w65_reset(&cpu)               zero the struct first; starts the 7 cycle reset sequence
 *   bool w65_exec(&cpu)           one instruction (or interrupt sequence)
 *   void w65_run(&cpu)            while (w65_exec(&cpu) && !isReset()) {}
 *   w65_readDataReceived(&cpu,d)  deliver the data of the outstanding readRequest()
 *
 * Optional macros (define before including):
 *   W65_NO_CYCLE_COUNT  do not maintain cpu->cycles
 *   W65_BOUNDARY_HOOK(cpu)  statement run at every instruction boundary
 *   W65_REAL_DUMMY_READS, W65_NO_BCD, W65_EXEC_ATTR (e.g. __not_in_flash_func(w65_exec) style attribute)
 *
 * The opcode table below was generated mechanically from the tick based m6502.h (one case per
 * opcode, each tick step turned into straight-line code followed by its bus callout).
 *
 * The original's licence (https://github.com/floooh/chips, chips/m6502.h). This is an altered version of it:
 *
 *   zlib/libpng license
 *
 *   Copyright (c) 2018 Andre Weissflog
 *   This software is provided 'as-is', without any express or implied warranty.
 *   In no event will the authors be held liable for any damages arising from the
 *   use of this software.
 *   Permission is granted to anyone to use this software for any purpose,
 *   including commercial applications, and to alter it and redistribute it
 *   freely, subject to the following restrictions:
 *       1. The origin of this software must not be misrepresented; you must not
 *       claim that you wrote the original software. If you use this software in a
 *       product, an acknowledgment in the product documentation would be
 *       appreciated but is not required.
 *       2. Altered source versions must be plainly marked as such, and must not
 *       be misrepresented as being the original software.
 *       3. This notice may not be removed or altered from any source
 *       distribution.
 */
#ifndef W6502_H
#define W6502_H
#ifdef W65816_H
#error "w6502.h and w65816.h share their API names, include only one of them"
#endif

#include <stdint.h>
#include <stdbool.h>

/* P register bits */
#define W65_P_C 0x01
#define W65_P_Z 0x02
#define W65_P_I 0x04
#define W65_P_D 0x08
#define W65_P_B 0x10
#define W65_P_X 0x20
#define W65_P_V 0x40
#define W65_P_N 0x80

/* pending interrupt kinds (same values as the tick core's brk_flags) */
#define W65_PEND_IRQ   1
#define W65_PEND_NMI   2
#define W65_PEND_RESET 4

#ifndef W65_FETCH_RESPONSE
#define W65_FETCH_RESPONSE() do {} while (0)
#endif
#ifndef W65_EXEC_ATTR
#define W65_EXEC_ATTR
#endif

typedef struct w65 {
    uint16_t pc;
    uint8_t  a, x, y, s, p;
    uint8_t  pend;          /* W65_PEND_*, decided before the last cycle of the previous instruction */
    bool     nmi_line;      /* last NMI level seen (edge detect) */
    uint8_t  din;           /* data of the last read */
#ifndef W65_NO_CYCLE_COUNT
    uint64_t cycles;        /* bus cycles issued */
#endif
} w65_t;

/* Deliver the data of the outstanding readRequest(). */
static inline void w65_readDataReceived(w65_t *cpu, uint8_t data) { cpu->din = data; }

/* ===================== implementation (internal, w65i_ prefix) ===================== */
#define W65I_AI static inline __attribute__((always_inline))

static const uint8_t w65i_nz[256] = {
    0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80
};

/* ---- ALU helpers, operating on the caller's locals ---- */
#ifndef W65_NO_BCD
__attribute__((noinline)) static void w65i_adc_bcd(uint8_t *a_, uint8_t *p_, uint8_t val)
{
    uint8_t A = *a_, P = *p_;
    uint8_t c = P & W65_P_C ? 1 : 0;
    P &= ~(W65_P_N | W65_P_V | W65_P_Z | W65_P_C);
    uint8_t al = (A & 0x0F) + (val & 0x0F) + c;
    if (al > 9) al += 6;
    uint8_t ah = (A >> 4) + (val >> 4) + (al > 0x0F);
    if (0 == (uint8_t)(A + val + c)) P |= W65_P_Z;
    else if (ah & 0x08) P |= W65_P_N;
    if (~(A ^ val) & (A ^ (ah << 4)) & 0x80) P |= W65_P_V;
    if (ah > 9) ah += 6;
    if (ah > 15) P |= W65_P_C;
    *a_ = (uint8_t)((ah << 4) | (al & 0x0F));
    *p_ = P;
}
__attribute__((noinline)) static void w65i_sbc_bcd(uint8_t *a_, uint8_t *p_, uint8_t val)
{
    uint8_t A = *a_, P = *p_;
    uint8_t c = P & W65_P_C ? 0 : 1;
    P &= ~(W65_P_N | W65_P_V | W65_P_Z | W65_P_C);
    uint16_t diff = A - val - c;
    uint8_t al = (A & 0x0F) - (val & 0x0F) - c;
    if ((int8_t)al < 0) al -= 6;
    uint8_t ah = (A >> 4) - (val >> 4) - ((int8_t)al < 0);
    if (0 == (uint8_t)diff) P |= W65_P_Z;
    else if (diff & 0x80) P |= W65_P_N;
    if ((A ^ val) & (A ^ diff) & 0x80) P |= W65_P_V;
    if (!(diff & 0xFF00)) P |= W65_P_C;
    if (ah & 0x80) ah -= 6;
    *a_ = (uint8_t)((ah << 4) | (al & 0x0F));
    *p_ = P;
}
#endif

W65I_AI void w65i_adc(uint8_t *a_, uint8_t *p_, uint8_t v)
{
#ifndef W65_NO_BCD
    if (__builtin_expect(*p_ & W65_P_D, 0)) { w65i_adc_bcd(a_, p_, v); return; }
#endif
    uint8_t a = *a_, p = *p_;
    uint16_t sum = (uint16_t)(a + v + (p & W65_P_C));
    *p_ = (uint8_t)((p & ~(W65_P_N | W65_P_Z | W65_P_V | W65_P_C)) | w65i_nz[sum & 0xFF] | (sum >> 8)
                    | (((a ^ sum) & (v ^ sum) & 0x80) >> 1));
    *a_ = (uint8_t)sum;
}
W65I_AI void w65i_sbc(uint8_t *a_, uint8_t *p_, uint8_t v)
{
#ifndef W65_NO_BCD
    if (__builtin_expect(*p_ & W65_P_D, 0)) { w65i_sbc_bcd(a_, p_, v); return; }
#endif
    uint8_t a = *a_, p = *p_;
    uint8_t nv = (uint8_t)~v;
    uint16_t sum = (uint16_t)(a + nv + (p & W65_P_C));
    *p_ = (uint8_t)((p & ~(W65_P_N | W65_P_Z | W65_P_V | W65_P_C)) | w65i_nz[sum & 0xFF] | (sum >> 8)
                    | (((a ^ sum) & (nv ^ sum) & 0x80) >> 1));
    *a_ = (uint8_t)sum;
}
W65I_AI void w65i_cmp(uint8_t *p_, uint8_t r, uint8_t v)
{
    *p_ = (uint8_t)((*p_ & ~(W65_P_N | W65_P_Z | W65_P_C)) | w65i_nz[(uint8_t)(r - v)] | (r >= v));
}
W65I_AI uint8_t w65i_asl(uint8_t *p_, uint8_t v)
{
    uint8_t r = (uint8_t)(v << 1);
    *p_ = (uint8_t)((*p_ & ~(W65_P_N | W65_P_Z | W65_P_C)) | w65i_nz[r] | (v >> 7));
    return r;
}
W65I_AI uint8_t w65i_lsr(uint8_t *p_, uint8_t v)
{
    uint8_t r = v >> 1;
    *p_ = (uint8_t)((*p_ & ~(W65_P_N | W65_P_Z | W65_P_C)) | w65i_nz[r] | (v & 1));
    return r;
}
W65I_AI uint8_t w65i_rol(uint8_t *p_, uint8_t v)
{
    uint8_t r = (uint8_t)((v << 1) | (*p_ & W65_P_C));
    *p_ = (uint8_t)((*p_ & ~(W65_P_N | W65_P_Z | W65_P_C)) | w65i_nz[r] | (v >> 7));
    return r;
}
W65I_AI uint8_t w65i_ror(uint8_t *p_, uint8_t v)
{
    uint8_t r = (uint8_t)((v >> 1) | ((*p_ & W65_P_C) << 7));
    *p_ = (uint8_t)((*p_ & ~(W65_P_N | W65_P_Z | W65_P_C)) | w65i_nz[r] | (v & 1));
    return r;
}
W65I_AI void w65i_bit(uint8_t a, uint8_t *p_, uint8_t v)
{
    *p_ = (uint8_t)((*p_ & ~(W65_P_N | W65_P_V | W65_P_Z)) | (v & (W65_P_N | W65_P_V)) | ((a & v) ? 0 : W65_P_Z));
}
/* undocumented ARR (as in the tick core / MAME) */
static void w65i_arr(uint8_t *a_, uint8_t *p_)
{
    uint8_t A = *a_, P = *p_;
    bool c = P & W65_P_C;
    P &= ~(W65_P_N | W65_P_V | W65_P_Z | W65_P_C);
#ifndef W65_NO_BCD
    if (*p_ & W65_P_D) {
        uint8_t a = A >> 1;
        if (c) a |= 0x80;
        P = (uint8_t)((P & ~(W65_P_N | W65_P_Z)) | w65i_nz[a]);
        if ((a ^ A) & 0x40) P |= W65_P_V;
        if ((A & 0xF) >= 5) a = ((a + 6) & 0xF) | (a & 0xF0);
        if ((A & 0xF0) >= 0x50) { a += 0x60; P |= W65_P_C; }
        *a_ = a; *p_ = P;
        return;
    }
#endif
    A >>= 1;
    if (c) A |= 0x80;
    P = (uint8_t)((P & ~(W65_P_N | W65_P_Z)) | w65i_nz[A]);
    if (A & 0x40) P |= W65_P_V | W65_P_C;
    if (A & 0x20) P ^= W65_P_V;
    *a_ = A; *p_ = P;
}
/* undocumented SBX: X = (A & X) - v, flags like CMP */
W65I_AI void w65i_sbx(const uint8_t *a_, uint8_t *x_, uint8_t *p_, uint8_t v)
{
    uint8_t t = (uint8_t)(*a_ & *x_);
    *p_ = (uint8_t)((*p_ & ~(W65_P_N | W65_P_Z | W65_P_C)) | w65i_nz[(uint8_t)(t - v)] | (t >= v));
    *x_ = (uint8_t)(t - v);
}

/* ---- interrupt polling ----
 * Called right before the last bus cycle of an instruction (the final call wins). */
W65I_AI void w65i_poll(w65_t *cpu, uint8_t p)
{
    bool irq = isIRQ();
    bool nmi = isNMI();
    if (__builtin_expect(irq | nmi | cpu->nmi_line, 0)) {
        uint8_t pend = cpu->pend;
        if (nmi && !cpu->nmi_line) pend |= W65_PEND_NMI;
        cpu->nmi_line = nmi;
        if (irq && !(p & W65_P_I)) pend |= W65_PEND_IRQ;
        cpu->pend = pend;
    }
}

/* ---- bus primitives (macros: they use the locals of w65_exec) ---- */
#ifndef W65_NO_CYCLE_COUNT
#define W65I_COUNT() (cyc++)
#else
#define W65I_COUNT() ((void)0)
#endif
#define W65I_RD(var, addr) do { W65I_COUNT(); readRequest(0, (uint16_t)(addr)); W65_FETCH_RESPONSE(); (var) = cpu->din; } while (0)
#define W65I_WR(addr, data) do { W65I_COUNT(); writeData(0, (uint16_t)(addr), (uint8_t)(data)); } while (0)
#ifdef W65_REAL_DUMMY_READS
#define W65I_DUMMY(addr) do { uint8_t dmy_; W65I_RD(dmy_, (addr)); (void)dmy_; } while (0)
#else
#define W65I_DUMMY(addr) do { W65I_COUNT(); internalCycle(0, (uint16_t)(addr)); } while (0)
#endif
/* Host hook: a taken branch without page crossing does not poll in its last cycle (the branch quirk),
 * so a host that re-polls after a stalled last cycle must not do it for this one. */
#ifndef W65_BRANCH_NO_REPOLL
#define W65_BRANCH_NO_REPOLL() ((void)0)
#endif
/* Host hook: a taken branch polls before cycle 2 (offset fetch). If that read was held by RDY the 6510
 * kept latching IRQ/NMI during the stall, so a host that tracks stalls re-polls here. */
/* Host hook: PLP's I change takes effect after its interrupt poll, also when its last cycle is held by RDY,
 * so a host that re-polls after a stalled last cycle does it here, with P from before the PLP. */
#ifndef W65_PLP_STALL_REPOLL
#define W65_PLP_STALL_REPOLL() ((void)0)
#endif
#ifndef W65_BRANCH_OFFSET_STALL_REPOLL
#define W65_BRANCH_OFFSET_STALL_REPOLL() ((void)0)
#endif
#define W65I_POLL()  w65i_poll(cpu, p)
#define W65I_POLL2() do { cpu->pend &= (uint8_t)~W65_PEND_IRQ; w65i_poll(cpu, p); } while (0)

#define W65I_NZ(v)     (p = (uint8_t)((p & ~(W65_P_N | W65_P_Z)) | w65i_nz[(uint8_t)(v)]))
#define W65I_ADC(v)    w65i_adc(&a, &p, (uint8_t)(v))
#define W65I_SBC(v)    w65i_sbc(&a, &p, (uint8_t)(v))
#define W65I_CMP(r, v) w65i_cmp(&p, (uint8_t)(r), (uint8_t)(v))
#define W65I_ASL(v)    w65i_asl(&p, (uint8_t)(v))
#define W65I_LSR(v)    w65i_lsr(&p, (uint8_t)(v))
#define W65I_ROL(v)    w65i_rol(&p, (uint8_t)(v))
#define W65I_ROR(v)    w65i_ror(&p, (uint8_t)(v))
#define W65I_BIT(v)    w65i_bit(a, &p, (uint8_t)(v))
#define W65I_ARR()     w65i_arr(&a, &p)
#define W65I_SBX(v)    w65i_sbx(&a, &x, &p, (uint8_t)(v))

/* ===================== the core ===================== */
W65_EXEC_ATTR static bool w65_exec(w65_t *cpu)
{
#ifdef W65_BOUNDARY_HOOK
    W65_BOUNDARY_HOOK(cpu);
#endif
    uint16_t pc = cpu->pc, ab, ad = 0;
    uint8_t a = cpu->a, x = cpu->x, y = cpu->y, s = cpu->s, p = cpu->p;
    uint8_t db, f = cpu->pend, opc;
#ifndef W65_NO_CYCLE_COUNT
    uint32_t cyc = 0;
#endif

    W65I_RD(opc, pc);                               /* cycle 1: opcode fetch */
    if (__builtin_expect(f != 0, 0)) {              /* IRQ / NMI / RESET: forced BRK, opcode discarded */
        cpu->pend = 0;
        p &= (uint8_t)~W65_P_B;
        goto brk_seq;
    }
    pc++;
    db = opc;
    (void)db; (void)ab; (void)ad; (void)x; (void)y;

    switch (opc) {
    case 0x00: /* BRK  */
        f = 0;
        goto brk_seq;
    case 0x01: /* ORA (zp,X) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a|=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x02: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x03: /* SLO (zp,X) (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ASL(ad);db=(uint8_t)(ad);a|=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x04: /* NOP zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_DUMMY(ab);
        break;
    case 0x05: /* ORA zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        a|=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x06: /* ASL zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ASL(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x07: /* SLO zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ASL(ad);db=(uint8_t)(ad);a|=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x08: /* PHP  */
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(0x0100|s--);db=(uint8_t)(p|W65_P_X);
        W65I_WR(ab, db);
        cpu->s = s;
        break;
    case 0x09: /* ORA # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a|=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x0A: /* ASLA  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        a=W65I_ASL(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x0B: /* ANC # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a&=db;W65I_NZ(a);if(a&0x80){p|=W65_P_C;}else{p&=~W65_P_C;}
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x0C: /* NOP abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_DUMMY(ab);
        break;
    case 0x0D: /* ORA abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a|=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x0E: /* ASL abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ASL(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x0F: /* SLO abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ASL(ad);db=(uint8_t)(ad);a|=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x10: /* BPL # */
        W65I_POLL();
        W65I_RD(db, pc); pc++;                    /* cycle 2: offset */
        if ((p&0x80)!=0x0) break;                 /* not taken */
        ad = (uint16_t)(pc + (int8_t)db);
        W65_BRANCH_OFFSET_STALL_REPOLL();          /* taken: poll was before cycle 2, a stalled cycle 2 keeps latching */
        W65I_DUMMY(pc);                           /* cycle 3 */
        if (((ad ^ pc) & 0xFF00) == 0) { pc = ad; W65_BRANCH_NO_REPOLL(); break; }   /* taken, same page: interrupt poll stays at cycle 2 */
        W65I_POLL2();
        W65I_DUMMY((uint16_t)((pc & 0xFF00) | (ad & 0xFF)));   /* cycle 4: page fix */
        pc = ad;
        break;
    case 0x11: /* ORA (zp),Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a|=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x12: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x13: /* SLO (zp),Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ASL(ad);db=(uint8_t)(ad);a|=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x14: /* NOP zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_DUMMY(ab);
        break;
    case 0x15: /* ORA zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        a|=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x16: /* ASL zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ASL(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x17: /* SLO zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ASL(ad);db=(uint8_t)(ad);a|=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x18: /* CLC  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        p&=~0x1;
        cpu->p = p;
        break;
    case 0x19: /* ORA abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a|=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x1A: /* NOP  (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        break;
    case 0x1B: /* SLO abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ASL(ad);db=(uint8_t)(ad);a|=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x1C: /* NOP abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_DUMMY(ab);
        }
        break;
    case 0x1D: /* ORA abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_RD(db, ab);
        }
        a|=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x1E: /* ASL abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ASL(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x1F: /* SLO abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ASL(ad);db=(uint8_t)(ad);a|=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x20: /* JSR  */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(0x0100|s);ad=db;
        W65I_DUMMY(ab);
        ab=(uint16_t)(0x0100|s--);db=(uint8_t)(pc>>8);
        W65I_WR(ab, db);
        ab=(uint16_t)(0x0100|s--);db=(uint8_t)(pc);
        W65I_WR(ab, db);
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_RD(db, ab);
        pc=(db<<8)|ad;
        cpu->s = s;
        break;
    case 0x21: /* AND (zp,X) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a&=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x22: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x23: /* RLA (zp,X) (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROL(ad);db=(uint8_t)(ad);a&=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x24: /* BIT zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        W65I_BIT(db);
        cpu->p = p;
        break;
    case 0x25: /* AND zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        a&=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x26: /* ROL zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ROL(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x27: /* RLA zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROL(ad);db=(uint8_t)(ad);a&=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x28: /* PLP  */
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        ab=(uint16_t)(0x0100|s++);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(0x0100|s);
        W65I_RD(db, ab);
        W65_PLP_STALL_REPOLL();                   /* stalled last cycle: re-poll with the old I */
        p=(db|W65_P_B)&~W65_P_X;
        cpu->p = p;
        cpu->s = s;
        break;
    case 0x29: /* AND # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a&=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x2A: /* ROLA  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        a=W65I_ROL(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x2B: /* ANC # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a&=db;W65I_NZ(a);if(a&0x80){p|=W65_P_C;}else{p&=~W65_P_C;}
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x2C: /* BIT abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_BIT(db);
        cpu->p = p;
        break;
    case 0x2D: /* AND abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a&=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x2E: /* ROL abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ROL(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x2F: /* RLA abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROL(ad);db=(uint8_t)(ad);a&=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x30: /* BMI # */
        W65I_POLL();
        W65I_RD(db, pc); pc++;                    /* cycle 2: offset */
        if ((p&0x80)!=0x80) break;                 /* not taken */
        ad = (uint16_t)(pc + (int8_t)db);
        W65_BRANCH_OFFSET_STALL_REPOLL();          /* taken: poll was before cycle 2, a stalled cycle 2 keeps latching */
        W65I_DUMMY(pc);                           /* cycle 3 */
        if (((ad ^ pc) & 0xFF00) == 0) { pc = ad; W65_BRANCH_NO_REPOLL(); break; }   /* taken, same page: interrupt poll stays at cycle 2 */
        W65I_POLL2();
        W65I_DUMMY((uint16_t)((pc & 0xFF00) | (ad & 0xFF)));   /* cycle 4: page fix */
        pc = ad;
        break;
    case 0x31: /* AND (zp),Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a&=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x32: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x33: /* RLA (zp),Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROL(ad);db=(uint8_t)(ad);a&=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x34: /* NOP zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_DUMMY(ab);
        break;
    case 0x35: /* AND zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        a&=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x36: /* ROL zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ROL(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x37: /* RLA zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROL(ad);db=(uint8_t)(ad);a&=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x38: /* SEC  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        p|=0x1;
        cpu->p = p;
        break;
    case 0x39: /* AND abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a&=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x3A: /* NOP  (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        break;
    case 0x3B: /* RLA abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROL(ad);db=(uint8_t)(ad);a&=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x3C: /* NOP abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_DUMMY(ab);
        }
        break;
    case 0x3D: /* AND abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_RD(db, ab);
        }
        a&=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x3E: /* ROL abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ROL(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x3F: /* RLA abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROL(ad);db=(uint8_t)(ad);a&=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x40: /* RTI  */
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        ab=(uint16_t)(0x0100|s++);
        W65I_DUMMY(ab);
        ab=(uint16_t)(0x0100|s++);
        W65I_RD(db, ab);
        ab=(uint16_t)(0x0100|s++);p=(db|W65_P_B)&~W65_P_X;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(0x0100|s);ad=db;
        W65I_RD(db, ab);
        pc=(db<<8)|ad;
        cpu->p = p;
        cpu->s = s;
        break;
    case 0x41: /* EOR (zp,X) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a^=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x42: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x43: /* SRE (zp,X) (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_LSR(ad);db=(uint8_t)(ad);a^=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x44: /* NOP zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_DUMMY(ab);
        break;
    case 0x45: /* EOR zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        a^=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x46: /* LSR zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_LSR(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x47: /* SRE zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_LSR(ad);db=(uint8_t)(ad);a^=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x48: /* PHA  */
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(0x0100|s--);db=(uint8_t)(a);
        W65I_WR(ab, db);
        cpu->s = s;
        break;
    case 0x49: /* EOR # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a^=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x4A: /* LSRA  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        a=W65I_LSR(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x4B: /* ASR # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a&=db;a=W65I_LSR(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x4C: /* JMP  */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        pc=(db<<8)|ad;
        break;
    case 0x4D: /* EOR abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a^=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x4E: /* LSR abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_LSR(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x4F: /* SRE abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_LSR(ad);db=(uint8_t)(ad);a^=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x50: /* BVC # */
        W65I_POLL();
        W65I_RD(db, pc); pc++;                    /* cycle 2: offset */
        if ((p&0x40)!=0x0) break;                 /* not taken */
        ad = (uint16_t)(pc + (int8_t)db);
        W65_BRANCH_OFFSET_STALL_REPOLL();          /* taken: poll was before cycle 2, a stalled cycle 2 keeps latching */
        W65I_DUMMY(pc);                           /* cycle 3 */
        if (((ad ^ pc) & 0xFF00) == 0) { pc = ad; W65_BRANCH_NO_REPOLL(); break; }   /* taken, same page: interrupt poll stays at cycle 2 */
        W65I_POLL2();
        W65I_DUMMY((uint16_t)((pc & 0xFF00) | (ad & 0xFF)));   /* cycle 4: page fix */
        pc = ad;
        break;
    case 0x51: /* EOR (zp),Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a^=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x52: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x53: /* SRE (zp),Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_LSR(ad);db=(uint8_t)(ad);a^=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x54: /* NOP zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_DUMMY(ab);
        break;
    case 0x55: /* EOR zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        a^=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x56: /* LSR zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_LSR(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x57: /* SRE zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_LSR(ad);db=(uint8_t)(ad);a^=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x58: /* CLI  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        p&=~W65_P_I;
        cpu->p = p;
        break;
    case 0x59: /* EOR abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a^=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x5A: /* NOP  (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        break;
    case 0x5B: /* SRE abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_LSR(ad);db=(uint8_t)(ad);a^=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x5C: /* NOP abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_DUMMY(ab);
        }
        break;
    case 0x5D: /* EOR abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_RD(db, ab);
        }
        a^=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x5E: /* LSR abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_LSR(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x5F: /* SRE abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_LSR(ad);db=(uint8_t)(ad);a^=ad;W65I_NZ(a);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x60: /* RTS  */
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        ab=(uint16_t)(0x0100|s++);
        W65I_DUMMY(ab);
        ab=(uint16_t)(0x0100|s++);
        W65I_RD(db, ab);
        ab=(uint16_t)(0x0100|s);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        pc=(db<<8)|ad;ab=(uint16_t)(pc++);
        W65I_DUMMY(ab);
        cpu->s = s;
        break;
    case 0x61: /* ADC (zp,X) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_ADC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x62: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x63: /* RRA (zp,X) (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROR(ad);db=(uint8_t)(ad);W65I_ADC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x64: /* NOP zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_DUMMY(ab);
        break;
    case 0x65: /* ADC zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        W65I_ADC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x66: /* ROR zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ROR(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x67: /* RRA zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROR(ad);db=(uint8_t)(ad);W65I_ADC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x68: /* PLA  */
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        ab=(uint16_t)(0x0100|s++);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(0x0100|s);
        W65I_RD(db, ab);
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->s = s;
        break;
    case 0x69: /* ADC # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_ADC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x6A: /* RORA  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        a=W65I_ROR(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x6B: /* ARR # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a&=db;W65I_ARR();
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x6C: /* JMPI  */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((ad&0xFF00)|((ad+1)&0x00FF));ad=db;
        W65I_RD(db, ab);
        pc=(db<<8)|ad;
        break;
    case 0x6D: /* ADC abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_ADC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x6E: /* ROR abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ROR(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x6F: /* RRA abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROR(ad);db=(uint8_t)(ad);W65I_ADC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x70: /* BVS # */
        W65I_POLL();
        W65I_RD(db, pc); pc++;                    /* cycle 2: offset */
        if ((p&0x40)!=0x40) break;                 /* not taken */
        ad = (uint16_t)(pc + (int8_t)db);
        W65_BRANCH_OFFSET_STALL_REPOLL();          /* taken: poll was before cycle 2, a stalled cycle 2 keeps latching */
        W65I_DUMMY(pc);                           /* cycle 3 */
        if (((ad ^ pc) & 0xFF00) == 0) { pc = ad; W65_BRANCH_NO_REPOLL(); break; }   /* taken, same page: interrupt poll stays at cycle 2 */
        W65I_POLL2();
        W65I_DUMMY((uint16_t)((pc & 0xFF00) | (ad & 0xFF)));   /* cycle 4: page fix */
        pc = ad;
        break;
    case 0x71: /* ADC (zp),Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        W65I_ADC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x72: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x73: /* RRA (zp),Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROR(ad);db=(uint8_t)(ad);W65I_ADC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x74: /* NOP zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_DUMMY(ab);
        break;
    case 0x75: /* ADC zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        W65I_ADC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x76: /* ROR zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ROR(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x77: /* RRA zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROR(ad);db=(uint8_t)(ad);W65I_ADC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x78: /* SEI  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        p|=W65_P_I;
        cpu->p = p;
        break;
    case 0x79: /* ADC abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        W65I_ADC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x7A: /* NOP  (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        break;
    case 0x7B: /* RRA abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROR(ad);db=(uint8_t)(ad);W65I_ADC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x7C: /* NOP abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_DUMMY(ab);
        }
        break;
    case 0x7D: /* ADC abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_RD(db, ab);
        }
        W65I_ADC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x7E: /* ROR abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        db=(uint8_t)(W65I_ROR(ad));
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0x7F: /* RRA abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad=W65I_ROR(ad);db=(uint8_t)(ad);W65I_ADC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x80: /* NOP # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_DUMMY(ab);
        break;
    case 0x81: /* STA (zp,X) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);db=(uint8_t)(a);
        W65I_WR(ab, db);
        break;
    case 0x82: /* NOP # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_DUMMY(ab);
        break;
    case 0x83: /* SAX (zp,X) (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);db=(uint8_t)(a&x);
        W65I_WR(ab, db);
        break;
    case 0x84: /* STY zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);db=(uint8_t)(y);
        W65I_WR(ab, db);
        break;
    case 0x85: /* STA zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);db=(uint8_t)(a);
        W65I_WR(ab, db);
        break;
    case 0x86: /* STX zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);db=(uint8_t)(x);
        W65I_WR(ab, db);
        break;
    case 0x87: /* SAX zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);db=(uint8_t)(a&x);
        W65I_WR(ab, db);
        break;
    case 0x88: /* DEY  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        y--;W65I_NZ(y);
        cpu->p = p;
        cpu->y = y;
        break;
    case 0x89: /* NOP # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_DUMMY(ab);
        break;
    case 0x8A: /* TXA  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        a=x;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x8B: /* ANE # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a=(a|0xEE)&x&db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x8C: /* STY abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);db=(uint8_t)(y);
        W65I_WR(ab, db);
        break;
    case 0x8D: /* STA abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);db=(uint8_t)(a);
        W65I_WR(ab, db);
        break;
    case 0x8E: /* STX abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);db=(uint8_t)(x);
        W65I_WR(ab, db);
        break;
    case 0x8F: /* SAX abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);db=(uint8_t)(a&x);
        W65I_WR(ab, db);
        break;
    case 0x90: /* BCC # */
        W65I_POLL();
        W65I_RD(db, pc); pc++;                    /* cycle 2: offset */
        if ((p&0x1)!=0x0) break;                 /* not taken */
        ad = (uint16_t)(pc + (int8_t)db);
        W65_BRANCH_OFFSET_STALL_REPOLL();          /* taken: poll was before cycle 2, a stalled cycle 2 keeps latching */
        W65I_DUMMY(pc);                           /* cycle 3 */
        if (((ad ^ pc) & 0xFF00) == 0) { pc = ad; W65_BRANCH_NO_REPOLL(); break; }   /* taken, same page: interrupt poll stays at cycle 2 */
        W65I_POLL2();
        W65I_DUMMY((uint16_t)((pc & 0xFF00) | (ad & 0xFF)));   /* cycle 4: page fix */
        pc = ad;
        break;
    case 0x91: /* STA (zp),Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(ad+y);db=(uint8_t)(a);
        W65I_WR(ab, db);
        break;
    case 0x92: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0x93: /* SHA (zp),Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(ad+y);db=(uint8_t)(a&x&(uint8_t)((ab>>8)+1));
        W65I_WR(ab, db);
        break;
    case 0x94: /* STY zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);db=(uint8_t)(y);
        W65I_WR(ab, db);
        break;
    case 0x95: /* STA zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);db=(uint8_t)(a);
        W65I_WR(ab, db);
        break;
    case 0x96: /* STX zp,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+y)&0x00FF);db=(uint8_t)(x);
        W65I_WR(ab, db);
        break;
    case 0x97: /* SAX zp,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+y)&0x00FF);db=(uint8_t)(a&x);
        W65I_WR(ab, db);
        break;
    case 0x98: /* TYA  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        a=y;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0x99: /* STA abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(ad+y);db=(uint8_t)(a);
        W65I_WR(ab, db);
        break;
    case 0x9A: /* TXS  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        s=x;
        cpu->s = s;
        break;
    case 0x9B: /* SHS abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(ad+y);s=a&x;db=(uint8_t)(s&(uint8_t)((ab>>8)+1));
        W65I_WR(ab, db);
        cpu->s = s;
        break;
    case 0x9C: /* SHY abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(ad+x);db=(uint8_t)(y&(uint8_t)((ab>>8)+1));
        W65I_WR(ab, db);
        break;
    case 0x9D: /* STA abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(ad+x);db=(uint8_t)(a);
        W65I_WR(ab, db);
        break;
    case 0x9E: /* SHX abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(ad+y);db=(uint8_t)(x&(uint8_t)((ab>>8)+1));
        W65I_WR(ab, db);
        break;
    case 0x9F: /* SHA abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)(ad+y);db=(uint8_t)(a&x&(uint8_t)((ab>>8)+1));
        W65I_WR(ab, db);
        break;
    case 0xA0: /* LDY # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        y=db;W65I_NZ(y);
        cpu->p = p;
        cpu->y = y;
        break;
    case 0xA1: /* LDA (zp,X) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xA2: /* LDX # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        x=db;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xA3: /* LAX (zp,X) (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a=x=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xA4: /* LDY zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        y=db;W65I_NZ(y);
        cpu->p = p;
        cpu->y = y;
        break;
    case 0xA5: /* LDA zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xA6: /* LDX zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        x=db;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xA7: /* LAX zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        a=x=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xA8: /* TAY  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        y=a;W65I_NZ(y);
        cpu->p = p;
        cpu->y = y;
        break;
    case 0xA9: /* LDA # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xAA: /* TAX  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        x=a;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xAB: /* LXA # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        a=x=(a|0xEE)&db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xAC: /* LDY abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        y=db;W65I_NZ(y);
        cpu->p = p;
        cpu->y = y;
        break;
    case 0xAD: /* LDA abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xAE: /* LDX abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        x=db;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xAF: /* LAX abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        a=x=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xB0: /* BCS # */
        W65I_POLL();
        W65I_RD(db, pc); pc++;                    /* cycle 2: offset */
        if ((p&0x1)!=0x1) break;                 /* not taken */
        ad = (uint16_t)(pc + (int8_t)db);
        W65_BRANCH_OFFSET_STALL_REPOLL();          /* taken: poll was before cycle 2, a stalled cycle 2 keeps latching */
        W65I_DUMMY(pc);                           /* cycle 3 */
        if (((ad ^ pc) & 0xFF00) == 0) { pc = ad; W65_BRANCH_NO_REPOLL(); break; }   /* taken, same page: interrupt poll stays at cycle 2 */
        W65I_POLL2();
        W65I_DUMMY((uint16_t)((pc & 0xFF00) | (ad & 0xFF)));   /* cycle 4: page fix */
        pc = ad;
        break;
    case 0xB1: /* LDA (zp),Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xB2: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0xB3: /* LAX (zp),Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a=x=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xB4: /* LDY zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        y=db;W65I_NZ(y);
        cpu->p = p;
        cpu->y = y;
        break;
    case 0xB5: /* LDA zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xB6: /* LDX zp,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+y)&0x00FF);
        W65I_RD(db, ab);
        x=db;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xB7: /* LAX zp,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+y)&0x00FF);
        W65I_RD(db, ab);
        a=x=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xB8: /* CLV  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        p&=~0x40;
        cpu->p = p;
        break;
    case 0xB9: /* LDA abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xBA: /* TSX  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        x=s;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xBB: /* LAS abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a=x=s=db&s;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->s = s;
        cpu->x = x;
        break;
    case 0xBC: /* LDY abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_RD(db, ab);
        }
        y=db;W65I_NZ(y);
        cpu->p = p;
        cpu->y = y;
        break;
    case 0xBD: /* LDA abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_RD(db, ab);
        }
        a=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xBE: /* LDX abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        x=db;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xBF: /* LAX abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        a=x=db;W65I_NZ(a);
        cpu->a = a;
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xC0: /* CPY # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_CMP(y,db);
        cpu->p = p;
        break;
    case 0xC1: /* CMP (zp,X) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_CMP(a,db);
        cpu->p = p;
        break;
    case 0xC2: /* NOP # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_DUMMY(ab);
        break;
    case 0xC3: /* DCP (zp,X) (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);W65I_CMP(a,ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xC4: /* CPY zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        W65I_CMP(y,db);
        cpu->p = p;
        break;
    case 0xC5: /* CMP zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        W65I_CMP(a,db);
        cpu->p = p;
        break;
    case 0xC6: /* DEC zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xC7: /* DCP zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);W65I_CMP(a,ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xC8: /* INY  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        y++;W65I_NZ(y);
        cpu->p = p;
        cpu->y = y;
        break;
    case 0xC9: /* CMP # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_CMP(a,db);
        cpu->p = p;
        break;
    case 0xCA: /* DEX  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        x--;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xCB: /* SBX # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_SBX(db);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xCC: /* CPY abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_CMP(y,db);
        cpu->p = p;
        break;
    case 0xCD: /* CMP abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_CMP(a,db);
        cpu->p = p;
        break;
    case 0xCE: /* DEC abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xCF: /* DCP abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);W65I_CMP(a,ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xD0: /* BNE # */
        W65I_POLL();
        W65I_RD(db, pc); pc++;                    /* cycle 2: offset */
        if ((p&0x2)!=0x0) break;                 /* not taken */
        ad = (uint16_t)(pc + (int8_t)db);
        W65_BRANCH_OFFSET_STALL_REPOLL();          /* taken: poll was before cycle 2, a stalled cycle 2 keeps latching */
        W65I_DUMMY(pc);                           /* cycle 3 */
        if (((ad ^ pc) & 0xFF00) == 0) { pc = ad; W65_BRANCH_NO_REPOLL(); break; }   /* taken, same page: interrupt poll stays at cycle 2 */
        W65I_POLL2();
        W65I_DUMMY((uint16_t)((pc & 0xFF00) | (ad & 0xFF)));   /* cycle 4: page fix */
        pc = ad;
        break;
    case 0xD1: /* CMP (zp),Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        W65I_CMP(a,db);
        cpu->p = p;
        break;
    case 0xD2: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0xD3: /* DCP (zp),Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);W65I_CMP(a,ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xD4: /* NOP zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_DUMMY(ab);
        break;
    case 0xD5: /* CMP zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        W65I_CMP(a,db);
        cpu->p = p;
        break;
    case 0xD6: /* DEC zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xD7: /* DCP zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);W65I_CMP(a,ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xD8: /* CLD  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        p&=~0x8;
        cpu->p = p;
        break;
    case 0xD9: /* CMP abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        W65I_CMP(a,db);
        cpu->p = p;
        break;
    case 0xDA: /* NOP  (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        break;
    case 0xDB: /* DCP abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);W65I_CMP(a,ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xDC: /* NOP abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_DUMMY(ab);
        }
        break;
    case 0xDD: /* CMP abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_RD(db, ab);
        }
        W65I_CMP(a,db);
        cpu->p = p;
        break;
    case 0xDE: /* DEC abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xDF: /* DCP abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad--;W65I_NZ(ad);db=(uint8_t)(ad);W65I_CMP(a,ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xE0: /* CPX # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_CMP(x,db);
        cpu->p = p;
        break;
    case 0xE1: /* SBC (zp,X) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xE2: /* NOP # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_DUMMY(ab);
        break;
    case 0xE3: /* ISB (zp,X) (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ad=(ad+x)&0xFF;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;db=(uint8_t)(ad);W65I_SBC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xE4: /* CPX zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        W65I_CMP(x,db);
        cpu->p = p;
        break;
    case 0xE5: /* SBC zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xE6: /* INC zp */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;W65I_NZ(ad);db=(uint8_t)(ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xE7: /* ISB zp (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(db);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;db=(uint8_t)(ad);W65I_SBC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xE8: /* INX  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        x++;W65I_NZ(x);
        cpu->p = p;
        cpu->x = x;
        break;
    case 0xE9: /* SBC # */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xEA: /* NOP  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        break;
    case 0xEB: /* SBC # (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xEC: /* CPX abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_CMP(x,db);
        cpu->p = p;
        break;
    case 0xED: /* SBC abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        W65I_POLL();
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xEE: /* INC abs */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;W65I_NZ(ad);db=(uint8_t)(ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xEF: /* ISB abs (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ab=(uint16_t)((db<<8)|ad);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;db=(uint8_t)(ad);W65I_SBC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xF0: /* BEQ # */
        W65I_POLL();
        W65I_RD(db, pc); pc++;                    /* cycle 2: offset */
        if ((p&0x2)!=0x2) break;                 /* not taken */
        ad = (uint16_t)(pc + (int8_t)db);
        W65_BRANCH_OFFSET_STALL_REPOLL();          /* taken: poll was before cycle 2, a stalled cycle 2 keeps latching */
        W65I_DUMMY(pc);                           /* cycle 3 */
        if (((ad ^ pc) & 0xFF00) == 0) { pc = ad; W65_BRANCH_NO_REPOLL(); break; }   /* taken, same page: interrupt poll stays at cycle 2 */
        W65I_POLL2();
        W65I_DUMMY((uint16_t)((pc & 0xFF00) | (ad & 0xFF)));   /* cycle 4: page fix */
        pc = ad;
        break;
    case 0xF1: /* SBC (zp),Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xF2: /* JAM INVALID (undoc) */
        W65I_DUMMY(pc);
        for (;;) { W65I_DUMMY(0xFFFF); if (isReset()) break; }
        break;
    case 0xF3: /* ISB (zp),Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_RD(db, ab);
        ab=(uint16_t)((ad+1)&0xFF);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;db=(uint8_t)(ad);W65I_SBC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xF4: /* NOP zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_DUMMY(ab);
        break;
    case 0xF5: /* SBC zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        W65I_POLL();
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xF6: /* INC zp,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;W65I_NZ(ad);db=(uint8_t)(ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xF7: /* ISB zp,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ad=db;ab=(uint16_t)(ad);
        W65I_DUMMY(ab);
        ab=(uint16_t)((ad+x)&0x00FF);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;db=(uint8_t)(ad);W65I_SBC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xF8: /* SED  */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        p|=0x8;
        cpu->p = p;
        break;
    case 0xF9: /* SBC abs,Y */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        if (((ad & 0xFF) + y) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+y);
            W65I_RD(db, ab);
        }
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xFA: /* NOP  (undoc) */
        W65I_POLL();
        ab=(uint16_t)(pc);
        W65I_DUMMY(ab);
        break;
    case 0xFB: /* ISB abs,Y (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+y)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+y);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;db=(uint8_t)(ad);W65I_SBC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xFC: /* NOP abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_DUMMY(ab);
        }
        break;
    case 0xFD: /* SBC abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        if (((ad & 0xFF) + x) < 0x100) {   /* no page crossing: one cycle less */
            W65I_POLL();
            W65I_RD(db, ab);
        } else {
            W65I_DUMMY(ab);
            W65I_POLL();
            ab=(uint16_t)(ad+x);
            W65I_RD(db, ab);
        }
        W65I_SBC(db);
        cpu->a = a;
        cpu->p = p;
        break;
    case 0xFE: /* INC abs,X */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;W65I_NZ(ad);db=(uint8_t)(ad);
        W65I_WR(ab, db);
        cpu->p = p;
        break;
    case 0xFF: /* ISB abs,X (undoc) */
        ab=(uint16_t)(pc++);
        W65I_RD(db, ab);
        ab=(uint16_t)(pc++);ad=db;
        W65I_RD(db, ab);
        ad|=db<<8;ab=(uint16_t)((ad&0xFF00)|((ad+x)&0xFF));
        W65I_DUMMY(ab);
        ab=(uint16_t)(ad+x);
        W65I_RD(db, ab);
        ad=db;
        W65I_WR(ab, db);
        W65I_POLL();
        ad++;db=(uint8_t)(ad);W65I_SBC(ad);
        W65I_WR(ab, db);
        cpu->a = a;
        cpu->p = p;
        break;
    }
done:
    cpu->pc = pc;
#ifndef W65_NO_CYCLE_COUNT
    cpu->cycles += cyc;
#endif
    return true;

brk_seq:
    /* BRK / IRQ / NMI / RESET.  f: pending flags (0 = software BRK).  pc is already
     * incremented for BRK, not for interrupts.  RESET only reads the stack. */
    W65I_DUMMY(pc);                                 /* cycle 2 */
    if (!(f & (W65_PEND_IRQ | W65_PEND_NMI))) pc++;
    if (f & W65_PEND_RESET) W65I_DUMMY(0x0100 | s); else W65I_WR(0x0100 | s, pc >> 8);   /* cycle 3 */
    s--;
    if (f & W65_PEND_RESET) W65I_DUMMY(0x0100 | s); else W65I_WR(0x0100 | s, pc);        /* cycle 4 */
    s--;
    if (f & W65_PEND_RESET) { ad = 0xFFFC; W65I_DUMMY(0x0100 | s); }                       /* cycle 5 */
    else {
        /* NMI hijack: an NMI edge seen by the end of cycle 4 of a BRK/IRQ sequence makes it fetch the NMI
         * vector instead (the pushed P keeps its B flag). Poll NMI only: I is about to be set, and an IRQ
         * left pending here would be taken again straight after the handler's first instruction. */
        w65i_poll(cpu, (uint8_t)(p | W65_P_I));
        if (cpu->pend & W65_PEND_NMI) { f |= W65_PEND_NMI; cpu->pend &= (uint8_t)~W65_PEND_NMI; }
        W65I_WR(0x0100 | s, p | W65_P_X); ad = (f & W65_PEND_NMI) ? 0xFFFA : 0xFFFE;
    }
    s--;
    p |= (uint8_t)(W65_P_I | W65_P_B);
    W65I_RD(db, ad);                                /* cycle 6: vector low */
    /* No interrupt poll here: the first instruction of the handler always runs before another
     * interrupt is taken. An NMI arriving after the hijack window is seen by that instruction's poll
     * (VICE irqnmi test: polling here took it 3 cycles - one PHA - early). */
    {
        uint8_t lo = db;
        W65I_RD(db, (uint16_t)(ad + 1));            /* cycle 7: vector high */
        W65_BRANCH_NO_REPOLL();                     /* no stall re-poll either (see above) */
        pc = (uint16_t)((db << 8) | lo);
    }
    cpu->s = s;
    cpu->p = p;
    goto done;
}

/* Run until RESET is asserted. */
static inline void w65_run(w65_t *cpu)
{
    while (w65_exec(cpu) && !isReset()) { }
}

/* Start the CPU: the next w65_exec() performs the 7 cycle reset sequence.  Zero the struct first. */
static inline void w65_reset(w65_t *cpu)
{
    cpu->p = W65_P_Z;
    cpu->pend = W65_PEND_RESET;
    cpu->nmi_line = false;
}

#endif /* W6502_H */
