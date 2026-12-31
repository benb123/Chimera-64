// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * w65fast.h - fast (not cycle exact) interpreter for turbo (SuperCPU style): the 65816 in emulation mode, or with
 * W65F_NMOS defined the 6510 (m6502.h: JMP ($xxFF) wraps in its page, and the stable undocumented opcodes).
 *
 * Runs the documented 6502 opcodes in emulation mode as plain C: the CPU registers live in local variables
 * and each instruction is one switch case, with no per-cycle work. It covers what nearly all C64 software
 * runs. It stops (returns) before anything it doesn't handle, and the caller runs that one instruction on the
 * full w65816.h core, which has the exact semantics: interrupt entry, BRK, native mode, decimal mode ADC/SBC,
 * 65C02/65816-only opcodes, D or DBR or PBR not 0, and read-modify-write of I/O (its bus cycles matter).
 *
 * The 6510: the full m6502.h core runs interrupts, BRK, decimal mode ADC/SBC (and RRA, ISC, ARR), the unstable
 * undocumented opcodes, JAM and read-modify-write of I/O.
 *
 * Include after w65816.h (or m6502.h, with W65F_NMOS). The host provides, for bank 0:
 *   uint8_t f_rd(uint16_t a, uint32_t c)  read (any address). c: the batch's cycles to the instruction's start
 *   bool    f_wr(uint16_t a, uint8_t v, uint32_t c)  write (any address). Returns true if it was a slow (I/O) write: the
 *                                       batch then ends after this instruction, so the host sees any change.
 *   bool    f_slowRMW(uint16_t a)       true if a read-modify-write of a must go to the full core
 *   uint8_t f_rdl(uint32_t a, uint32_t c), bool f_wrl(uint32_t a, uint8_t v, uint32_t c)
 *                                       24 bit reads / writes (the 65816's long addressing; not W65F_NMOS)
 *   const uint8_t* f_codePage(uint32_t p)  page p's 256 bytes if reads come from memory (not I/O), else null
 *   uint8_t ram[]                       zero page and stack ($00/$01 are the 6510 port: read via f_rd)
 *   uint32_t F_LINES()                  a read of the interrupt lines; F_IRQ_LOW(g) / F_NMI_LOW(g) test it,
 *                                       F_NMI_BIT is NMI's bit in it
 *   bool    f_irqConfirm()              the IRQ line is LOW: is it still, once the host's bus has caught up?
 *   bool    f_extIrq(), f_extNmi()      other IRQ / NMI sources. Not run here while either is active (they only
 *                                       change in the host's slow paths, which end the batch)
 *   bool    F_DUE()                     optional: the host has work due: native mode's batch ends
 *   uint32_t statCycles                 cycles are added here: the full core's counts (test_w65fast.c checks them)
 */
#ifndef W65FAST_H
#define W65FAST_H

// Run instructions for about budget cycles in turbo. Returns true if it stopped at the budget (or after an I/O
// write), false if the next instruction is for the full core (or it couldn't start: a state it doesn't handle).
// Not inlined: it needs the registers to itself (inlined into the emulator loop it kept A, P etc. on the stack).
// The values live across the loop are kept to pc A X Y S P nz cyc, to fit the callee saved registers.
#define W65F_STOP 0x80000000u  // in cyc: end the batch after this instruction
#ifndef F_DUE
#define F_DUE() false
#endif
#ifndef W65F_NMOS
// ---- Native mode (E=0): the full core's own instruction code (w65816_ops.inc), with memory accessed directly
// (f_rdl / f_wrl) and its bus cycles counted instead of issued: the same results and cycle counts, without the
// per-cycle callouts. Interrupts and BRK, COP, WAI, STP go to the full core; it stops when XCE gives emulation mode.
static inline uint8_t w65fn_rd(uint32_t *cyc, uint32_t a) {
    const uint8_t v = f_rdl(a & 0xFFFFFF, *cyc & ~W65F_STOP);
    (*cyc)++;
    return v;
}
static inline void w65fn_wr(uint32_t *cyc, uint32_t a, uint8_t v) {
    if (f_wrl(a & 0xFFFFFF, v, *cyc & ~W65F_STOP)) *cyc |= W65F_STOP;  // I/O: end the batch after this one
    (*cyc)++;
}

// Native mode that runs as emulation mode does, in w65f_run(): 8 bit A and X/Y, D DBR PBR 0, S in page 1. The
// differences from emulation mode (no wraps in the direct page or page 1, TXS, RTI, PLP/REP widening, branch
// cycles) bail to the full core or end the batch. SuperCPU games run like this (Metal Dust).
static inline bool w65f_native8(const w65_t *c) {
    return (c->p & 0x30) == 0x30 && (c->s >> 8) == 1 && !c->d && !c->dbr && !c->pbr;
}

// The rest of native mode: w65fnative.h (its own file, emulator65816native.cpp). It calls the general w65fn_run() here
// for what it leaves out. Host: bool w65fNative(w65_t *c, uint32_t budget).
#ifndef W65F_NATIVE
bool w65fNative(uint32_t budget);
#define W65F_NATIVE(c, budget) w65fNative(budget)
#endif

static bool __attribute__((noinline)) __not_in_flash_func(w65fn_run)(w65_t *c, uint32_t budget)
{
    if (c->poll || c->reset_pending || c->stopped || c->nmi_edge || f_extIrq() || f_extNmi()) return false;
    uint32_t cyc = 0;
    bool needCore = false;
    // NMI is an edge: a line still LOW is ignored until it has been HIGH (as w65f_run()).
    uint32_t nmiIgnore = 0;
    if (c->nmi_line) {
        if (F_NMI_LOW(F_LINES())) {
            nmiIgnore = F_NMI_BIT;
            if (budget > 100) budget = 100;
        } else {
            c->nmi_line = false;
        }
    }
    uint8_t opc, op, md, cls, fl;
    bool wide, snew, wrap16;
    uint32_t ea;
    w65i_ins_t ins;

#pragma push_macro("RD")
#pragma push_macro("WR")
#pragma push_macro("IO")
#pragma push_macro("POLL")
#pragma push_macro("ARG")
#pragma push_macro("PCA")
#undef PCA
#define PCA()     ((((uint32_t)c->pbr) << 16) | c->pc)
#undef RD
#undef WR
#undef IO
#undef POLL
#undef ARG
#define RD(a)     w65fn_rd(&cyc, (a))
#define WR(a, v)  w65fn_wr(&cyc, (a), (v))
#define IO(a)     ((void)(a), cyc++)
#define POLL()    ((void)0)
#define ARG()     (c->pc++, w65fn_rd(&cyc, (((uint32_t)c->pbr) << 16) | (uint16_t)(c->pc - 1)))
#define PUSH(v)   do { WR(c->s, (v)); c->s = w65i_s_dec(c, snew); } while (0)
#define PULL()    (c->s = w65i_s_inc(c, snew), RD(c->s))
#define W65O_DONE continue

    // Until emulation mode, or a state the 8 bit fast path below takes (w65f_native8()).
    while (cyc < budget && !c->e && !w65f_native8(c)) {  // cyc < budget is also false once W65F_STOP is set
        if (__builtin_expect(F_DUE(), 0) && cyc) break;
        const uint32_t g = F_LINES() | nmiIgnore;
        if (__builtin_expect(F_NMI_LOW(g), 0)) { c->nmi_line = true; c->nmi_edge = true; c->poll = true; needCore = true; break; }
        if (!(c->p & W65_P_I) && F_IRQ_LOW(g) && f_irqConfirm()) { c->poll = true; needCore = true; break; }
        if (__builtin_expect(c->pc == 0xE444 && !c->pbr, 0)) { needCore = true; break; }  // the welcome screen hook
        opc = RD(PCA());
        if (__builtin_expect(opc == 0x00 || opc == 0x02 || opc == 0xCB || opc == 0xDB, 0)) {  // BRK COP WAI STP
            cyc--;
            needCore = true;
            break;
        }
        c->pc++;
#include "w65816_ops.inc"
    }

#undef W65O_DONE
#undef PUSH
#undef PULL
#pragma pop_macro("RD")
#pragma pop_macro("WR")
#pragma pop_macro("IO")
#pragma pop_macro("POLL")
#pragma pop_macro("ARG")
#undef PCA
#pragma pop_macro("PCA")

    statCycles += cyc & ~W65F_STOP;
    return !needCore;
}
#endif

// The most bytes an instruction can have, by opcode: the NMOS 6502 (undocumented ones too) and the 65816 with 8 bit
// A/X/Y. At a page's end it says if the instruction still fits in the page (too big only costs a gather).
static const uint8_t w65f_maxLen[256] = {
    2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 2, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 3, 3, 3, 3, 4,
    3, 2, 4, 2, 2, 2, 2, 2, 1, 2, 1, 2, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 3, 3, 3, 3, 4,
    1, 2, 2, 2, 3, 2, 2, 2, 1, 2, 1, 2, 3, 3, 3, 4, 2, 2, 2, 2, 3, 2, 2, 2, 1, 3, 1, 3, 4, 3, 3, 4,
    1, 2, 3, 2, 2, 2, 2, 2, 1, 2, 1, 2, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 3, 3, 3, 3, 4,
    2, 2, 3, 2, 2, 2, 2, 2, 1, 2, 1, 2, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 3, 3, 3, 3, 4,
    2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 2, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 3, 3, 3, 3, 4,
    2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 2, 3, 3, 3, 4, 2, 2, 2, 2, 2, 2, 2, 2, 1, 3, 1, 3, 3, 3, 3, 4,
    2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 2, 3, 3, 3, 4, 2, 2, 2, 2, 3, 2, 2, 2, 1, 3, 1, 3, 3, 3, 3, 4,
};

static bool __attribute__((noinline)) __not_in_flash_func(w65f_run)(w65_t *c, uint32_t budget)
{
#ifdef W65F_NMOS
    if (c->pend || f_extIrq() || f_extNmi()) return false;
#define F_TAKE_NMI() (c->nmi_line = true, c->pend |= W65_PEND_NMI)
#define F_TAKE_IRQ() (c->pend |= W65_PEND_IRQ)
#define F_NATIVE()   0
#else
    if (!c->e && !w65f_native8(c)) return W65F_NATIVE(c, budget);
    if (c->d || c->dbr || c->pbr || c->poll || c->reset_pending || c->stopped || c->nmi_edge ||
        f_extIrq() || f_extNmi()) return false;
#define F_TAKE_NMI() (c->nmi_line = true, c->nmi_edge = true, c->poll = true)
#define F_TAKE_IRQ() (c->poll = true)
#define F_NATIVE()   (!c->e)  // w65f_native8(): only checked where it differs, off the common path
#endif

    enum { F_C = 0x01, F_Z = 0x02, F_I = 0x04, F_D = 0x08, F_V = 0x40, F_N = 0x80 };
    const uint8_t P_D = F_D;
    uint32_t pc = c->pc;  // 32 bits: no masking per increment. Past $FFFF only after an instruction there (wrapped below)
    uint16_t ea, t16;
    uint32_t ea24 = 0;
    (void)ea24;
    uint8_t  A = (uint8_t)c->a, X = (uint8_t)c->x, Y = (uint8_t)c->y, S = (uint8_t)c->s, v;
    uint8_t  P = c->p | 0x30;                  // C I D V (+ the M/X bits); N and Z are kept in nz:
    uint32_t nz;                               // Z = low byte 0, N = bit 7 or 8 (bit 8: BIT's N from memory)
    uint32_t cyc = 0;
    bool needCore = false;
    // The instruction's bytes: op points at the next one. In the page the code runs in (cpBase, at cpLo: the
    // host's f_codePage()) when the instruction can't reach past its end, else gathered into cb[] (codeGather).
    uint32_t cpLo = 0x10000;   // the page's address (none yet)
    const uint8_t* cpBase = 0;
    const uint8_t* op;
    uint8_t cb[4];
    uint8_t opc;

#define ARG8()      (pc++, *op++)
#define ARG16()     (t16 = ARG8(), t16 |= (uint16_t)(ARG8() << 8), t16)
#define ZRD(z)      (((z) & 0xFE) ? ram[(z)] : RD8(z))
#define SLOW_RMW(a) f_slowRMW(a)
#define EA_ZP       ea = ARG8()
// Direct page indexing wraps in page 0 in emulation mode; native mode goes on into page 1: the full core.
#define EA_ZPI(i)   { const uint32_t s_ = (uint32_t)ARG8() + (i); if (__builtin_expect(s_ > 0xFF, 0) && F_NATIVE()) goto bail; \
                      ea = (uint8_t)s_; }
#define EA_ZPX      EA_ZPI(X)
#define EA_ZPY      EA_ZPI(Y)
#define PTR_WRAP(z) if (__builtin_expect((z) == 0xFF, 0) && F_NATIVE()) goto bail;  /* a pointer's high byte in page 1 */
#define EA_ABS      ea = ARG16()
// Base + index past $FFFF: the 65816 carries into bank 1 (even in emulation mode), the 6510 wraps. The 65816's
// rare case goes to the full core.
#ifdef W65F_NMOS
#define IDX(b, i)   ((uint16_t)((b) + (i)))
#else
#define IDX(b, i)   ({ const uint32_t s_ = (uint32_t)(b) + (i); if (__builtin_expect(s_ > 0xFFFF, 0)) goto bail; (uint16_t)s_; })
#endif
#define EA_ABX      ea = IDX(ARG16(), X)
#define EA_ABY      ea = IDX(ARG16(), Y)
#define EA_IZX      { uint8_t z; { EA_ZPI(X) z = (uint8_t)ea; } PTR_WRAP(z) ea = (uint16_t)(ZRD(z) | (ZRD((uint8_t)(z + 1)) << 8)); }
#define EA_IZY      { const uint8_t z = ARG8(); PTR_WRAP(z) ea = IDX(ZRD(z) | (ZRD((uint8_t)(z + 1)) << 8), Y); }
// Reads: the 65816's extra cycle when the index carries into the next page (writes / RMW always take it).
#define EA_ABX_R    { const uint16_t b_ = ARG16(); ea = IDX(b_, X); cyc += ((b_ & 0xFF) + X) >> 8; }
#define EA_ABY_R    { const uint16_t b_ = ARG16(); ea = IDX(b_, Y); cyc += ((b_ & 0xFF) + Y) >> 8; }
#define EA_IZY_R    { const uint8_t z = ARG8(); PTR_WRAP(z) const uint16_t b_ = (uint16_t)(ZRD(z) | (ZRD((uint8_t)(z + 1)) << 8)); \
                      ea = IDX(b_, Y); cyc += ((b_ & 0xFF) + Y) >> 8; }
#define NZ(r)       (nz = (uint8_t)(r))
#define OP_LDA(m)   NZ(A = (m))
#define OP_LDX(m)   NZ(X = (m))
#define OP_LDY(m)   NZ(Y = (m))
#define OP_ORA(m)   NZ(A |= (m))
#define OP_AND(m)   NZ(A &= (m))
#define OP_EOR(m)   NZ(A ^= (m))
#define OP_ADC(m)   { const uint32_t r = (uint32_t)A + (m) + (P & F_C); \
                      P = (uint8_t)((P & ~(F_C | F_V)) | (r > 0xFF ? F_C : 0) | ((~(A ^ (m)) & (A ^ r) & 0x80) ? F_V : 0)); \
                      NZ(A = (uint8_t)r); }
