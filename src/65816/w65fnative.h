// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * w65fnative.h - fast interpreter for the 65816's native mode (E=0) in turbo: 8 and 16 bit A and X/Y, any D, DBR,
 * PBR and S. Not what w65f_run() (w65fast.h) takes: 8 bit A and X/Y with D, DBR and PBR 0.
 *
 * The host provides what w65fast.h lists (f_codePage() f_rdl() f_wrl() f_irqConfirm() F_LINES() ...), and:
 *   volatile uint8_t* f_bankPtr(uint32_t a)  where a byte beyond bank 0 is (its 256 byte page in one piece), or null:
 *                                       nothing there (reads as the bank number)
 *   bool f_wr8(uint16_t a, uint8_t v), f_wr16(uint16_t a, uint16_t v)  a write (16 bit: both bytes) if it is to plain
 *                                       memory in one page, else false and nothing is written
 *   volatile uint8_t* f_wrPage(uint32_t p)  bank 0's page p if writes to it are to plain memory, else null
 *   bool f_general(uint32_t budget)     w65fast.h's general w65fn_run()
 *   FN_CPU                              the w65_t* it runs
 *   FN_FUNC(name), FN_CONST(name)       optional: where its functions and tables go
 *
 * How it is made fast (a SuperCPU's 20MHz is 24 board clocks a cycle; the code before it, the full core's with
 * direct memory access, took ~270 clocks for a 16 bit ADC #, 3 cycles):
 *  - Threaded: each instruction's end fetches the next opcode and jumps to its code.
 *  - Four opcode tables, one for each width of A (M) and X/Y (X): the code never tests a width. REP, SEP, PLP and
 *    RTI change the table. The index registers' high bytes are 0 when 8 bit, so addressing needs only one copy.
 *  - 16 bit data and operands are read and written at once when both bytes are in one page of memory.
 *  - op, a pointer to the code itself, is the program counter: PC() works it out when it is needed.
 *  - Less used addressing modes (r_*) and read-modify-write (m_*) get the data, then jump to the operation. Slower
 *    instructions also share the code of their stores and their end (END(), not NEXT()): it must fit in 30KB.
 *
 * It leaves to the full core: interrupts, BRK, COP, WAI, STP and the welcome screen's hook ($E444); and code in I/O
 * to f_general().
 * test_w65fast.c compares it with the full core, by the instruction and in runs.
 */
#ifndef W65FNATIVE_H
#define W65FNATIVE_H

#ifndef FN_FUNC
#define FN_FUNC(name) name
#define FN_CONST(name) name
#endif

typedef uint16_t __attribute__((aligned(1), may_alias)) fn_u16;   // any address

// The code of a page: where its 256 bytes are, or null (I/O in bank 0, nothing there in others).
static inline const uint8_t* fn_code(uint32_t a24) {
    return a24 < 0x10000 ? f_codePage(a24 >> 8) : (const uint8_t*)f_bankPtr(a24 & ~0xFFu);
}
// 16 bit accesses that aren't within one page of bank 0's memory. hi: the high byte's address (the direct page and
// the stack wrap in bank 0, data goes on into the next bank).
static uint32_t __attribute__((noinline)) FN_FUNC(fn_rd16x)(uint32_t a, uint32_t hi, uint32_t c) {
    if (a >= 0x10000 && (a & 0xFF) != 0xFF) {
        const volatile uint8_t* const p = f_bankPtr(a);
        return p ? *(const volatile fn_u16*)p : (a >> 16) * 0x101u;
    }
    const uint32_t l = f_rdl(a, c);
    return l | ((uint32_t)f_rdl(hi, c + 1) << 8);
}
static uint32_t __attribute__((noinline)) FN_FUNC(fn_rd8x)(uint32_t a, uint32_t c) { return f_rdl(a, c); }
#define FN_HIGH_FIRST 0x10000u   // in v: the order of the bus cycles (pushes, read-modify-write)
static bool __attribute__((noinline)) FN_FUNC(fn_wr16x)(uint32_t a, uint32_t hi, uint32_t v, uint32_t c) {
    if (a >= 0x10000 && (a & 0xFF) != 0xFF) {
        volatile uint8_t* const p = f_bankPtr(a);
        if (p) *(volatile fn_u16*)p = (uint16_t)v;
        return false;
    }
    bool stop;
    if (v & FN_HIGH_FIRST) {
        stop = f_wrl(hi, (uint8_t)(v >> 8), c);
        stop |= f_wrl(a, (uint8_t)v, c + 1);
    } else {
        stop = f_wrl(a, (uint8_t)v, c);
        stop |= f_wrl(hi, (uint8_t)(v >> 8), c + 1);
    }
    return stop;
}
static bool __attribute__((noinline)) FN_FUNC(fn_wr8x)(uint32_t a, uint32_t v, uint32_t c) { return f_wrl(a, (uint8_t)v, c); }

static inline __attribute__((always_inline)) uint32_t fn_rd16(uint32_t a, uint32_t hi, uint32_t c) {
    if (__builtin_expect(a < 0x10000, 1)) {
        const uint8_t* const g = f_codePage(a >> 8);
        if (__builtin_expect(g != 0 && (a & 0xFF) != 0xFF && (a & 0xFFFE) != 0, 1)) return *(const fn_u16*)(g + (a & 0xFF));
    }
    return fn_rd16x(a, hi, c);
}
static inline __attribute__((always_inline)) uint32_t fn_rd8(uint32_t a, uint32_t c) {
    if (__builtin_expect(a < 0x10000, 1)) {
        const uint8_t* const g = f_codePage(a >> 8);
        if (__builtin_expect(g != 0 && (a & 0xFFFE) != 0, 1)) return g[a & 0xFF];
    }
    return fn_rd8x(a, c);
}
static inline __attribute__((always_inline)) bool fn_wr16(uint32_t a, uint32_t hi, uint32_t v, uint32_t c) {
    if (__builtin_expect(a < 0x10000 && f_wr16((uint16_t)a, (uint16_t)v), 1)) return false;
    return fn_wr16x(a, hi, v, c);
}
static inline __attribute__((always_inline)) bool fn_wr8(uint32_t a, uint32_t v, uint32_t c) {
    if (__builtin_expect(a < 0x10000 && f_wr8((uint16_t)a, (uint8_t)v), 1)) return false;
    return fn_wr8x(a, v, c);
}

// Decimal mode ADC and SBC: the full core's code. Returns P's C, Z, V and N.
static uint32_t __attribute__((noinline)) FN_FUNC(fn_decimal)(uint32_t* a, uint32_t v, uint32_t carry, bool sub, bool wide) {
    w65_t t;
    t.a = (uint16_t)*a;
    t.p = (uint8_t)(W65_P_D | carry);
    if (sub) w65i_do_sbc(&t, (uint16_t)v, wide); else w65i_do_adc(&t, (uint16_t)v, wide);
    *a = t.a;
    return t.p;
}

bool __attribute__((noinline)) FN_FUNC(w65fNative)(uint32_t budget)
{
    w65_t* const c = FN_CPU;
    if (c->poll || c->reset_pending || c->stopped || c->nmi_edge || f_extIrq() || f_extNmi()) return false;
    // NMI is an edge: a line still LOW is ignored until it has been HIGH (as w65f_run()).
    if (c->nmi_line) {
        if (F_NMI_LOW(F_LINES())) {
            if (budget > 100) budget = 100;
        } else {
            c->nmi_line = false;
        }
    }

    // The opcodes, by width: N the same for all, M by A's, X by the index registers'.
#define N(l) &&l
#define FN_OPCODES \
    /*00*/ N(core), M(r_izx), N(core), M(r_sr), M(tsb_dp), M(ora_dp), M(m_dp), M(r_dpl), \
    /*08*/ N(php), M(ora_imm), M(asla), N(phd), M(tsb_abs), M(ora_abs), M(m_abs), M(r_lng), \
    /*10*/ N(bpl), M(r_izy), M(r_izp), M(r_sry), M(trb_dp), M(r_dpx), M(m_dpx), M(r_dly), \
    /*18*/ N(clc), M(r_aby), M(inca), N(tcs), M(trb_abs), M(ora_abx), M(m_abx), M(r_lnx), \
    /*20*/ N(jsr), M(r_izx), N(jsl), M(r_sr), M(bit_dp), M(and_dp), M(m_dp), M(r_dpl), \
    /*28*/ N(plp), M(and_imm), M(rola), N(pld), M(bit_abs), M(and_abs), M(m_abs), M(r_lng), \
    /*30*/ N(bmi), M(r_izy), M(r_izp), M(r_sry), M(bit_dpx), M(r_dpx), M(m_dpx), M(r_dly), \
    /*38*/ N(sec), M(r_aby), M(deca), N(tsc), M(bit_abx), M(and_abx), M(m_abx), M(r_lnx), \
    /*40*/ N(rti), M(r_izx), N(wdm), M(r_sr), N(mvp), M(eor_dp), M(m_dp), M(r_dpl), \
    /*48*/ M(pha), M(eor_imm), M(lsra), N(phk), N(jmp), M(eor_abs), M(m_abs), M(r_lng), \
    /*50*/ N(bvc), M(r_izy), M(r_izp), M(r_sry), N(mvn), M(r_dpx), M(m_dpx), M(r_dly), \
    /*58*/ N(cli), M(r_aby), X(phy), N(tcd), N(jml), M(eor_abx), M(m_abx), M(r_lnx), \
    /*60*/ N(rts), M(r_izx), N(per), M(r_sr), M(stz_dp), M(adc_dp), M(m_dp), M(r_dpl), \
    /*68*/ M(pla), M(adc_imm), M(rora), N(rtl), N(jmpi), M(adc_abs), M(m_abs), M(r_lng), \
    /*70*/ N(bvs), M(r_izy), M(r_izp), M(r_sry), M(stz_dpx), M(r_dpx), M(m_dpx), M(r_dly), \
    /*78*/ N(sei), M(r_aby), X(ply), N(tdc), N(jmpx), M(adc_abx), M(m_abx), M(r_lnx), \
    /*80*/ N(bal), M(sta_izx), N(brl), M(sta_sr), X(sty_dp), M(sta_dp), X(stx_dp), M(sta_dpl), \
    /*88*/ X(dey), M(bit_imm), M(txa), N(phb), X(sty_abs), M(sta_abs), X(stx_abs), M(sta_lng), \
    /*90*/ N(bcc), M(sta_izy), M(sta_izp), M(sta_sry), X(sty_dpx), M(sta_dpx), X(stx_dpy), M(sta_dly), \
    /*98*/ M(tya), M(sta_aby), N(txs), X(txy), M(stz_abs), M(sta_abx), M(stz_abx), M(sta_lnx), \
    /*A0*/ X(ldy_imm), M(r_izx), X(ldx_imm), M(r_sr), X(ldy_dp), M(lda_dp), X(ldx_dp), M(r_dpl), \
    /*A8*/ X(tay), M(lda_imm), X(tax), N(plb), X(ldy_abs), M(lda_abs), X(ldx_abs), M(r_lng), \
    /*B0*/ N(bcs), M(r_izy), M(r_izp), M(r_sry), X(ldy_dpx), M(r_dpx), X(ldx_dpy), M(r_dly), \
    /*B8*/ N(clv), M(r_aby), X(tsx), X(tyx), X(ldy_abx), M(lda_abx), X(ldx_aby), M(r_lnx), \
    /*C0*/ X(cpy_imm), M(r_izx), N(rep), M(r_sr), X(cpy_dp), M(cmp_dp), M(m_dp), M(r_dpl), \
    /*C8*/ X(iny), M(cmp_imm), X(dex), N(core), X(cpy_abs), M(cmp_abs), M(m_abs), M(r_lng), \
    /*D0*/ N(bne), M(r_izy), M(r_izp), M(r_sry), N(pei), M(r_dpx), M(m_dpx), M(r_dly), \
    /*D8*/ N(cld), M(r_aby), X(phx), N(core), N(jmli), M(cmp_abx), M(m_abx), M(r_lnx), \
    /*E0*/ X(cpx_imm), M(r_izx), N(sep), M(r_sr), X(cpx_dp), M(sbc_dp), M(m_dp), M(r_dpl), \
    /*E8*/ X(inx), M(sbc_imm), N(nop), N(xba), X(cpx_abs), M(sbc_abs), M(m_abs), M(r_lng), \
    /*F0*/ N(beq), M(r_izy), M(r_izp), M(r_sry), N(pea), M(r_dpx), M(m_dpx), M(r_dly), \
    /*F8*/ N(sed), M(r_aby), X(plx), N(xce), N(jsrx), M(sbc_abx), M(m_abx), M(r_lnx)
    // By P's M and X bits: both 16 bit, X 8 bit, A 8 bit, both 8 bit.
#define M(l) &&l##_16
#define X(l) &&l##_16
    static const void* const FN_CONST(tables)[4][256] = {
        { FN_OPCODES },
#undef X
#define X(l) &&l##_8
        { FN_OPCODES },
#undef M
#undef X
#define M(l) &&l##_8
#define X(l) &&l##_16
        { FN_OPCODES },
#undef X
#define X(l) &&l##_8
        { FN_OPCODES },
    };
#undef M
#undef X
#undef N
#undef FN_OPCODES
    // The operations of the r_ and m_ addressing modes, by the opcode's top 3 bits.
    static const void* const FN_CONST(aluOp)[2][8] = {
        { &&ora_v_16, &&and_v_16, &&eor_v_16, &&adc_v_16, &&core, &&lda_v_16, &&cmp_v_16, &&sbc_v_16 },
        { &&ora_v_8, &&and_v_8, &&eor_v_8, &&adc_v_8, &&core, &&lda_v_8, &&cmp_v_8, &&sbc_v_8 } };
    static const void* const FN_CONST(rmwOp)[2][8] = {
        { &&asl_v_16, &&rol_v_16, &&lsr_v_16, &&ror_v_16, &&core, &&core, &&dec_v_16, &&inc_v_16 },
        { &&asl_v_8, &&rol_v_8, &&lsr_v_8, &&ror_v_8, &&core, &&core, &&dec_v_8, &&inc_v_8 } };

    uint32_t A = c->a, X = c->x, Y = c->y, S = c->s;   // clean: 16 bits (X, Y 8 when 8 bit)
    uint32_t D = c->d, db = (uint32_t)c->dbr << 16, pb = (uint32_t)c->pbr << 16;
    uint32_t dl;                   // 1 if D's low byte isn't 0: a cycle more in the direct page
    uint32_t P;                    // I D X M. The others:
    int32_t nz;                    // N: negative, Z: the low 16 bits 0
    uint32_t cf;                   // C: 0 or 1
    uint32_t vf;                   // V: bit 31
    uint32_t xw;                   // 1: X and Y are 16 bit
    const void* const* tbl;
    uint32_t ea = 0, hi = 0, v = 0, opc;
    // The code: op is where the next byte is. Good up to lim in sequence; for a branch, cpSpan bytes from cpMin on:
    // the page, and those next to it that have been used since and follow each other in memory.
    // The address of op is the low 16 bits of op + pcAdj.
    uintptr_t op, lim = 0, cpMin = 0, cpSpan = 0, pcAdj = 0;
    uint8_t cb[4];
    bool needCore = false, general = false;   // the next instruction: for the full core, for f_general()
    // cyc counts up from -budget to 0; W65F's F_STOP(), see w65f_run().
    uint32_t stopAdj = 0;
    uint32_t cyc = 0u - budget;

#define F_NOW()     (cyc + budget - stopAdj)
    // The time given to the host for an access: of its bus cycle, k cycles into the instruction, less SCPU_IN_INSN (3,
    // turbo.h), which the host adds. (Below 0 at a batch's start: the sum is right.) Data is at the end: n cycles in
    // all, w of them for 16 bit data. test_w65fast.c compares each one with the full core's.
#define F_AT(k)     (F_NOW() + (uint32_t)(k) - 3)
#define F_ATEND(n)  F_AT((n) - 1)
#define F_STOP()    { if (!stopAdj) { stopAdj = 0x40000000u; cyc += stopAdj; } }
#define PC()        ((uint32_t)(uint16_t)(op + pcAdj))
#define SETPC(p)    (op = (uintptr_t)(p) - pcAdj)
#define DISPATCH()  { opc = *(const uint8_t*)op++; goto *tbl[opc]; }
#define NEXT(n)     { cyc += (n); if (__builtin_expect((int32_t)cyc < 0 && op < lim, 1)) DISPATCH() goto nextSlow; }
#define END(n)      { cyc += (n); goto next; }            // NEXT() in less code, a few clocks slower
#define FLOW(n)     { cyc += (n); goto flow; }            // after a jump, or I clear: interrupts are tested
#define ARG8()      (op++, (uint32_t)((const uint8_t*)op)[-1])
#define ARG16()     (op += 2, (uint32_t)*(const fn_u16*)(op - 2))
#define B0(a)       ((uint32_t)(uint16_t)(a))             // an address in bank 0, wrapping there
#define B24(a)      ((a) & 0xFFFFFFu)
#define RD8(a)      fn_rd8((a), F_NOW())
#define RD8T(a, t)  fn_rd8((a), (t))
#define RD16T(a, t) ({ const uint32_t a_ = (a); fn_rd16(a_, B24(a_ + 1), (t)); })
#define RD16B0T(a, t) ({ const uint32_t a_ = (a); fn_rd16(a_, B0(a_ + 1), (t)); })
#define RD16B0(a)   ({ const uint32_t a_ = (a); fn_rd16(a_, B0(a_ + 1), F_NOW()); })
#define WR8(a, b, t) { if (__builtin_expect(fn_wr8((a), (b), (t)), 0)) F_STOP(); }
#define WR16H(a, h, b, t) { if (__builtin_expect(fn_wr16((a), (h), (b), (t)), 0)) F_STOP(); }
#define WR16(a, b, t)   { const uint32_t a_ = (a); WR16H(a_, B24(a_ + 1), b, t) }
#define WR16B0(a, b, t) { const uint32_t a_ = (a); WR16H(a_, B0(a_ + 1), b, t) }
#define PUSH8(b, k)     { WR8(S, (b), F_AT(k)); S = B0(S - 1); }        // k: the (first) push's cycle
#define PUSH16(b, k)    { const uint32_t b_ = (b); S = B0(S - 2); WR16B0(B0(S + 1), b_ | FN_HIGH_FIRST, F_AT(k)); }
#define POP8()      ({ S = B0(S + 1); RD8(S); })
#define POP16()     ({ const uint32_t s_ = B0(S + 1); S = B0(S + 2); RD16B0(s_); })
#define PACK_P()    ((nz < 0 ? 0x80u : 0) | ((nz & 0xFFFF) ? 0 : 0x02u) | cf | ((vf >> 31) << 6) | P)
#define UNPACK_NZCV(p) { const uint32_t q_ = (p); nz = (int32_t)(((q_ & 0x80) << 24) | ((q_ & 0x02) ? 0 : 1)); cf = q_ & 1; vf = q_ << 25; }
#define SET_P(p)    { const uint32_t p_ = (p); UNPACK_NZCV(p_); P = p_ & 0x3C; SET_WIDTHS(); }
#define SET_WIDTHS() { tbl = tables[P >> 4]; xw = !(P & 0x10); if (!xw) { X &= 0xFF; Y &= 0xFF; } }

    // The operations, by width. ALO: A's bits that take part.
#define NZ_16(r)    (nz = (int16_t)(r))
#define NZ_8(r)     (nz = (int8_t)(r))
#define SETA_16(r)  { A = (uint16_t)(r); NZ_16(A); }
#define SETA_8(r)   { const uint32_t r_ = (r); NZ_8(r_); A = (A & 0xFF00) | (uint8_t)r_; }
#define SETX_16(R, r) { R = (uint16_t)(r); NZ_16(R); }
#define SETX_8(R, r)  { R = (uint8_t)(r); NZ_8(R); }
#define ora_16(m)   SETA_16(A | (m))
#define ora_8(m)    SETA_8(A | (m))
#define and_16(m)   SETA_16(A & (m))
#define and_8(m)    SETA_8(A & (m))
#define eor_16(m)   SETA_16(A ^ (m))
#define eor_8(m)    SETA_8(A ^ (m))
#define lda_16(m)   SETA_16(m)
#define lda_8(m)    SETA_8(m)
#define ADD_16(m)   { const uint32_t m_ = (m), s_ = A + m_ + cf; vf = (~(A ^ m_) & (A ^ s_)) << 16; cf = s_ >> 16; SETA_16(s_); }
#define ADD_8(m)    { const uint32_t m_ = (m), l_ = (uint8_t)A, s_ = l_ + m_ + cf; vf = (~(l_ ^ m_) & (l_ ^ s_)) << 24; cf = s_ >> 8; SETA_8(s_); }
#define FN_DEC(m, f) if (__builtin_expect(P & W65_P_D, 0)) { v = (m) | (f); goto decimal; }
#define adc_16(m)   { const uint32_t n_ = (m); FN_DEC(n_, 0) ADD_16(n_) }
#define adc_8(m)    { const uint32_t n_ = (m); FN_DEC(n_, 0x20000u) ADD_8(n_) }
#define sbc_16(m)   { const uint32_t n_ = (m); FN_DEC(n_, 0x10000u) ADD_16(n_ ^ 0xFFFF) }
#define sbc_8(m)    { const uint32_t n_ = (m); FN_DEC(n_, 0x30000u) ADD_8(n_ ^ 0xFF) }
#define CMPR_16(R, m) { const uint32_t m_ = (m), r_ = (R); cf = r_ >= m_; NZ_16(r_ - m_); }
#define CMPR_8(R, m)  { const uint32_t m_ = (m), r_ = (uint8_t)(R); cf = r_ >= m_; NZ_8(r_ - m_); }
#define cmp_16(m)   CMPR_16(A, m)
#define cmp_8(m)    CMPR_8(A, m)
#define cpx_16(m)   CMPR_16(X, m)
#define cpx_8(m)    CMPR_8(X, m)
#define cpy_16(m)   CMPR_16(Y, m)
#define cpy_8(m)    CMPR_8(Y, m)
#define ldx_16(m)   SETX_16(X, m)
#define ldx_8(m)    SETX_8(X, m)
#define ldy_16(m)   SETX_16(Y, m)
#define ldy_8(m)    SETX_8(Y, m)
#define bit_16(m)   { const uint32_t m_ = (m); vf = m_ << 17; nz = (int32_t)(((m_ & 0x8000) << 16) | (A & m_)); }
#define bit_8(m)    { const uint32_t m_ = (m); vf = m_ << 25; nz = (int32_t)(((m_ & 0x80) << 24) | (A & m_)); }
#define BITZ(z)     (nz = (int32_t)(((uint32_t)nz & 0x80000000u) | (z)))   // Z only (BIT #, TSB, TRB)
#define asl_16(m)   { cf = (m) >> 15; m = (uint16_t)((m) << 1); NZ_16(m); }
#define asl_8(m)    { cf = (m) >> 7; m = (uint8_t)((m) << 1); NZ_8(m); }
#define rol_16(m)   { const uint32_t c_ = cf; cf = (m) >> 15; m = (uint16_t)(((m) << 1) | c_); NZ_16(m); }
#define rol_8(m)    { const uint32_t c_ = cf; cf = (m) >> 7; m = (uint8_t)(((m) << 1) | c_); NZ_8(m); }
#define lsr_16(m)   { cf = (m) & 1; m = (m) >> 1; NZ_16(m); }
#define lsr_8(m)    { cf = (m) & 1; m = (m) >> 1; NZ_8(m); }
#define ror_16(m)   { const uint32_t c_ = cf; cf = (m) & 1; m = ((m) >> 1) | (c_ << 15); NZ_16(m); }
#define ror_8(m)    { const uint32_t c_ = cf; cf = (m) & 1; m = ((m) >> 1) | (c_ << 7); NZ_8(m); }
#define inc_16(m)   { m = (uint16_t)((m) + 1); NZ_16(m); }
#define inc_8(m)    { m = (uint8_t)((m) + 1); NZ_8(m); }
#define dec_16(m)   { m = (uint16_t)((m) - 1); NZ_16(m); }
#define dec_8(m)    { m = (uint8_t)((m) - 1); NZ_8(m); }

    // Effective addresses. Direct page and stack relative ones wrap in bank 0 (RD16B0), the others carry on.
#define EA_DP       ea = B0(D + ARG8())
#define EA_DPX      ea = B0(D + ARG8() + X)
#define EA_DPY      ea = B0(D + ARG8() + Y)
#define EA_SR       ea = B0(S + ARG8())
#define EA_ABS      ea = db | ARG16()
#define EA_IDX(b, i) { const uint32_t b_ = (b); ea = B24(db + b_ + (i)); }
#define EA_IDXR(b, i) { const uint32_t b_ = (b); ea = B24(db + b_ + (i)); cyc += xw | (((b_ & 0xFF) + ((i) & 0xFF)) >> 8); }  /* a read: +1 if 16 bit or into another page */
#define EA_ABX      EA_IDX(ARG16(), X)
#define EA_ABY      EA_IDX(ARG16(), Y)
#define EA_ABXR     EA_IDXR(ARG16(), X)
#define EA_ABYR     EA_IDXR(ARG16(), Y)
#define EA_LNG      { ea = ARG16(); ea |= ARG8() << 16; }
#define EA_LNX      { EA_LNG; ea = B24(ea + X); }
#define EA_IZP      { EA_DP; ea = db | RD16B0(ea); }
#define EA_IZX      { EA_DPX; ea = db | RD16B0(ea); }
#define EA_IZY      { EA_DP; EA_IDX(RD16B0(ea), Y); }
#define EA_IZYR     { EA_DP; EA_IDXR(RD16B0(ea), Y); }
#define EA_DPL      { EA_DP; const uint32_t l_ = RD16B0(ea); ea = l_ | (RD8(B0(ea + 2)) << 16); }
#define EA_DLY      { EA_DPL; ea = B24(ea + Y); }
#define EA_SRY      { EA_SR; EA_IDX(RD16B0(ea), Y); }
    // Extra cycles for 16 bit data
#define W_16 1
#define W_8  0
#define RDW_16(a, t)   RD16T(a, t)
#define RDW_8(a, t)    RD8T(a, t)
#define RDWB0_16(a, t) RD16B0T(a, t)
#define RDWB0_8(a, t)  RD8T(a, t)
#define WRW_16(a, b, t)   WR16(a, b, t)
#define WRW_8(a, b, t)    WR8(a, b, t)
#define WRWB0_16(a, b, t) WR16B0(a, b, t)
#define WRWB0_8(a, b, t)  WR8(a, b, t)
#define IMM_16      ARG16()
#define IMM_8       ARG8()

    SET_P(c->p);
    dl = (D & 0xFF) != 0;
    SETPC(c->pc);

    // ---- after a jump: the interrupt lines, as w65f_run() (here and at the batch's start, not every instruction)
flow:
    if ((int32_t)cyc >= 0) goto out;
    {
        const uint32_t g = F_LINES();
        if (__builtin_expect(F_NMI_LOW(g) || F_IRQ_LOW(g), 0)) {
            if (F_NMI_LOW(g) && !c->nmi_line) { c->nmi_line = true; c->nmi_edge = true; c->poll = true; needCore = true; goto out; }
            if (!(P & W65_P_I) && F_IRQ_LOW(g) && f_irqConfirm()) { c->poll = true; needCore = true; goto out; }
        }
    }
    if (__builtin_expect(F_DUE(), 0) && cyc != 0u - budget) goto out;
    if (__builtin_expect(op - cpMin < cpSpan, 1)) DISPATCH()
    goto newPage;
next:
    if (__builtin_expect((int32_t)cyc < 0 && op < lim, 1)) DISPATCH()
nextSlow:
    if ((int32_t)cyc >= 0) goto out;
newPage: {
        // Another page, or the end of one. A page is good up to where any instruction (4 bytes) still fits; there, to
        // its last byte if the next page follows it in memory (looked up only then: most jumps never get that far),
        // else the instruction is gathered into cb[].
        // Never kept: bank 0's page $E4 (the hook at $E444), and $00/$01 (the 6510 port, read by f_rd()).
        const uint32_t pc = PC(), a24 = pb | pc, at = pc & 0xFF;
        if (__builtin_expect(a24 == 0xE444, 0)) { needCore = true; goto out; }
        const uintptr_t b = (uintptr_t)fn_code(a24);
        if (__builtin_expect(b != 0 && (a24 >> 8) != 0xE4 && a24 >= 2, 1)) {
            uint32_t good = 0xFD;
            if (__builtin_expect(at >= 0xFD, 0)) {
                if (pc >= 0xFF00 || (uintptr_t)fn_code(a24 + 0x100) != b + 256) goto gather;
                good = 0x100;
            }
            // Next to the pages kept (in memory and by address), or the last of them again: it joins them, so a loop
            // over a page's end soon stays within. A change of the memory map ends the batch.
            op = b + at;
            const uintptr_t adj = (uintptr_t)pc - op;
            if (cpSpan == 0 || adj != pcAdj) {
                pcAdj = adj;
                cpMin = b; lim = b + good;
            } else if (b == lim || b + 0xFD == lim) {
                lim = b + good;
            } else {
                if (b + 256 != cpMin) lim = b + good;
                cpMin = b;
            }
            if (__builtin_expect(a24 < 0x100, 0)) cpMin = b + 2;
            cpSpan = lim - cpMin;
            DISPATCH()
        }
gather:
        for (uint32_t i = 0; i < 4; i++) {
            const uint32_t a = pb | (uint16_t)(pc + i);
            const uint8_t* const q = fn_code(a);
            if (a < 2) cb[i] = (uint8_t)RD8(a);
            else if (q) cb[i] = q[a & 0xFF];
            else if (pb) cb[i] = (uint8_t)(pb >> 16);
            else { general = true; goto out; }
        }
        lim = 0; cpSpan = 0;
        op = (uintptr_t)cb;
        pcAdj = (uintptr_t)pc - op;
        DISPATCH()
    }

    // ---- ADC, SBC in decimal mode (their cycles are counted). v: the data, bit 16 SBC, bit 17 8 bit
decimal: {
        uint32_t a = A;
        const uint32_t p = fn_decimal(&a, v & 0xFFFF, cf, (v >> 16) & 1, !(v & 0x20000u));
        A = a;
        UNPACK_NZCV(p);
        END(0)
    }

    // ---- ORA AND EOR ADC LDA CMP SBC: the common modes in full
#define ALU_W(o, w) \
    o##_imm_##w: { const uint32_t d_ = IMM_##w; cyc += 2 + W_##w; o##_##w(d_) } NEXT(0) \
    o##_dp_##w:  { EA_DP; const uint32_t d_ = RDWB0_##w(ea, F_ATEND(3 + dl)); cyc += 3 + W_##w + dl; o##_##w(d_) } NEXT(0) \
    o##_abs_##w: { EA_ABS; const uint32_t d_ = RDW_##w(ea, F_ATEND(4)); cyc += 4 + W_##w; o##_##w(d_) } NEXT(0) \
    o##_abx_##w: { EA_ABXR; const uint32_t d_ = RDW_##w(ea, F_ATEND(4)); cyc += 4 + W_##w; o##_##w(d_) } NEXT(0) \
    o##_v_##w:   { o##_##w(v) } END(0)
#define ALU(o) ALU_W(o, 16) ALU_W(o, 8)
    ALU(ora) ALU(and) ALU(eor) ALU(adc) ALU(lda) ALU(cmp) ALU(sbc)
    // The others: the data, then the operation (o##_v above)
#define ALU_R(m, EA, R, n, w) r_##m##_##w: { EA; v = R##_##w(ea, F_ATEND(n)); cyc += (n) + W_##w; } goto *aluOp[1 - W_##w][opc >> 5];
#define ALU_MODES(w) \
    ALU_R(dpx, EA_DPX, RDWB0, 4 + dl, w) \
    ALU_R(aby, EA_ABYR, RDW, 4, w) \
    ALU_R(izp, EA_IZP, RDW, 5 + dl, w) \
    ALU_R(izx, EA_IZX, RDW, 6 + dl, w) \
    ALU_R(izy, EA_IZYR, RDW, 5 + dl, w) \
    ALU_R(dpl, EA_DPL, RDW, 6 + dl, w) \
    ALU_R(dly, EA_DLY, RDW, 6 + dl, w) \
    ALU_R(lng, EA_LNG, RDW, 5, w) \
    ALU_R(lnx, EA_LNX, RDW, 5, w) \
    ALU_R(sr, EA_SR, RDWB0, 4, w) \
    ALU_R(sry, EA_SRY, RDW, 7, w)
    ALU_MODES(16) ALU_MODES(8)

    // ---- stores
// (st_: the write shared. The instruction's cycles are counted by then: F_ATEND(0), less one more for 16 bit data.)
#define ST_FULL(l, EA, W, n, val, w) l##_##w: { EA; W##_##w(ea, val, F_ATEND(n)); } NEXT((n) + W_##w)
#define ST_ONE(l, EA, W, n, val, w) l##_##w: { EA; hi = HI_##W(ea + 1); v = (val); cyc += (n) + W_##w; } goto st_##w;
#define HI_WRW(a)   B24(a)
#define HI_WRWB0(a) B0(a)
#define STA_W(w) \
    ST_FULL(sta_dp, EA_DP, WRWB0, 3 + dl, A, w) \
    ST_ONE(sta_dpx, EA_DPX, WRWB0, 4 + dl, A, w) \
    ST_FULL(sta_abs, EA_ABS, WRW, 4, A, w) \
    ST_FULL(sta_abx, EA_ABX, WRW, 5, A, w) \
    ST_ONE(sta_aby, EA_ABY, WRW, 5, A, w) \
    ST_ONE(sta_izp, EA_IZP, WRW, 5 + dl, A, w) \
    ST_ONE(sta_izx, EA_IZX, WRW, 6 + dl, A, w) \
    ST_ONE(sta_izy, EA_IZY, WRW, 6 + dl, A, w) \
    ST_ONE(sta_dpl, EA_DPL, WRW, 6 + dl, A, w) \
    ST_ONE(sta_dly, EA_DLY, WRW, 6 + dl, A, w) \
    ST_ONE(sta_lng, EA_LNG, WRW, 5, A, w) \
    ST_ONE(sta_lnx, EA_LNX, WRW, 5, A, w) \
    ST_ONE(sta_sr, EA_SR, WRWB0, 4, A, w) \
    ST_ONE(sta_sry, EA_SRY, WRW, 7, A, w) \
    ST_ONE(stz_dp, EA_DP, WRWB0, 3 + dl, 0, w) \
    ST_ONE(stz_dpx, EA_DPX, WRWB0, 4 + dl, 0, w) \
    ST_ONE(stz_abs, EA_ABS, WRW, 4, 0, w) \
    ST_ONE(stz_abx, EA_ABX, WRW, 5, 0, w) \
    ST_ONE(stx_dp, EA_DP, WRWB0, 3 + dl, X, w) \
    ST_ONE(stx_dpy, EA_DPY, WRWB0, 4 + dl, X, w) \
    ST_ONE(stx_abs, EA_ABS, WRW, 4, X, w) \
    ST_ONE(sty_dp, EA_DP, WRWB0, 3 + dl, Y, w) \
    ST_ONE(sty_dpx, EA_DPX, WRWB0, 4 + dl, Y, w) \
    ST_ONE(sty_abs, EA_ABS, WRW, 4, Y, w)
    STA_W(16) STA_W(8)
st_16: if (__builtin_expect(fn_wr16(ea, hi, v, F_ATEND(-1)), 0)) F_STOP() goto next;
st_8:  if (__builtin_expect(fn_wr8(ea, v, F_ATEND(0)), 0)) F_STOP() goto next;

    // ---- LDX LDY CPX CPY BIT
#define RD_IMM(o, w) o##_imm_##w: { const uint32_t d_ = IMM_##w; o##_##w(d_) } NEXT(2 + W_##w)
#define RD_ONE(l, o, EA, R, n, w) l##_##w: { EA; const uint32_t d_ = R##_##w(ea, F_ATEND(n)); o##_##w(d_) } END((n) + W_##w)
#define LDXY_W(w) \
    RD_IMM(ldx, w) RD_IMM(ldy, w) RD_IMM(cpx, w) RD_IMM(cpy, w) \
    RD_ONE(ldx_dp, ldx, EA_DP, RDWB0, 3 + dl, w)   RD_ONE(ldy_dp, ldy, EA_DP, RDWB0, 3 + dl, w) \
    RD_ONE(ldx_dpy, ldx, EA_DPY, RDWB0, 4 + dl, w) RD_ONE(ldy_dpx, ldy, EA_DPX, RDWB0, 4 + dl, w) \
    RD_ONE(ldx_abs, ldx, EA_ABS, RDW, 4, w)        RD_ONE(ldy_abs, ldy, EA_ABS, RDW, 4, w) \
    RD_ONE(ldx_aby, ldx, EA_ABYR, RDW, 4, w)       RD_ONE(ldy_abx, ldy, EA_ABXR, RDW, 4, w) \
    RD_ONE(cpx_dp, cpx, EA_DP, RDWB0, 3 + dl, w)   RD_ONE(cpy_dp, cpy, EA_DP, RDWB0, 3 + dl, w) \
    RD_ONE(cpx_abs, cpx, EA_ABS, RDW, 4, w)        RD_ONE(cpy_abs, cpy, EA_ABS, RDW, 4, w) \
    RD_ONE(bit_dp, bit, EA_DP, RDWB0, 3 + dl, w)   RD_ONE(bit_dpx, bit, EA_DPX, RDWB0, 4 + dl, w) \
    RD_ONE(bit_abs, bit, EA_ABS, RDW, 4, w)        RD_ONE(bit_abx, bit, EA_ABXR, RDW, 4, w) \
    bit_imm_##w: { const uint32_t d_ = IMM_##w; BITZ(A & d_); } END(2 + W_##w)
    LDXY_W(16) LDXY_W(8)

    // ---- read-modify-write: the data and hi (its high byte's address), the operation, the write (high byte first)
#define RMW_R(m, EA, WRAP, R, n, w) m_##m##_##w: { EA; hi = WRAP(ea + 1); v = R##_##w(ea, F_ATEND((n) - 2)); cyc += (n) + 2 * W_##w; } goto *rmwOp[1 - W_##w][opc >> 5];
#define RMW_OP(o, w) o##_v_##w: { o##_##w(v) } goto rmwDone_##w;
#define TSB_ONE(l, NEW, EA, WRAP, R, n, w) l##_##w: { EA; hi = WRAP(ea + 1); v = R##_##w(ea, F_ATEND((n) - 2)); cyc += (n) + 2 * W_##w; \
                      const uint32_t t_ = v & A; v = (NEW); BITZ(t_); } goto rmwDone_##w;
#define RMW_W(w) \
    RMW_R(dp, EA_DP, B0, RDWB0, 5 + dl, w) RMW_R(dpx, EA_DPX, B0, RDWB0, 6 + dl, w) \
    RMW_R(abs, EA_ABS, B24, RDW, 6, w)     RMW_R(abx, EA_ABX, B24, RDW, 7, w) \
    RMW_OP(asl, w) RMW_OP(rol, w) RMW_OP(lsr, w) RMW_OP(ror, w) RMW_OP(dec, w) RMW_OP(inc, w) \
    TSB_ONE(tsb_dp, v | A, EA_DP, B0, RDWB0, 5 + dl, w)   TSB_ONE(tsb_abs, v | A, EA_ABS, B24, RDW, 6, w) \
    TSB_ONE(trb_dp, v & ~A, EA_DP, B0, RDWB0, 5 + dl, w)  TSB_ONE(trb_abs, v & ~A, EA_ABS, B24, RDW, 6, w)
    RMW_W(16) RMW_W(8)
rmwDone_16: v = (uint16_t)v | FN_HIGH_FIRST; goto st_16;
rmwDone_8:  goto st_8;

    // ---- A and the index registers
#define ACC(o, w) o##a_##w: { uint32_t a_ = LOWA_##w; o##_##w(a_) PUTA_##w(a_); } NEXT(2)
#define LOWA_16     A
#define LOWA_8      ((uint8_t)A)
#define PUTA_16(r)  A = (r)
#define PUTA_8(r)   A = (A & 0xFF00) | (r)
#define A_W(w) \
    ACC(asl, w) ACC(lsr, w) ACC(rol, w) ACC(ror, w) ACC(inc, w) ACC(dec, w) \
    txa_##w: SETA_##w(X) NEXT(2) \
    tya_##w: SETA_##w(Y) NEXT(2) \
    pla_##w: { const uint32_t d_ = POPW_##w; SETA_##w(d_) } END(4 + W_##w) \
    pha_##w: PUSHW_##w(A, 2) END(3 + W_##w)
#define POPW_16     POP16()
#define POPW_8      POP8()
#define PUSHW_16(b, k) PUSH16(b, k)
#define PUSHW_8(b, k)  PUSH8(b, k)
    A_W(16) A_W(8)
#define X_W(w) \
    tax_##w: SETX_##w(X, A) NEXT(2) \
    tay_##w: SETX_##w(Y, A) NEXT(2) \
    tsx_##w: SETX_##w(X, S) NEXT(2) \
    txy_##w: SETX_##w(Y, X) NEXT(2) \
    tyx_##w: SETX_##w(X, Y) NEXT(2) \
    inx_##w: SETX_##w(X, X + 1) NEXT(2) \
    iny_##w: SETX_##w(Y, Y + 1) NEXT(2) \
    dex_##w: SETX_##w(X, X - 1) NEXT(2) \
    dey_##w: SETX_##w(Y, Y - 1) NEXT(2) \
    plx_##w: { const uint32_t d_ = POPW_##w; SETX_##w(X, d_) } END(4 + W_##w) \
    ply_##w: { const uint32_t d_ = POPW_##w; SETX_##w(Y, d_) } END(4 + W_##w) \
    phx_##w: PUSHW_##w(X, 2) END(3 + W_##w) \
    phy_##w: PUSHW_##w(Y, 2) END(3 + W_##w)
    X_W(16) X_W(8)
xba: A = ((A >> 8) | (A << 8)) & 0xFFFF; NZ_8(A); END(3)
tcd: D = A; dl = (D & 0xFF) != 0; NZ_16(A); END(2)
tdc: A = D; NZ_16(A); END(2)
tcs: S = A; END(2)
tsc: A = S; NZ_16(A); END(2)
txs: S = X; END(2)

    // ---- flags and widths
clc: cf = 0; NEXT(2)
sec: cf = 1; NEXT(2)
clv: vf = 0; END(2)
cld: P &= ~(uint32_t)W65_P_D; END(2)
sed: P |= W65_P_D; END(2)
sei: P |= W65_P_I; END(2)
cli: P &= ~(uint32_t)W65_P_I; FLOW(2)
nop: END(2)
wdm: op++; END(2)
rep: { const uint32_t d_ = ARG8(); P &= ~d_;
        if (d_ & 0xC3) UNPACK_NZCV(PACK_P() & ~d_)
        SET_WIDTHS() if (d_ & W65_P_I) FLOW(3) } END(3)
sep: { const uint32_t d_ = ARG8(); P |= d_ & 0x3C;
        if (d_ & 0xC3) UNPACK_NZCV(PACK_P() | d_)
        SET_WIDTHS() } END(3)
php: PUSH8(PACK_P(), 2) END(3)
plp: { const uint32_t d_ = POP8(); SET_P(d_) } FLOW(4)
xce:                                       // C is now E, which was 0
    if (cf) {                              // emulation mode: w65f_run()
        cf = 0;
        c->e = true;
        P |= W65_P_M | W65_P_X;
        SET_WIDTHS()
        S = 0x100 | (S & 0xFF);
        cyc += 2;
        goto out;
    }
    END(2)

    // ---- the bank registers, D, and the effective address pushes
phb: PUSH8(db >> 16, 2) END(3)
phk: PUSH8(pb >> 16, 2) END(3)
phd: PUSH16(D, 2) END(4)
plb: { const uint32_t d_ = POP8(); db = d_ << 16; NZ_8(d_); } END(4)
pld: D = POP16(); dl = (D & 0xFF) != 0; NZ_16(D); END(5)
pea: { const uint32_t d_ = ARG16(); PUSH16(d_, 3) } END(5)
pei: { EA_DP; const uint32_t d_ = RD16B0(ea); PUSH16(d_, 4 + dl) } END(6 + dl)
per: { const uint32_t d_ = ARG16(); PUSH16(B0(PC() + d_), 4) } END(6)

    // ---- branches, jumps
#define BRANCH(l, cond) l: { const int32_t d_ = (int8_t)ARG8(); if (cond) { op += d_; FLOW(3) } } NEXT(2)
    BRANCH(bpl, nz >= 0)
    BRANCH(bmi, nz < 0)
    BRANCH(bvc, !(vf >> 31))
    BRANCH(bvs, vf >> 31)
    BRANCH(bcc, !cf)
    BRANCH(bcs, cf)
    BRANCH(bne, (nz & 0xFFFF) != 0)
    BRANCH(beq, (nz & 0xFFFF) == 0)
bal: { const int32_t d_ = (int8_t)ARG8(); op += d_; } FLOW(3)
brl: { const int32_t d_ = (int16_t)ARG16(); op += d_; } FLOW(4)
#define NEWBANK(b) { pb = (b); lim = 0; cpSpan = 0; }      // the code page kept is another bank's
jmp:  { const uint32_t t_ = ARG16(); SETPC(t_); } FLOW(3)
jml:  { const uint32_t t_ = ARG16(); NEWBANK(ARG8() << 16) SETPC(t_); } FLOW(4)
jmpi: { const uint32_t t_ = RD16B0(ARG16()); SETPC(t_); } FLOW(5)
jmli: { ea = ARG16(); const uint32_t t_ = RD16B0(ea); NEWBANK(RD8(B0(ea + 2)) << 16) SETPC(t_); } FLOW(6)
#define RDTABLE()  { ea = pb | B0(ea + X); v = fn_rd16(ea, pb | B0(ea + 1), F_NOW()); }
jmpx: ea = ARG16(); RDTABLE() SETPC(v); FLOW(6)
jsr:  { const uint32_t t_ = ARG16(); PUSH16(B0(PC() - 1), 4) SETPC(t_); } FLOW(6)
    // These two push before they read the operand's last byte, which the push can be over: read then, from memory, not
    // through op (cb[] has a copy).
#define LATE_ARG8() ({ const uint32_t a_ = pb | PC(); op++; RD8(a_); })
jsrx: ea = ARG8(); PUSH16(PC(), 2) ea |= LATE_ARG8() << 8; RDTABLE() SETPC(v); FLOW(8)
jsl:  { const uint32_t t_ = ARG16(); PUSH8(pb >> 16, 3) const uint32_t b_ = LATE_ARG8() << 16; PUSH16(B0(PC() - 1), 6) NEWBANK(b_) SETPC(t_); } FLOW(8)
rts:  { const uint32_t t_ = POP16(); SETPC(B0(t_ + 1)); } FLOW(6)
rtl:  { const uint32_t t_ = POP16(); NEWBANK(POP8() << 16) SETPC(B0(t_ + 1)); } FLOW(6)
rti:  { const uint32_t p2_ = POP8(); SET_P(p2_) const uint32_t t_ = POP16(); NEWBANK(POP8() << 16) SETPC(t_); } FLOW(7)

    // ---- block moves: interrupts between the bytes
mvn: v = 1; goto blockMove;
mvp: v = ~0u;
blockMove: {
        const uint32_t to = (db = ARG8() << 16) | Y, from = (ARG8() << 16) | X;
        // Memory to memory: up to the end of a page. Not over this instruction (within a page of it: read again for
        // each byte), nor from or to $00/$01.
        const volatile uint8_t* p = from < 0x100 ? 0 : fn_code(from);
        volatile uint8_t* q = to < 0x100 ? 0 : to < 0x10000 ? f_wrPage(to >> 8) : f_bankPtr(to & ~0xFFu);
        if (__builtin_expect(p != 0 && q != 0 && cpSpan != 0 && (uintptr_t)q - (op - 0x200) >= 0x300, 1)) {
            const uint32_t x = X & 0xFF, y = Y & 0xFF;
            uint32_t n = (int32_t)v > 0 ? 256 - (x > y ? x : y) : (x < y ? x : y) + 1;
            if (n > A + 1) n = A + 1;
            uint32_t left = n;
            p += x; q += y;
            for (;;) {
                *q = *p;
                p += (int32_t)v; q += (int32_t)v;
                cyc += 7;
                if (--left == 0 || (int32_t)cyc >= 0) break;
                const uint32_t g = F_LINES();
                if (__builtin_expect(F_NMI_LOW(g) || (F_IRQ_LOW(g) && !(P & W65_P_I)) || F_DUE(), 0)) break;
            }
            n -= left;
            A = B0(A - n);
            v *= n;
        } else {
            const uint32_t d = RD8T(from, F_AT(3));
            WR8(to, d, F_AT(4));
            cyc += 7;
            A = B0(A - 1);
        }
        X = B0(X + v); Y = B0(Y + v);
        if (!xw) { X &= 0xFF; Y &= 0xFF; }
        if (A == 0xFFFF) END(0)
        op -= 3;
        FLOW(0)
    }

core:                                      // the full core runs this one
    op--;
    needCore = true;
out:
    c->pc = (uint16_t)PC();
    c->pbr = (uint8_t)(pb >> 16);
    c->dbr = (uint8_t)(db >> 16);
    c->d = (uint16_t)D;
    c->a = (uint16_t)A;
    c->x = (uint16_t)X;
    c->y = (uint16_t)Y;
    c->s = (uint16_t)S;
    c->p = (uint8_t)PACK_P();
    statCycles += F_NOW();
    return general ? f_general(1) : !needCore;

#undef F_NOW
#undef F_AT
#undef F_ATEND
#undef RD8T
#undef RD16T
#undef RD16B0T
#undef LATE_ARG8
#undef F_STOP
#undef PC
#undef SETPC
#undef DISPATCH
#undef NEXT
#undef END
#undef FLOW
#undef ARG8
#undef ARG16
#undef B0
#undef B24
#undef RD8
#undef RD16B0
#undef WR8
#undef WR16H
#undef WR16
#undef WR16B0
#undef PUSH8
#undef PUSH16
#undef POP8
#undef POP16
#undef PACK_P
#undef UNPACK_NZCV
#undef SET_P
#undef SET_WIDTHS
#undef NZ_16
#undef NZ_8
#undef SETA_16
#undef SETA_8
#undef SETX_16
#undef SETX_8
#undef ora_16
#undef ora_8
#undef and_16
#undef and_8
#undef eor_16
#undef eor_8
#undef lda_16
#undef lda_8
#undef ADD_16
#undef ADD_8
#undef FN_DEC
#undef adc_16
#undef adc_8
#undef sbc_16
#undef sbc_8
#undef CMPR_16
#undef CMPR_8
#undef cmp_16
#undef cmp_8
#undef cpx_16
#undef cpx_8
#undef cpy_16
#undef cpy_8
#undef ldx_16
#undef ldx_8
#undef ldy_16
#undef ldy_8
#undef bit_16
#undef bit_8
#undef BITZ
#undef asl_16
#undef asl_8
#undef rol_16
#undef rol_8
#undef lsr_16
#undef lsr_8
#undef ror_16
#undef ror_8
#undef inc_16
#undef inc_8
#undef dec_16
#undef dec_8
#undef EA_DP
#undef EA_DPX
#undef EA_DPY
#undef EA_SR
#undef EA_ABS
#undef EA_IDX
#undef EA_IDXR
#undef EA_ABX
#undef EA_ABY
#undef EA_ABXR
#undef EA_ABYR
#undef EA_LNG
#undef EA_LNX
#undef EA_IZP
#undef EA_IZX
#undef EA_IZY
#undef EA_IZYR
#undef EA_DPL
#undef EA_DLY
#undef EA_SRY
#undef W_16
#undef W_8
#undef RDW_16
#undef RDW_8
#undef RDWB0_16
#undef RDWB0_8
#undef WRW_16
#undef WRW_8
#undef WRWB0_16
#undef WRWB0_8
#undef IMM_16
#undef IMM_8
#undef ALU_W
#undef ALU
#undef ALU_R
#undef ALU_MODES
#undef ST_FULL
#undef ST_ONE
#undef HI_WRW
#undef HI_WRWB0
#undef STA_W
#undef RD_IMM
#undef RD_ONE
#undef LDXY_W
#undef RMW_R
#undef RMW_OP
#undef TSB_ONE
#undef RMW_W
#undef ACC
#undef LOWA_16
#undef LOWA_8
#undef PUTA_16
#undef PUTA_8
#undef A_W
#undef POPW_16
#undef POPW_8
#undef PUSHW_16
#undef PUSHW_8
#undef X_W
#undef BRANCH
#undef NEWBANK
#undef RDTABLE
#undef BLOCKMOVE
}

#endif