#define OP_SBC(m)   { const uint8_t n_ = (uint8_t)~(m); OP_ADC(n_); }
#define CMPR(r, m)  { const uint8_t m_ = (m); P = (uint8_t)((P & ~F_C) | ((r) >= m_ ? F_C : 0)); NZ((uint8_t)((r) - m_)); }
#define OP_CMP(m)   CMPR(A, m)
#define OP_CPX(m)   CMPR(X, m)
#define OP_CPY(m)   CMPR(Y, m)
#define OP_BIT(m)   { nz = (uint32_t)(A & (m)) | ((uint32_t)((m) & 0x80) << 1); P = (uint8_t)((P & ~F_V) | ((m) & F_V)); }
#define OP_ASL(m)   { P = (uint8_t)((P & ~F_C) | ((m) >> 7)); NZ(m = (uint8_t)((m) << 1)); }
#define OP_LSR(m)   { P = (uint8_t)((P & ~F_C) | ((m) & 1)); NZ(m = (uint8_t)((m) >> 1)); }
#define OP_ROL(m)   { const uint8_t c_ = P & F_C; P = (uint8_t)((P & ~F_C) | ((m) >> 7)); NZ(m = (uint8_t)(((m) << 1) | c_)); }
#define OP_ROR(m)   { const uint8_t c_ = (uint8_t)((P & F_C) << 7); P = (uint8_t)((P & ~F_C) | ((m) & 1)); NZ(m = (uint8_t)(((m) >> 1) | c_)); }
#define OP_INC(m)   NZ(++m)
#define OP_DEC(m)   NZ(--m)
// The batch's cycles so far (at the instruction's start) go to the host's hooks for its bus timing: only its
// slow paths use them, so the common case costs nothing (a store per instruction cost ~20% of the speed).
// cyc counts up from -budget to 0 (the loop's test needs no budget in a register). F_STOP() ends the batch after
// this instruction: once, cyc jumps up by stopAdj (positive, so the loop ends); F_NOW() and the total take it off.
#define F_NOW()     (cyc + budget - stopAdj)
#define F_STOP()    { if (!stopAdj) { stopAdj = 0x40000000u; cyc += stopAdj; } }
#define WR(a, b)    { if (f_wr((a), (b), F_NOW())) F_STOP(); }
#define RD8(a)      f_rd((a), F_NOW())
#define WRL(a, b)   { if (f_wrl((a), (b), F_NOW())) F_STOP(); }
#define RDL(a)      f_rdl((a), F_NOW())

#define PUSH(b)     { WR((uint16_t)(0x100 | S), (b)); S--; }
#define POP()       (S++, ram[0x100 | S])
// Native mode's stack doesn't wrap in page 1: n bytes that would leave it go to the full core.
#define ROOM_PUSH(n) if (__builtin_expect(S < (n), 0) && F_NATIVE()) goto bail;
#define ROOM_POP(n)  if (__builtin_expect(S > 0xFF - (n), 0) && F_NATIVE()) goto bail;
#define PACK_P()    ((uint8_t)((P & ~(F_N | F_Z)) | ((nz & 0x180) ? F_N : 0) | ((nz & 0xFF) ? 0 : F_Z)))
#ifdef W65F_NMOS
#define F_PAGE_CYCLE 1
#else
#define F_PAGE_CYCLE c->e  // native mode: no extra cycle
#endif
#define UNPACK_P(b) { const uint8_t b_ = (b); P = b_ | 0x30; nz = ((b_ & F_N) ? 0x100u : 0) | ((b_ & F_Z) ? 0 : 1); }
// P from a byte (PLP, REP, SEP). Native mode: M or X to 16 bits ends the batch after this instruction (the
// native interpreter goes on); emulation mode keeps them 1.
#ifdef W65F_NMOS
#define SET_P(b)    UNPACK_P(b)
#else
#define SET_P(b)    { const uint8_t p_ = (b); UNPACK_P(p_); \
                      if (__builtin_expect((p_ & 0x30) != 0x30, 0) && F_NATIVE()) { P = (uint8_t)(P & ~0x30) | (p_ & 0x30); F_STOP(); } }
#endif
#define BRANCH(cond) { const int8_t d_ = (int8_t)ARG8(); cyc += 2; if (cond) { const uint16_t t_ = (uint16_t)(pc + d_); \
                      cyc += 1 + (((t_ ^ (uint16_t)pc) >> 8) ? F_PAGE_CYCLE : 0); pc = t_; goto irqCheck; } } NEXT  /* +1 taken, +1 to another page (pc can be $10000 after $FFFF) */
// Table dispatch (W65F_THREADED: the 6510). Each instruction ends at w65f_fast (NEXT), which fetches the next one and
// jumps straight to it through w65f_tbl: one branch back, not two, and no jump table range check. Not in its page's
// last 3 bytes, the budget used up, or a batch stop: the loop top (w65f_next). The switch only runs once, to fill the
// table: each case (F_CASE_ENTRY) stores its own label's address. (w65f_fast inline in every case was ~19KB more:
// no SRAM for that.) Not for the 65816: SRAM.
#ifdef W65F_THREADED
#define F_CASE_ENTRY     F_CASE_ENTRY1(__COUNTER__)
#define F_CASE_ENTRY1(n) F_CASE_ENTRY2(n)
#define F_CASE_ENTRY2(n) { w65f_tbl[opc] = &&w65f_op##n; goto w65f_tblNext; } w65f_op##n:
#define NEXT        goto w65f_fast
#else
#define F_CASE_ENTRY
#define NEXT        break
#endif

    // NMI is an edge. A line still LOW (since the last NMI, or held by something else) is ignored until it has
    // been HIGH, as the full core does: short batches meanwhile, so HIGH and LOW again is seen at the next start.
    // c->nmi_line stays true while it is ignored.
    if (c->nmi_line) {
        if (F_NMI_LOW(F_LINES())) {
            if (budget > 100) budget = 100;
        } else {
            c->nmi_line = false;
        }
    }

    UNPACK_P(c->p);
#ifdef W65F_THREADED
    // The dispatch table, filled on the first call by running each opcode through the switch.
    static const void* w65f_tbl[256];
    static bool w65f_tblReady = false;
    if (__builtin_expect(!w65f_tblReady, 0)) {
        opc = 0;
        goto w65f_doSwitch;
    w65f_tblNext:
        if (++opc != 0) goto w65f_doSwitch;
        w65f_tblReady = true;
    }
#endif
    // The instruction's start, for a bail: in memory (volatile), so it doesn't take a register.
    volatile uint32_t insPC;
    insPC = pc;
    uint32_t stopAdj;
    stopAdj = 0;
    cyc = 0u - budget;
    goto irqCheck;
    while ((int32_t)cyc < 0) {
        if (0) {
        // Interrupts: what w65i_poll() decides, at the batch's start and after a taken branch, a jump, JSR, RTS,
        // RTI, CLI or PLP (goto irqCheck), not after every instruction: straight line code is short, and a batch is
        // at most budget cycles. The core then takes it. NMI was HIGH at entry (or is ignored) and each check sees
        // it, so LOW now is the falling edge (the C64's NMI sources hold it LOW until acknowledged).
        // Both lines HIGH (nearly always): one test. Either LOW: the full checks.
    irqCheck:
            if ((int32_t)cyc >= 0) break;
            const uint32_t g = F_LINES();
            if (__builtin_expect(F_NMI_LOW(g) || F_IRQ_LOW(g), 0)) {
                if (F_NMI_LOW(g) && !c->nmi_line) { F_TAKE_NMI(); needCore = true; break; }
                if (!(P & F_I) && F_IRQ_LOW(g) && f_irqConfirm()) { F_TAKE_IRQ(); needCore = true; break; }
            }
        }
        insPC = pc;
        if (__builtin_expect((uint32_t)(pc - cpLo) <= 0xFC, 1)) {  // in the page, not in its last 3 bytes
            op = cpBase + (pc - cpLo);
        } else if ((uint32_t)(pc - cpLo) <= 0xFF && (pc - cpLo) + w65f_maxLen[cpBase[pc - cpLo]] <= 0x100) {
            op = cpBase + (pc - cpLo);  // the page's last 3 bytes, and the instruction fits (Metal Dust: BEQ at $B5FD)
        } else {
            // codeGather: a new page, or an instruction past the end of one. Not cached: page $E4 (the boundary hook's
            // welcome screen at $E444 is checked here). Code in I/O: the full core.
            // Page 0 (BASIC's CHRGET at $0073) is cached from $0002, so $00/$01 (the 6510 port) are never fetched from
            // it: cpLo = 2, and the checks above then let an instruction reach $0101 at most, still in ram[] (page 1
            // is always RAM; ZRD() and POP() read ram[] directly too).
            pc &= 0xFFFF;
            if (__builtin_expect(pc == 0xE444, 0)) { needCore = true; break; }
            const uint32_t g = pc >> 8;
            const uint8_t* const b = f_codePage(g);
            if (g == 0 && pc >= 2 && pc <= 0xFE) {
                cpLo = 2; cpBase = ram + 2; op = ram + pc;
            } else if (b && g != 0 && g != 0xE4 && (pc & 0xFF) <= 0xFC) {
                cpLo = g << 8; cpBase = b; op = b + (pc & 0xFF);
            } else {
                bool io = false;
                for (uint32_t i = 0; i < 4; i++) {
                    const uint16_t a = (uint16_t)(pc + i);
                    const uint8_t* const pb = f_codePage(a >> 8);
                    if (a < 2) cb[i] = RD8(a);
                    else if (pb) cb[i] = pb[a & 0xFF];
                    else { io = true; break; }
                }
                if (__builtin_expect(io, 0)) goto bail;
                op = cb;
            }
        }
        opc = ARG8();
#ifdef W65F_THREADED
        goto *w65f_tbl[opc];
    w65f_doSwitch:
#endif
        switch (opc) {
    case 0x00: F_CASE_ENTRY goto bail;  // BRK (explicit: with all of 0-255 in the jump table it needs no range check)
    case 0x01: F_CASE_ENTRY { EA_IZX; v = RD8(ea); OP_ORA(v); cyc += 6; } NEXT;  // ORA IZX
    case 0x05: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_ORA(v); cyc += 3; } NEXT;  // ORA ZP
    case 0x06: F_CASE_ENTRY { EA_ZP; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_ASL(v); WR(ea, v); cyc += 5; } NEXT;  // ASL ZP
    case 0x09: F_CASE_ENTRY { v = ARG8(); OP_ORA(v); cyc += 2; } NEXT;  // ORA IMM
    case 0x0D: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_ORA(v); cyc += 4; } NEXT;  // ORA ABS
    case 0x0E: F_CASE_ENTRY { EA_ABS; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_ASL(v); WR(ea, v); cyc += 6; } NEXT;  // ASL ABS
    case 0x11: F_CASE_ENTRY { EA_IZY_R; v = RD8(ea); OP_ORA(v); cyc += 5; } NEXT;  // ORA IZY
    case 0x15: F_CASE_ENTRY { EA_ZPX; v = ZRD(ea); OP_ORA(v); cyc += 4; } NEXT;  // ORA ZPX
    case 0x16: F_CASE_ENTRY { EA_ZPX; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_ASL(v); WR(ea, v); cyc += 6; } NEXT;  // ASL ZPX
    case 0x19: F_CASE_ENTRY { EA_ABY_R; v = RD8(ea); OP_ORA(v); cyc += 4; } NEXT;  // ORA ABY
    case 0x1D: F_CASE_ENTRY { EA_ABX_R; v = RD8(ea); OP_ORA(v); cyc += 4; } NEXT;  // ORA ABX
    case 0x1E: F_CASE_ENTRY { EA_ABX; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_ASL(v); WR(ea, v); cyc += 7; } NEXT;  // ASL ABX
    case 0x21: F_CASE_ENTRY { EA_IZX; v = RD8(ea); OP_AND(v); cyc += 6; } NEXT;  // AND IZX
    case 0x24: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_BIT(v); cyc += 3; } NEXT;  // BIT ZP
    case 0x25: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_AND(v); cyc += 3; } NEXT;  // AND ZP
    case 0x26: F_CASE_ENTRY { EA_ZP; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_ROL(v); WR(ea, v); cyc += 5; } NEXT;  // ROL ZP
    case 0x29: F_CASE_ENTRY { v = ARG8(); OP_AND(v); cyc += 2; } NEXT;  // AND IMM
    case 0x2C: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_BIT(v); cyc += 4; } NEXT;  // BIT ABS
    case 0x2D: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_AND(v); cyc += 4; } NEXT;  // AND ABS
    case 0x2E: F_CASE_ENTRY { EA_ABS; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_ROL(v); WR(ea, v); cyc += 6; } NEXT;  // ROL ABS
    case 0x31: F_CASE_ENTRY { EA_IZY_R; v = RD8(ea); OP_AND(v); cyc += 5; } NEXT;  // AND IZY
    case 0x35: F_CASE_ENTRY { EA_ZPX; v = ZRD(ea); OP_AND(v); cyc += 4; } NEXT;  // AND ZPX
    case 0x36: F_CASE_ENTRY { EA_ZPX; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_ROL(v); WR(ea, v); cyc += 6; } NEXT;  // ROL ZPX
    case 0x39: F_CASE_ENTRY { EA_ABY_R; v = RD8(ea); OP_AND(v); cyc += 4; } NEXT;  // AND ABY
    case 0x3D: F_CASE_ENTRY { EA_ABX_R; v = RD8(ea); OP_AND(v); cyc += 4; } NEXT;  // AND ABX
    case 0x3E: F_CASE_ENTRY { EA_ABX; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_ROL(v); WR(ea, v); cyc += 7; } NEXT;  // ROL ABX
    case 0x41: F_CASE_ENTRY { EA_IZX; v = RD8(ea); OP_EOR(v); cyc += 6; } NEXT;  // EOR IZX
    case 0x45: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_EOR(v); cyc += 3; } NEXT;  // EOR ZP
    case 0x46: F_CASE_ENTRY { EA_ZP; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_LSR(v); WR(ea, v); cyc += 5; } NEXT;  // LSR ZP
    case 0x49: F_CASE_ENTRY { v = ARG8(); OP_EOR(v); cyc += 2; } NEXT;  // EOR IMM
    case 0x4D: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_EOR(v); cyc += 4; } NEXT;  // EOR ABS
    case 0x4E: F_CASE_ENTRY { EA_ABS; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_LSR(v); WR(ea, v); cyc += 6; } NEXT;  // LSR ABS
    case 0x51: F_CASE_ENTRY { EA_IZY_R; v = RD8(ea); OP_EOR(v); cyc += 5; } NEXT;  // EOR IZY
    case 0x55: F_CASE_ENTRY { EA_ZPX; v = ZRD(ea); OP_EOR(v); cyc += 4; } NEXT;  // EOR ZPX
    case 0x56: F_CASE_ENTRY { EA_ZPX; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_LSR(v); WR(ea, v); cyc += 6; } NEXT;  // LSR ZPX
    case 0x59: F_CASE_ENTRY { EA_ABY_R; v = RD8(ea); OP_EOR(v); cyc += 4; } NEXT;  // EOR ABY
    case 0x5D: F_CASE_ENTRY { EA_ABX_R; v = RD8(ea); OP_EOR(v); cyc += 4; } NEXT;  // EOR ABX
    case 0x5E: F_CASE_ENTRY { EA_ABX; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_LSR(v); WR(ea, v); cyc += 7; } NEXT;  // LSR ABX
    case 0x61: F_CASE_ENTRY { if (P & P_D) goto bail; EA_IZX; v = RD8(ea); OP_ADC(v); cyc += 6; } NEXT;  // ADC IZX
    case 0x65: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ZP; v = ZRD(ea); OP_ADC(v); cyc += 3; } NEXT;  // ADC ZP
    case 0x66: F_CASE_ENTRY { EA_ZP; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_ROR(v); WR(ea, v); cyc += 5; } NEXT;  // ROR ZP
    case 0x69: F_CASE_ENTRY { if (P & P_D) goto bail; v = ARG8(); OP_ADC(v); cyc += 2; } NEXT;  // ADC IMM
    case 0x6D: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ABS; v = RD8(ea); OP_ADC(v); cyc += 4; } NEXT;  // ADC ABS
    case 0x6E: F_CASE_ENTRY { EA_ABS; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_ROR(v); WR(ea, v); cyc += 6; } NEXT;  // ROR ABS
    case 0x71: F_CASE_ENTRY { if (P & P_D) goto bail; EA_IZY_R; v = RD8(ea); OP_ADC(v); cyc += 5; } NEXT;  // ADC IZY
    case 0x75: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ZPX; v = ZRD(ea); OP_ADC(v); cyc += 4; } NEXT;  // ADC ZPX
    case 0x76: F_CASE_ENTRY { EA_ZPX; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_ROR(v); WR(ea, v); cyc += 6; } NEXT;  // ROR ZPX
    case 0x79: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ABY_R; v = RD8(ea); OP_ADC(v); cyc += 4; } NEXT;  // ADC ABY
    case 0x7D: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ABX_R; v = RD8(ea); OP_ADC(v); cyc += 4; } NEXT;  // ADC ABX
    case 0x7E: F_CASE_ENTRY { EA_ABX; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_ROR(v); WR(ea, v); cyc += 7; } NEXT;  // ROR ABX
    case 0x81: F_CASE_ENTRY { EA_IZX; WR(ea, A); cyc += 6; } NEXT;  // STA IZX
    case 0x84: F_CASE_ENTRY { EA_ZP; WR(ea, Y); cyc += 3; } NEXT;  // STY ZP
    case 0x85: F_CASE_ENTRY { EA_ZP; WR(ea, A); cyc += 3; } NEXT;  // STA ZP
    case 0x86: F_CASE_ENTRY { EA_ZP; WR(ea, X); cyc += 3; } NEXT;  // STX ZP
    case 0x8C: F_CASE_ENTRY { EA_ABS; WR(ea, Y); cyc += 4; } NEXT;  // STY ABS
    case 0x8D: F_CASE_ENTRY { EA_ABS; WR(ea, A); cyc += 4; } NEXT;  // STA ABS
    case 0x8E: F_CASE_ENTRY { EA_ABS; WR(ea, X); cyc += 4; } NEXT;  // STX ABS
    case 0x91: F_CASE_ENTRY { EA_IZY; WR(ea, A); cyc += 6; } NEXT;  // STA IZY
    case 0x94: F_CASE_ENTRY { EA_ZPX; WR(ea, Y); cyc += 4; } NEXT;  // STY ZPX
    case 0x95: F_CASE_ENTRY { EA_ZPX; WR(ea, A); cyc += 4; } NEXT;  // STA ZPX
    case 0x96: F_CASE_ENTRY { EA_ZPY; WR(ea, X); cyc += 4; } NEXT;  // STX ZPY
    case 0x99: F_CASE_ENTRY { EA_ABY; WR(ea, A); cyc += 5; } NEXT;  // STA ABY
    case 0x9D: F_CASE_ENTRY { EA_ABX; WR(ea, A); cyc += 5; } NEXT;  // STA ABX
    case 0xA0: F_CASE_ENTRY { v = ARG8(); OP_LDY(v); cyc += 2; } NEXT;  // LDY IMM
    case 0xA1: F_CASE_ENTRY { EA_IZX; v = RD8(ea); OP_LDA(v); cyc += 6; } NEXT;  // LDA IZX
    case 0xA2: F_CASE_ENTRY { v = ARG8(); OP_LDX(v); cyc += 2; } NEXT;  // LDX IMM
    case 0xA4: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_LDY(v); cyc += 3; } NEXT;  // LDY ZP
    case 0xA5: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_LDA(v); cyc += 3; } NEXT;  // LDA ZP
    case 0xA6: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_LDX(v); cyc += 3; } NEXT;  // LDX ZP
    case 0xA9: F_CASE_ENTRY { v = ARG8(); OP_LDA(v); cyc += 2; } NEXT;  // LDA IMM
    case 0xAC: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_LDY(v); cyc += 4; } NEXT;  // LDY ABS
    case 0xAD: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_LDA(v); cyc += 4; } NEXT;  // LDA ABS
    case 0xAE: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_LDX(v); cyc += 4; } NEXT;  // LDX ABS
    case 0xB1: F_CASE_ENTRY { EA_IZY_R; v = RD8(ea); OP_LDA(v); cyc += 5; } NEXT;  // LDA IZY
    case 0xB4: F_CASE_ENTRY { EA_ZPX; v = ZRD(ea); OP_LDY(v); cyc += 4; } NEXT;  // LDY ZPX
    case 0xB5: F_CASE_ENTRY { EA_ZPX; v = ZRD(ea); OP_LDA(v); cyc += 4; } NEXT;  // LDA ZPX
    case 0xB6: F_CASE_ENTRY { EA_ZPY; v = ZRD(ea); OP_LDX(v); cyc += 4; } NEXT;  // LDX ZPY
    case 0xB9: F_CASE_ENTRY { EA_ABY_R; v = RD8(ea); OP_LDA(v); cyc += 4; } NEXT;  // LDA ABY
    case 0xBC: F_CASE_ENTRY { EA_ABX_R; v = RD8(ea); OP_LDY(v); cyc += 4; } NEXT;  // LDY ABX
    case 0xBD: F_CASE_ENTRY { EA_ABX_R; v = RD8(ea); OP_LDA(v); cyc += 4; } NEXT;  // LDA ABX
    case 0xBE: F_CASE_ENTRY { EA_ABY_R; v = RD8(ea); OP_LDX(v); cyc += 4; } NEXT;  // LDX ABY
    case 0xC0: F_CASE_ENTRY { v = ARG8(); OP_CPY(v); cyc += 2; } NEXT;  // CPY IMM
    case 0xC1: F_CASE_ENTRY { EA_IZX; v = RD8(ea); OP_CMP(v); cyc += 6; } NEXT;  // CMP IZX
    case 0xC4: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_CPY(v); cyc += 3; } NEXT;  // CPY ZP
    case 0xC5: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_CMP(v); cyc += 3; } NEXT;  // CMP ZP
    case 0xC6: F_CASE_ENTRY { EA_ZP; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_DEC(v); WR(ea, v); cyc += 5; } NEXT;  // DEC ZP
    case 0xC9: F_CASE_ENTRY { v = ARG8(); OP_CMP(v); cyc += 2; } NEXT;  // CMP IMM
    case 0xCC: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_CPY(v); cyc += 4; } NEXT;  // CPY ABS
    case 0xCD: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_CMP(v); cyc += 4; } NEXT;  // CMP ABS
    case 0xCE: F_CASE_ENTRY { EA_ABS; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_DEC(v); WR(ea, v); cyc += 6; } NEXT;  // DEC ABS
    case 0xD1: F_CASE_ENTRY { EA_IZY_R; v = RD8(ea); OP_CMP(v); cyc += 5; } NEXT;  // CMP IZY
    case 0xD5: F_CASE_ENTRY { EA_ZPX; v = ZRD(ea); OP_CMP(v); cyc += 4; } NEXT;  // CMP ZPX
    case 0xD6: F_CASE_ENTRY { EA_ZPX; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_DEC(v); WR(ea, v); cyc += 6; } NEXT;  // DEC ZPX
    case 0xD9: F_CASE_ENTRY { EA_ABY_R; v = RD8(ea); OP_CMP(v); cyc += 4; } NEXT;  // CMP ABY
    case 0xDD: F_CASE_ENTRY { EA_ABX_R; v = RD8(ea); OP_CMP(v); cyc += 4; } NEXT;  // CMP ABX
    case 0xDE: F_CASE_ENTRY { EA_ABX; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_DEC(v); WR(ea, v); cyc += 7; } NEXT;  // DEC ABX
    case 0xE0: F_CASE_ENTRY { v = ARG8(); OP_CPX(v); cyc += 2; } NEXT;  // CPX IMM
    case 0xE1: F_CASE_ENTRY { if (P & P_D) goto bail; EA_IZX; v = RD8(ea); OP_SBC(v); cyc += 6; } NEXT;  // SBC IZX
    case 0xE4: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); OP_CPX(v); cyc += 3; } NEXT;  // CPX ZP
    case 0xE5: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ZP; v = ZRD(ea); OP_SBC(v); cyc += 3; } NEXT;  // SBC ZP
    case 0xE6: F_CASE_ENTRY { EA_ZP; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_INC(v); WR(ea, v); cyc += 5; } NEXT;  // INC ZP
    case 0xE9: F_CASE_ENTRY { if (P & P_D) goto bail; v = ARG8(); OP_SBC(v); cyc += 2; } NEXT;  // SBC IMM
    case 0xEC: F_CASE_ENTRY { EA_ABS; v = RD8(ea); OP_CPX(v); cyc += 4; } NEXT;  // CPX ABS
    case 0xED: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ABS; v = RD8(ea); OP_SBC(v); cyc += 4; } NEXT;  // SBC ABS
    case 0xEE: F_CASE_ENTRY { EA_ABS; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_INC(v); WR(ea, v); cyc += 6; } NEXT;  // INC ABS
    case 0xF1: F_CASE_ENTRY { if (P & P_D) goto bail; EA_IZY_R; v = RD8(ea); OP_SBC(v); cyc += 5; } NEXT;  // SBC IZY
    case 0xF5: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ZPX; v = ZRD(ea); OP_SBC(v); cyc += 4; } NEXT;  // SBC ZPX
    case 0xF6: F_CASE_ENTRY { EA_ZPX; if (SLOW_RMW(ea)) goto bail; v = ZRD(ea); WR(ea, v); OP_INC(v); WR(ea, v); cyc += 6; } NEXT;  // INC ZPX
    case 0xF9: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ABY_R; v = RD8(ea); OP_SBC(v); cyc += 4; } NEXT;  // SBC ABY
    case 0xFD: F_CASE_ENTRY { if (P & P_D) goto bail; EA_ABX_R; v = RD8(ea); OP_SBC(v); cyc += 4; } NEXT;  // SBC ABX
    case 0xFE: F_CASE_ENTRY { EA_ABX; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP_INC(v); WR(ea, v); cyc += 7; } NEXT;  // INC ABX

    // ---- branches
    case 0x10: F_CASE_ENTRY BRANCH(!(nz & 0x180));
    case 0x30: F_CASE_ENTRY BRANCH(nz & 0x180);
    case 0x50: F_CASE_ENTRY BRANCH(!(P & F_V));
    case 0x70: F_CASE_ENTRY BRANCH(P & F_V);
    case 0x90: F_CASE_ENTRY BRANCH(!(P & F_C));
    case 0xB0: F_CASE_ENTRY BRANCH(P & F_C);
    case 0xD0: F_CASE_ENTRY BRANCH(nz & 0xFF);
    case 0xF0: F_CASE_ENTRY BRANCH(!(nz & 0xFF));

    // ---- jumps, subroutines
    case 0x4C: F_CASE_ENTRY pc = ARG16(); cyc += 3; goto irqCheck;                                   // JMP abs
#ifdef W65F_NMOS
    case 0x6C: F_CASE_ENTRY { EA_ABS; pc = (uint16_t)(RD8(ea) | (RD8((uint16_t)((ea & 0xFF00) | ((ea + 1) & 0xFF))) << 8)); cyc += 5; } goto irqCheck;  // JMP (ind): ($xxFF) wraps
#else
    case 0x6C: F_CASE_ENTRY { EA_ABS; pc = (uint16_t)(RD8(ea) | (RD8((uint16_t)(ea + 1)) << 8)); cyc += 5; } goto irqCheck;  // JMP (ind)
#endif
#ifdef W65F_NMOS
    case 0x20: F_CASE_ENTRY { const uint8_t lo = ARG8(); PUSH((uint8_t)(pc >> 8)); PUSH((uint8_t)pc); pc = (uint16_t)(lo | (RD8(pc) << 8)); cyc += 6; } goto irqCheck;  // JSR: the high byte after the pushes
#else
    case 0x20: F_CASE_ENTRY { ROOM_PUSH(2) EA_ABS; const uint16_t r = (uint16_t)(pc - 1); PUSH((uint8_t)(r >> 8)); PUSH((uint8_t)r); pc = ea; cyc += 6; } goto irqCheck;  // JSR
#endif
    case 0x60: F_CASE_ENTRY { ROOM_POP(2) const uint8_t lo = POP(); const uint8_t hi = POP(); pc = (uint16_t)((lo | (hi << 8)) + 1); cyc += 6; } goto irqCheck;  // RTS
    case 0x40: F_CASE_ENTRY { if (F_NATIVE()) goto bail; UNPACK_P(POP()); const uint8_t lo = POP(); const uint8_t hi = POP(); pc = (uint16_t)(lo | (hi << 8)); cyc += 6; } goto irqCheck;  // RTI

    // ---- stack
    case 0x48: F_CASE_ENTRY ROOM_PUSH(1) PUSH(A); cyc += 3; NEXT;                                         // PHA
    case 0x08: F_CASE_ENTRY ROOM_PUSH(1) PUSH((uint8_t)(PACK_P() | 0x30)); cyc += 3; NEXT;                // PHP
    case 0x68: F_CASE_ENTRY ROOM_POP(1) NZ(A = POP()); cyc += 4; NEXT;                                   // PLA
    case 0x28: F_CASE_ENTRY ROOM_POP(1) v = POP(); SET_P(v); cyc += 4; goto irqCheck;                // PLP

    // ---- flags
    case 0x18: F_CASE_ENTRY P &= (uint8_t)~F_C; cyc += 2; NEXT;                              // CLC
    case 0x38: F_CASE_ENTRY P |= F_C; cyc += 2; NEXT;                                        // SEC
    case 0x58: F_CASE_ENTRY P &= (uint8_t)~F_I; cyc += 2; goto irqCheck;                              // CLI
    case 0x78: F_CASE_ENTRY P |= F_I; cyc += 2; NEXT;                                        // SEI
    case 0xB8: F_CASE_ENTRY P &= (uint8_t)~F_V; cyc += 2; NEXT;                              // CLV
    case 0xD8: F_CASE_ENTRY P &= (uint8_t)~F_D; cyc += 2; NEXT;                              // CLD
    case 0xF8: F_CASE_ENTRY P |= F_D; cyc += 2; NEXT;                                        // SED

    // ---- registers
    case 0xAA: F_CASE_ENTRY NZ(X = A); cyc += 2; NEXT;                                       // TAX
    case 0xA8: F_CASE_ENTRY NZ(Y = A); cyc += 2; NEXT;                                       // TAY
    case 0x8A: F_CASE_ENTRY NZ(A = X); cyc += 2; NEXT;                                       // TXA
    case 0x98: F_CASE_ENTRY NZ(A = Y); cyc += 2; NEXT;                                       // TYA
    case 0xBA: F_CASE_ENTRY NZ(X = S); cyc += 2; NEXT;                                       // TSX
    case 0x9A: F_CASE_ENTRY if (F_NATIVE()) goto bail; S = X; cyc += 2; NEXT;                                           // TXS
    case 0xE8: F_CASE_ENTRY NZ(++X); cyc += 2; NEXT;                                         // INX
    case 0xC8: F_CASE_ENTRY NZ(++Y); cyc += 2; NEXT;                                         // INY
    case 0xCA: F_CASE_ENTRY NZ(--X); cyc += 2; NEXT;                                         // DEX
    case 0x88: F_CASE_ENTRY NZ(--Y); cyc += 2; NEXT;                                         // DEY
    case 0x0A: F_CASE_ENTRY OP_ASL(A); cyc += 2; NEXT;                                       // ASL A
    case 0x4A: F_CASE_ENTRY OP_LSR(A); cyc += 2; NEXT;                                       // LSR A
    case 0x2A: F_CASE_ENTRY OP_ROL(A); cyc += 2; NEXT;                                       // ROL A
    case 0x6A: F_CASE_ENTRY OP_ROR(A); cyc += 2; NEXT;                                       // ROR A
    case 0xEA: F_CASE_ENTRY cyc += 2; NEXT;                                                  // NOP

#ifdef W65F_NMOS
    // ---- the 6510's stable undocumented opcodes (m6502.h has them all)
#define RMW(mode, n, OP) { mode; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); WR(ea, v); OP; WR(ea, v); cyc += n; } NEXT
#define RMW_ALL(o, OP) \
    case o + 0x07: F_CASE_ENTRY RMW(EA_ZP, 5, OP);  case o + 0x17: F_CASE_ENTRY RMW(EA_ZPX, 6, OP); case o + 0x0F: F_CASE_ENTRY RMW(EA_ABS, 6, OP); \
    case o + 0x1F: F_CASE_ENTRY RMW(EA_ABX, 7, OP); case o + 0x1B: F_CASE_ENTRY RMW(EA_ABY, 7, OP); case o + 0x03: F_CASE_ENTRY RMW(EA_IZX, 8, OP); \
    case o + 0x13: F_CASE_ENTRY RMW(EA_IZY, 8, OP);
    RMW_ALL(0x00, { OP_ASL(v); OP_ORA(v); })                                     // SLO
    RMW_ALL(0x20, { OP_ROL(v); OP_AND(v); })                                     // RLA
    RMW_ALL(0x40, { OP_LSR(v); OP_EOR(v); })                                     // SRE
    RMW_ALL(0x60, { if (P & P_D) goto bail; OP_ROR(v); OP_ADC(v); })             // RRA
    RMW_ALL(0xC0, { v--; OP_CMP(v); })                                           // DCP
    RMW_ALL(0xE0, { if (P & P_D) goto bail; v++; OP_SBC(v); })                   // ISC
#define LAX(v_)     { NZ(A = X = (v_)); }
    case 0xA7: F_CASE_ENTRY { EA_ZP; v = ZRD(ea); LAX(v); cyc += 3; } NEXT;                  // LAX ZP
    case 0xB7: F_CASE_ENTRY { EA_ZPY; v = ZRD(ea); LAX(v); cyc += 4; } NEXT;                 // LAX ZPY
    case 0xAF: F_CASE_ENTRY { EA_ABS; v = RD8(ea); LAX(v); cyc += 4; } NEXT;                 // LAX ABS
    case 0xBF: F_CASE_ENTRY { EA_ABY_R; v = RD8(ea); LAX(v); cyc += 4; } NEXT;               // LAX ABY
    case 0xA3: F_CASE_ENTRY { EA_IZX; v = RD8(ea); LAX(v); cyc += 6; } NEXT;                 // LAX IZX
    case 0xB3: F_CASE_ENTRY { EA_IZY_R; v = RD8(ea); LAX(v); cyc += 5; } NEXT;               // LAX IZY
    case 0x87: F_CASE_ENTRY { EA_ZP; WR(ea, A & X); cyc += 3; } NEXT;                        // SAX ZP
    case 0x97: F_CASE_ENTRY { EA_ZPY; WR(ea, A & X); cyc += 4; } NEXT;                       // SAX ZPY
    case 0x8F: F_CASE_ENTRY { EA_ABS; WR(ea, A & X); cyc += 4; } NEXT;                       // SAX ABS
    case 0x83: F_CASE_ENTRY { EA_IZX; WR(ea, A & X); cyc += 6; } NEXT;                       // SAX IZX
    case 0x0B: case 0x2B: F_CASE_ENTRY { v = ARG8(); OP_AND(v); P = (uint8_t)((P & ~F_C) | (A >> 7)); cyc += 2; } NEXT;  // ANC
    case 0x4B: F_CASE_ENTRY { v = ARG8(); A &= v; OP_LSR(A); cyc += 2; } NEXT;              // ALR
    case 0x6B: F_CASE_ENTRY { if (P & P_D) goto bail; v = ARG8(); A &= v; A = (uint8_t)((A >> 1) | ((P & F_C) << 7)); NZ(A);  // ARR
                 P = (uint8_t)((P & ~(F_C | F_V)) | ((A >> 6) & 1) | (((A >> 6) ^ (A >> 5)) & 1 ? F_V : 0)); cyc += 2; } NEXT;
    case 0xCB: F_CASE_ENTRY { v = ARG8(); const uint8_t t_ = A & X; P = (uint8_t)((P & ~F_C) | (t_ >= v ? F_C : 0)); NZ(X = (uint8_t)(t_ - v)); cyc += 2; } NEXT;  // SBX
    case 0xEB: F_CASE_ENTRY { if (P & P_D) goto bail; v = ARG8(); OP_SBC(v); cyc += 2; } NEXT;  // SBC IMM
    case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xFA: F_CASE_ENTRY cyc += 2; NEXT;          // NOP
    case 0x80: case 0x82: case 0x89: case 0xC2: case 0xE2: F_CASE_ENTRY pc++; cyc += 2; NEXT;              // NOP #imm
    case 0x04: case 0x44: case 0x64: F_CASE_ENTRY { EA_ZP; (void)ZRD(ea); cyc += 3; } NEXT;                // NOP zp
    case 0x14: case 0x34: case 0x54: case 0x74: case 0xD4: case 0xF4: F_CASE_ENTRY { EA_ZPX; (void)ZRD(ea); cyc += 4; } NEXT;  // NOP zp,X
    case 0x0C: F_CASE_ENTRY { EA_ABS; (void)RD8(ea); cyc += 4; } NEXT;                       // NOP abs
    case 0x1C: case 0x3C: case 0x5C: case 0x7C: case 0xDC: case 0xFC: F_CASE_ENTRY { EA_ABX_R; (void)RD8(ea); cyc += 4; } NEXT;  // NOP abs,X
#undef RMW
#undef RMW_ALL
#undef LAX
#else
    // ---- the 65816's long addressing (8 bit A): 24 bit addresses, e.g. the SuperCPU's SuperRAM (f_rdl / f_wrl)
#define EA_LONG     { ea = ARG16(); ea24 = ((uint32_t)ARG8() << 16) | ea; }
#define EA_LONGX    { EA_LONG; ea24 = (ea24 + X) & 0xFFFFFF; }
#define EA_DPLONG   { const uint8_t z = ARG8(); /* the pointer wraps in the direct page (emulation mode, D=0) */ \
                      if (__builtin_expect(z >= 0xFE, 0) && F_NATIVE()) goto bail; \
                      ea24 = ZRD(z) | (ZRD((uint8_t)(z + 1)) << 8) | ((uint32_t)ZRD((uint8_t)(z + 2)) << 16); }
#define EA_DPLONGY  { EA_DPLONG; ea24 = (ea24 + Y) & 0xFFFFFF; }
#define LONG_RD(o, OP, D) \
    case o + 0x0F: F_CASE_ENTRY { D EA_LONG; v = RDL(ea24); OP(v); cyc += 5; } NEXT; \
    case o + 0x1F: F_CASE_ENTRY { D EA_LONGX; v = RDL(ea24); OP(v); cyc += 5; } NEXT; \
    case o + 0x07: F_CASE_ENTRY { D EA_DPLONG; v = RDL(ea24); OP(v); cyc += 6; } NEXT; \
    case o + 0x17: F_CASE_ENTRY { D EA_DPLONGY; v = RDL(ea24); OP(v); cyc += 6; } NEXT;
#define DEC_BAIL    if (P & P_D) goto bail;
    LONG_RD(0x00, OP_ORA, )
    LONG_RD(0x20, OP_AND, )
    LONG_RD(0x40, OP_EOR, )
    LONG_RD(0x60, OP_ADC, DEC_BAIL)
    LONG_RD(0xA0, OP_LDA, )
    LONG_RD(0xC0, OP_CMP, )
    LONG_RD(0xE0, OP_SBC, DEC_BAIL)
    case 0x8F: F_CASE_ENTRY { EA_LONG; WRL(ea24, A); cyc += 5; } NEXT;      // STA long
    case 0x9F: F_CASE_ENTRY { EA_LONGX; WRL(ea24, A); cyc += 5; } NEXT;     // STA long,X
    case 0x87: F_CASE_ENTRY { EA_DPLONG; WRL(ea24, A); cyc += 6; } NEXT;    // STA [dp]
    case 0x97: F_CASE_ENTRY { EA_DPLONGY; WRL(ea24, A); cyc += 6; } NEXT;   // STA [dp],Y

    // ---- the 65C02's and 65816's other common ones (8 bit)
#define EA_IZP      { const uint8_t z = ARG8(); if (z == 0xFF) goto bail; ea = (uint16_t)(ZRD(z) | (ZRD(z + 1) << 8)); }
#define IZP_RD(o, OP, D) case o: F_CASE_ENTRY { D EA_IZP; v = RD8(ea); OP(v); cyc += 5; } NEXT;
#define DEC_BAIL    if (P & P_D) goto bail;
    IZP_RD(0x12, OP_ORA, )
    IZP_RD(0x32, OP_AND, )
    IZP_RD(0x52, OP_EOR, )
    IZP_RD(0x72, OP_ADC, DEC_BAIL)
    IZP_RD(0xB2, OP_LDA, )
    IZP_RD(0xD2, OP_CMP, )
    IZP_RD(0xF2, OP_SBC, DEC_BAIL)
    case 0x92: F_CASE_ENTRY { EA_IZP; WR(ea, A); cyc += 5; } NEXT;          // STA (dp)
#undef EA_IZP
#undef IZP_RD
#undef DEC_BAIL
    case 0x64: F_CASE_ENTRY { EA_ZP; WR(ea, 0); cyc += 3; } NEXT;           // STZ dp
    case 0x74: F_CASE_ENTRY { EA_ZPX; WR(ea, 0); cyc += 4; } NEXT;          // STZ dp,X
    case 0x9C: F_CASE_ENTRY { EA_ABS; WR(ea, 0); cyc += 4; } NEXT;          // STZ abs
    case 0x9E: F_CASE_ENTRY { EA_ABX; WR(ea, 0); cyc += 5; } NEXT;          // STZ abs,X
    case 0x80: F_CASE_ENTRY BRANCH(true);                                    // BRA
    case 0x1A: F_CASE_ENTRY NZ(++A); cyc += 2; NEXT;                        // INC A
    case 0x3A: F_CASE_ENTRY NZ(--A); cyc += 2; NEXT;                        // DEC A
    case 0x9B: F_CASE_ENTRY NZ(Y = X); cyc += 2; NEXT;                      // TXY
    case 0xBB: F_CASE_ENTRY NZ(X = Y); cyc += 2; NEXT;                      // TYX
    case 0xEB: F_CASE_ENTRY { const uint8_t b_ = (uint8_t)(c->a >> 8); c->a = (uint16_t)(A << 8); NZ(A = b_); cyc += 3; } NEXT;  // XBA
    // PHX PHY PLX PLY: the 65816's 16 bit S during the instruction, page 1 again after (emulation mode): the same
    // as page 1 wrapping except at its ends, which go to the full core.
    case 0xDA: F_CASE_ENTRY { if (S < 1) goto bail; PUSH(X); cyc += 3; } NEXT;              // PHX
    case 0x5A: F_CASE_ENTRY { if (S < 1) goto bail; PUSH(Y); cyc += 3; } NEXT;              // PHY
    case 0xFA: F_CASE_ENTRY { if (S == 0xFF) goto bail; NZ(X = POP()); cyc += 4; } NEXT;    // PLX
    case 0x7A: F_CASE_ENTRY { if (S == 0xFF) goto bail; NZ(Y = POP()); cyc += 4; } NEXT;    // PLY
    case 0x89: F_CASE_ENTRY { v = ARG8(); nz = ((nz & 0x180) ? 0x100u : 0) | ((A & v) ? 1u : 0); cyc += 2; } NEXT;  // BIT #: Z only
    case 0x34: F_CASE_ENTRY { EA_ZPX; v = ZRD(ea); OP_BIT(v); cyc += 4; } NEXT;            // BIT dp,X
    case 0x3C: F_CASE_ENTRY { EA_ABX_R; v = RD8(ea); OP_BIT(v); cyc += 4; } NEXT;          // BIT abs,X
#define TSB_TRB(mode, n, NEW) { mode; if (SLOW_RMW(ea)) goto bail; v = RD8(ea); \
                      nz = ((nz & 0x180) ? 0x100u : 0) | ((A & v) ? 1u : 0); WR(ea, (uint8_t)(NEW)); cyc += n; } NEXT
    case 0x04: F_CASE_ENTRY TSB_TRB(EA_ZP, 5, v | A);                        // TSB dp
    case 0x0C: F_CASE_ENTRY TSB_TRB(EA_ABS, 6, v | A);                       // TSB abs
    case 0x14: F_CASE_ENTRY TSB_TRB(EA_ZP, 5, v & ~A);                       // TRB dp
    case 0x1C: F_CASE_ENTRY TSB_TRB(EA_ABS, 6, v & ~A);                      // TRB abs
#undef TSB_TRB
    case 0xC2: F_CASE_ENTRY { v = ARG8(); const uint8_t b_ = PACK_P(); SET_P((uint8_t)(b_ & ~v)); cyc += 3; } NEXT;  // REP
    case 0xE2: F_CASE_ENTRY { v = ARG8(); const uint8_t b_ = PACK_P(); SET_P((uint8_t)(b_ | v)); cyc += 3; } NEXT;   // SEP
    case 0x7C: F_CASE_ENTRY { EA_ABS; const uint16_t p_ = (uint16_t)(ea + X); pc = (uint16_t)(RD8(p_) | (RD8((uint16_t)(p_ + 1)) << 8)); cyc += 6; } goto irqCheck;  // JMP (abs,X)
#undef EA_LONG
#undef EA_LONGX
#undef EA_DPLONG
#undef EA_DPLONGY
#undef LONG_RD
#undef DEC_BAIL
#endif

    default: F_CASE_ENTRY
        goto bail;  // not handled here: the full core runs it
        }
    w65f_next:
        continue;
#ifdef W65F_THREADED
    w65f_fast:
        if (__builtin_expect((int32_t)cyc < 0 && (uint32_t)(pc - cpLo) <= 0xFC, 1)) {
            insPC = pc;
            op = cpBase + (pc - cpLo);
            opc = ARG8();
            goto *w65f_tbl[opc];
        }
        goto w65f_next;
#endif
bail:
        pc = insPC;
        needCore = true;
        break;
    }

    c->pc = pc;
    c->x = X;
    c->y = Y;
#ifdef W65F_NMOS
    c->a = A;
    c->s = S;
    c->p = (uint8_t)((PACK_P() | 0x10) & ~0x20);  // as m6502.h keeps it
#else
    c->a = (uint16_t)((c->a & 0xFF00) | A);
    c->s = (uint16_t)(0x100 | S);
    c->p = PACK_P();
#endif
    statCycles += F_NOW();
    return !needCore;

#undef F_NOW
#undef F_STOP
#undef NEXT
#undef F_CASE_ENTRY
#undef F_CASE_ENTRY1
#undef F_CASE_ENTRY2
#undef ARG8
#undef ARG16
#undef ZRD
#undef SLOW_RMW
#undef EA_ZP
#undef EA_ZPX
#undef EA_ZPY
#undef EA_ABS
#undef EA_ABX
#undef EA_ABY
#undef EA_IZX
#undef EA_IZY
#undef EA_ABX_R
#undef EA_ABY_R
#undef EA_IZY_R
#undef IDX
#undef NZ
#undef OP_LDA
#undef OP_LDX
#undef OP_LDY
#undef OP_ORA
#undef OP_AND
#undef OP_EOR
#undef OP_ADC
#undef OP_SBC
#undef CMPR
#undef OP_CMP
#undef OP_CPX
#undef OP_CPY
#undef OP_BIT
#undef OP_ASL
#undef OP_LSR
#undef OP_ROL
#undef OP_ROR
#undef OP_INC
#undef OP_DEC
#undef WR
#undef RD8
#undef WRL
#undef RDL
#undef PUSH
#undef POP
#undef PACK_P
#undef UNPACK_P
#undef BRANCH
#undef SET_P
#undef ROOM_PUSH
#undef ROOM_POP
#undef EA_ZPI
#undef PTR_WRAP
#undef F_PAGE_CYCLE
#undef F_NATIVE
#undef F_TAKE_NMI
#undef F_TAKE_IRQ
}

#endif
