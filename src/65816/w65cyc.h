// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * w65cyc.h - cycle exact interpreter for the 65816 in emulation mode at 1MHz.
 *
 * The full core (w65816.h) is exact but too slow at an instruction boundary: between a read's result and the next
 * bus op it decodes through tables, a generic addressing switch and out of line helpers, and the C64 lost the
 * cycle whenever that overran PHI1 (~200 Pico clocks). This runs the documented 6502 opcodes in emulation mode
 * as one switch case each, with the registers in locals, and issues EXACTLY the full core's bus cycles: the same
 * reads, writes and internal cycles at the same addresses in the same order, and the same interrupt polls
 * (test_w65cyc.c compares the two cycle by cycle). So it is still a 65816, not a 6510: the 65816's dummy cycles
 * (its read-modify-write in emulation mode writes the old value back, as the NMOS one does).
 *
 * IRQ and NMI entry and BRK are here too (as w65_exec() + w65i_interrupt()). BRK was left to the full core, but the
 * way there and back is too slow for the bus (src/tests/C64/timing/brkdma.s). Anything else stops the batch before its
 * opcode is fetched (decided by peeking at the opcode), and the caller runs that one instruction on the full
 * core: COP, native mode, D/DBR/PBR not 0, 65C02/65816 opcodes, WAI/STP.
 *
 * Include after w65816.h. The host provides (bank 0):
 *   uint32_t C_RD(uint16_t a)      a read cycle (returns the data; | C_RD_NMI_ACK: a $DD0D read that acknowledged)
 *   void    C_WR(uint16_t a, v)    a write cycle
 *   void    C_IO(uint16_t a)       an internal cycle (as the full core's internalCycle())
 *   bool    C_IRQ(), C_NMI()       the line levels a poll sees (as the full core's isIRQ() / isNMI())
 *   int     C_PEEK(uint16_t a)     the byte at a without a bus cycle, or -1 if it can't be known (I/O)
 *   bool    C_STOP(uint16_t pc)    true to end the batch before the instruction at pc: the full core then runs it
 *                                  (its boundary hook does the host's work)
 *   void    C_INSN(uint16_t pc)    at each instruction start (profiling; may be empty)
 *   void    C_INTR(bool nmi)       an interrupt is taken (statistics; may be empty)
 */
#ifndef W65CYC_H
#define W65CYC_H

static const uint8_t w65c_handled[256] = {
/*         0 1 2 3 4 5 6 7 8 9 A B C D E F */
/* 0 */    1,1,0,0,0,1,1,0,1,1,1,0,0,1,1,0,
/* 1 */    1,1,0,0,0,1,1,0,1,1,0,0,0,1,1,0,
/* 2 */    1,1,0,0,1,1,1,0,1,1,1,0,1,1,1,0,
/* 3 */    1,1,0,0,0,1,1,0,1,1,0,0,0,1,1,0,
/* 4 */    1,1,0,0,0,1,1,0,1,1,1,0,1,1,1,0,
/* 5 */    1,1,0,0,0,1,1,0,1,1,0,0,0,1,1,0,
/* 6 */    1,1,0,0,0,1,1,0,1,1,1,0,1,1,1,0,
/* 7 */    1,1,0,0,0,1,1,0,1,1,0,0,0,1,1,0,
/* 8 */    0,1,0,0,1,1,1,0,1,0,1,0,1,1,1,0,
/* 9 */    1,1,0,0,1,1,1,0,1,1,1,0,0,1,0,0,
/* A */    1,1,1,0,1,1,1,0,1,1,1,0,1,1,1,0,
/* B */    1,1,0,0,1,1,1,0,1,1,1,0,1,1,1,0,
/* C */    1,1,0,0,1,1,1,0,1,1,1,0,1,1,1,0,
/* D */    1,1,0,0,0,1,1,0,1,1,0,0,0,1,1,0,
/* E */    1,1,0,0,1,1,1,0,1,1,1,0,1,1,1,0,
/* F */    1,1,0,0,0,1,1,0,1,1,0,0,0,1,1,0,
};

// Run up to maxInsns instructions. Returns true if it stopped at the limit, false if the next instruction is for
// the full core (or the state isn't one it handles, or C_STOP()).
static bool __attribute__((noinline)) __not_in_flash_func(w65c_run)(w65_t *c, uint32_t maxInsns)
{
    if (!c->e || c->d || c->dbr || c->pbr || c->reset_pending || c->stopped || c->wai) return false;

    enum { F_C = 0x01, F_Z = 0x02, F_I = 0x04, F_D = 0x08, F_V = 0x40, F_N = 0x80 };
    uint16_t pc = c->pc, ea;
    uint8_t  A = (uint8_t)c->a, X = (uint8_t)c->x, Y = (uint8_t)c->y, S = (uint8_t)c->s, v;
    uint8_t  P = c->p | 0x30;                  // C I D V (+ M/X); N and Z are kept in nz (as w65fast.h)
    uint32_t nz;
    bool     poll = c->poll, nmiLine = c->nmi_line, nmiEdge = c->nmi_edge;
    bool     needCore = false;
    int      op;
    uint16_t vec;                              // an interrupt's or BRK's vector,
    uint32_t pushB;                            // and the mask for the P it pushes (its B)

#define ARG()       RD(pc++)
#define RD(a)       C_RD((uint16_t)(a))
// A read that can be CIA 2's $DD0D (LDA, LDX, LDY, BIT absolute): it lets _NMI go, and a LOW at the next poll is a new edge.
#define RD_ACK(v, a) { const uint32_t r_ = C_RD((uint16_t)(a)); if (__builtin_expect(r_ & C_RD_NMI_ACK, 0)) nmiLine = false; v = (uint8_t)r_; }
#define WR(a, b)    C_WR((uint16_t)(a), (b))
#define IO(a)       C_IO((uint16_t)(a))
// As w65i_poll(): the last poll of an instruction decides if the next fetch becomes an interrupt.
#define POLL()      { const bool irq_ = C_IRQ(); const bool n_ = C_NMI(); if (n_ && !nmiLine) nmiEdge = true; \
                      nmiLine = n_; poll = nmiEdge || (irq_ && !(P & F_I)); }
// Indexed: the dummy cycle at the unfixed address, always for writes / RMW, on a page cross for reads.
#define CROSS_IO_R(s, h) { if ((s) > 0xFF) IO(((h) << 8) | ((s) & 0xFF)); }
#define CROSS_IO_W(s, h) IO(((h) << 8) | ((s) & 0xFF))
#define CROSS_IO_M(s, h) IO(((h) << 8) | ((s) & 0xFF))
#define NZ(r)       (nz = (uint8_t)(r))
#define PACK_P()    ((uint8_t)((P & ~(F_N | F_Z)) | ((nz & 0x180) ? F_N : 0) | ((nz & 0xFF) ? 0 : F_Z)))
#define UNPACK_P(b) { const uint8_t b_ = (b); P = b_ | 0x30; nz = ((b_ & F_N) ? 0x100u : 0) | ((b_ & F_Z) ? 0 : 1); }
#define OP_LDA(m)   NZ(A = (m))
#define OP_LDX(m)   NZ(X = (m))
#define OP_LDY(m)   NZ(Y = (m))
#define OP_ORA(m)   NZ(A |= (m))
#define OP_AND(m)   NZ(A &= (m))
#define OP_EOR(m)   NZ(A ^= (m))
// Decimal mode: the full core's own BCD arithmetic (same bus cycles, the core has no extra one).
#define BCD(fn, m)  { c->a = (uint16_t)((c->a & 0xFF00) | A); c->p = PACK_P(); fn(c, (m), false); \
                      A = (uint8_t)c->a; UNPACK_P(c->p); }
#define OP_ADC(m)   { if (P & F_D) BCD(w65i_do_adc, m) else { const uint32_t r = (uint32_t)A + (m) + (P & F_C); \
                      P = (uint8_t)((P & ~(F_C | F_V)) | (r > 0xFF ? F_C : 0) | ((~(A ^ (m)) & (A ^ r) & 0x80) ? F_V : 0)); \
                      NZ(A = (uint8_t)r); } }
#define OP_SBC(m)   { if (P & F_D) BCD(w65i_do_sbc, m) else { const uint8_t n_ = (uint8_t)~(m); const uint32_t r = (uint32_t)A + n_ + (P & F_C); \
                      P = (uint8_t)((P & ~(F_C | F_V)) | (r > 0xFF ? F_C : 0) | ((~(A ^ n_) & (A ^ r) & 0x80) ? F_V : 0)); \
                      NZ(A = (uint8_t)r); } }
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
#define PUSH(b)     { WR(0x100 | S, (b)); S--; }
#define PULL()      (S++, RD(0x100 | S))
#define IMP(stmt)   { POLL(); IO(pc); stmt; } break
#define BRANCH(cond) { POLL(); const int8_t d_ = (int8_t)ARG(); if (cond) { const uint16_t t_ = (uint16_t)(pc + d_); \
                      POLL(); IO(pc); if ((t_ ^ pc) & 0xFF00) { POLL(); IO((pc & 0xFF00) | (t_ & 0xFF)); } pc = t_; } } break

    UNPACK_P(c->p);
    while (maxInsns--) {
        if (C_STOP(pc)) { needCore = true; break; }  // the full core's boundary hook has work
        if (__builtin_expect(poll, 0)) {
            // IRQ / NMI entry. An NMI edge since the poll takes priority (w65_exec() samples again).
            C_INSN(pc);
            { const bool irq_ = C_IRQ(); (void)irq_; const bool n_ = C_NMI(); if (n_ && !nmiLine) nmiEdge = true; nmiLine = n_; }
            vec = nmiEdge ? 0xFFFA : 0xFFFE;
            C_INTR(nmiEdge);
            nmiEdge = false;
            poll = false;
            (void)RD(pc);                                   // the discarded opcode fetch
            IO(pc);
            pushB = 0xEF;                                   // B clear: not a BRK
        intSeq:                                             // (BRK's too)
            PUSH((uint8_t)(pc >> 8));
            PUSH((uint8_t)pc);
            PUSH((uint8_t)(PACK_P() & pushB));
            P = (uint8_t)((P | F_I) & ~F_D);
            goto jumpVec;                                   // as JMP (vec) ends
        }
        op = C_PEEK(pc);
        if (op < 0 || !w65c_handled[op]) { needCore = true; break; }       // before its bus cycle
        C_INSN(pc);
        (void)ARG();                                                        // the opcode fetch
        switch (op) {
    case 0x01: { { const uint8_t o_ = ARG(); IO(pc); const uint8_t z_ = (uint8_t)(o_ + X); const uint16_t l_ = RD(z_); const uint16_t h_ = RD((uint8_t)(z_ + 1)); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_ORA(v); } break;  // ORA IZX
    case 0x05: { ea = ARG(); POLL(); v = RD(ea); OP_ORA(v); } break;  // ORA ZP
    case 0x06: { ea = ARG(); v = RD(ea); WR(ea, v); OP_ASL(v); POLL(); WR(ea, v); } break;  // ASL ZP
    case 0x09: { POLL(); v = ARG(); OP_ORA(v); } break;  // ORA IMM
    case 0x0D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_ORA(v); } break;  // ORA ABS
    case 0x0E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } v = RD(ea); WR(ea, v); OP_ASL(v); POLL(); WR(ea, v); } break;  // ASL ABS
    case 0x11: { { const uint8_t o_ = ARG(); const uint16_t l_ = RD(o_); const uint16_t h_ = RD((uint8_t)(o_ + 1)); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_ORA(v); } break;  // ORA IZY
    case 0x15: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); v = RD(ea); OP_ORA(v); } break;  // ORA ZPX
    case 0x16: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } v = RD(ea); WR(ea, v); OP_ASL(v); POLL(); WR(ea, v); } break;  // ASL ZPX
    case 0x19: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_ORA(v); } break;  // ORA ABY
    case 0x1D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); v = RD(ea); OP_ORA(v); } break;  // ORA ABX
    case 0x1E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_M(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } v = RD(ea); WR(ea, v); OP_ASL(v); POLL(); WR(ea, v); } break;  // ASL ABX
    case 0x21: { { const uint8_t o_ = ARG(); IO(pc); const uint8_t z_ = (uint8_t)(o_ + X); const uint16_t l_ = RD(z_); const uint16_t h_ = RD((uint8_t)(z_ + 1)); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_AND(v); } break;  // AND IZX
    case 0x24: { ea = ARG(); POLL(); v = RD(ea); OP_BIT(v); } break;  // BIT ZP
    case 0x25: { ea = ARG(); POLL(); v = RD(ea); OP_AND(v); } break;  // AND ZP
    case 0x26: { ea = ARG(); v = RD(ea); WR(ea, v); OP_ROL(v); POLL(); WR(ea, v); } break;  // ROL ZP
    case 0x29: { POLL(); v = ARG(); OP_AND(v); } break;  // AND IMM
    case 0x2C: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); RD_ACK(v, ea); OP_BIT(v); } break;  // BIT ABS
    case 0x2D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_AND(v); } break;  // AND ABS
    case 0x2E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } v = RD(ea); WR(ea, v); OP_ROL(v); POLL(); WR(ea, v); } break;  // ROL ABS
    case 0x31: { { const uint8_t o_ = ARG(); const uint16_t l_ = RD(o_); const uint16_t h_ = RD((uint8_t)(o_ + 1)); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_AND(v); } break;  // AND IZY
    case 0x35: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); v = RD(ea); OP_AND(v); } break;  // AND ZPX
    case 0x36: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } v = RD(ea); WR(ea, v); OP_ROL(v); POLL(); WR(ea, v); } break;  // ROL ZPX
    case 0x39: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_AND(v); } break;  // AND ABY
    case 0x3D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); v = RD(ea); OP_AND(v); } break;  // AND ABX
    case 0x3E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_M(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } v = RD(ea); WR(ea, v); OP_ROL(v); POLL(); WR(ea, v); } break;  // ROL ABX
    case 0x41: { { const uint8_t o_ = ARG(); IO(pc); const uint8_t z_ = (uint8_t)(o_ + X); const uint16_t l_ = RD(z_); const uint16_t h_ = RD((uint8_t)(z_ + 1)); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_EOR(v); } break;  // EOR IZX
    case 0x45: { ea = ARG(); POLL(); v = RD(ea); OP_EOR(v); } break;  // EOR ZP
    case 0x46: { ea = ARG(); v = RD(ea); WR(ea, v); OP_LSR(v); POLL(); WR(ea, v); } break;  // LSR ZP
    case 0x49: { POLL(); v = ARG(); OP_EOR(v); } break;  // EOR IMM
    case 0x4D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_EOR(v); } break;  // EOR ABS
    case 0x4E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } v = RD(ea); WR(ea, v); OP_LSR(v); POLL(); WR(ea, v); } break;  // LSR ABS
    case 0x51: { { const uint8_t o_ = ARG(); const uint16_t l_ = RD(o_); const uint16_t h_ = RD((uint8_t)(o_ + 1)); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_EOR(v); } break;  // EOR IZY
    case 0x55: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); v = RD(ea); OP_EOR(v); } break;  // EOR ZPX
    case 0x56: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } v = RD(ea); WR(ea, v); OP_LSR(v); POLL(); WR(ea, v); } break;  // LSR ZPX
    case 0x59: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_EOR(v); } break;  // EOR ABY
    case 0x5D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); v = RD(ea); OP_EOR(v); } break;  // EOR ABX
    case 0x5E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_M(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } v = RD(ea); WR(ea, v); OP_LSR(v); POLL(); WR(ea, v); } break;  // LSR ABX
    case 0x61: { { const uint8_t o_ = ARG(); IO(pc); const uint8_t z_ = (uint8_t)(o_ + X); const uint16_t l_ = RD(z_); const uint16_t h_ = RD((uint8_t)(z_ + 1)); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_ADC(v); } break;  // ADC IZX
    case 0x65: { ea = ARG(); POLL(); v = RD(ea); OP_ADC(v); } break;  // ADC ZP
    case 0x66: { ea = ARG(); v = RD(ea); WR(ea, v); OP_ROR(v); POLL(); WR(ea, v); } break;  // ROR ZP
    case 0x69: { POLL(); v = ARG(); OP_ADC(v); } break;  // ADC IMM
    case 0x6D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_ADC(v); } break;  // ADC ABS
    case 0x6E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } v = RD(ea); WR(ea, v); OP_ROR(v); POLL(); WR(ea, v); } break;  // ROR ABS
    case 0x71: { { const uint8_t o_ = ARG(); const uint16_t l_ = RD(o_); const uint16_t h_ = RD((uint8_t)(o_ + 1)); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_ADC(v); } break;  // ADC IZY
    case 0x75: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); v = RD(ea); OP_ADC(v); } break;  // ADC ZPX
    case 0x76: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } v = RD(ea); WR(ea, v); OP_ROR(v); POLL(); WR(ea, v); } break;  // ROR ZPX
    case 0x79: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_ADC(v); } break;  // ADC ABY
    case 0x7D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); v = RD(ea); OP_ADC(v); } break;  // ADC ABX
    case 0x7E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_M(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } v = RD(ea); WR(ea, v); OP_ROR(v); POLL(); WR(ea, v); } break;  // ROR ABX
    case 0x81: { { const uint8_t o_ = ARG(); IO(pc); const uint8_t z_ = (uint8_t)(o_ + X); const uint16_t l_ = RD(z_); const uint16_t h_ = RD((uint8_t)(z_ + 1)); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); WR(ea, A); } break;  // STA IZX
    case 0x84: { ea = ARG(); POLL(); WR(ea, Y); } break;  // STY ZP
    case 0x85: { ea = ARG(); POLL(); WR(ea, A); } break;  // STA ZP
    case 0x86: { ea = ARG(); POLL(); WR(ea, X); } break;  // STX ZP
    case 0x8C: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); WR(ea, Y); } break;  // STY ABS
    case 0x8D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); WR(ea, A); } break;  // STA ABS
    case 0x8E: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); WR(ea, X); } break;  // STX ABS
    case 0x91: { { const uint8_t o_ = ARG(); const uint16_t l_ = RD(o_); const uint16_t h_ = RD((uint8_t)(o_ + 1)); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_W(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); WR(ea, A); } break;  // STA IZY
    case 0x94: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); WR(ea, Y); } break;  // STY ZPX
    case 0x95: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); WR(ea, A); } break;  // STA ZPX
    case 0x96: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + Y); } POLL(); WR(ea, X); } break;  // STX ZPY
    case 0x99: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_W(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); WR(ea, A); } break;  // STA ABY
    case 0x9D: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_W(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); WR(ea, A); } break;  // STA ABX
    case 0xA0: { POLL(); v = ARG(); OP_LDY(v); } break;  // LDY IMM
    case 0xA1: { { const uint8_t o_ = ARG(); IO(pc); const uint8_t z_ = (uint8_t)(o_ + X); const uint16_t l_ = RD(z_); const uint16_t h_ = RD((uint8_t)(z_ + 1)); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_LDA(v); } break;  // LDA IZX
    case 0xA2: { POLL(); v = ARG(); OP_LDX(v); } break;  // LDX IMM
    case 0xA4: { ea = ARG(); POLL(); v = RD(ea); OP_LDY(v); } break;  // LDY ZP
    case 0xA5: { ea = ARG(); POLL(); v = RD(ea); OP_LDA(v); } break;  // LDA ZP
    case 0xA6: { ea = ARG(); POLL(); v = RD(ea); OP_LDX(v); } break;  // LDX ZP
    case 0xA9: { POLL(); v = ARG(); OP_LDA(v); } break;  // LDA IMM
    case 0xAC: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); RD_ACK(v, ea); OP_LDY(v); } break;  // LDY ABS
    case 0xAD: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); RD_ACK(v, ea); OP_LDA(v); } break;  // LDA ABS
    case 0xAE: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); RD_ACK(v, ea); OP_LDX(v); } break;  // LDX ABS
    case 0xB1: { { const uint8_t o_ = ARG(); const uint16_t l_ = RD(o_); const uint16_t h_ = RD((uint8_t)(o_ + 1)); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_LDA(v); } break;  // LDA IZY
    case 0xB4: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); v = RD(ea); OP_LDY(v); } break;  // LDY ZPX
    case 0xB5: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); v = RD(ea); OP_LDA(v); } break;  // LDA ZPX
    case 0xB6: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + Y); } POLL(); v = RD(ea); OP_LDX(v); } break;  // LDX ZPY
    case 0xB9: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_LDA(v); } break;  // LDA ABY
    case 0xBC: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); v = RD(ea); OP_LDY(v); } break;  // LDY ABX
    case 0xBD: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); v = RD(ea); OP_LDA(v); } break;  // LDA ABX
    case 0xBE: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_LDX(v); } break;  // LDX ABY
    case 0xC0: { POLL(); v = ARG(); OP_CPY(v); } break;  // CPY IMM
    case 0xC1: { { const uint8_t o_ = ARG(); IO(pc); const uint8_t z_ = (uint8_t)(o_ + X); const uint16_t l_ = RD(z_); const uint16_t h_ = RD((uint8_t)(z_ + 1)); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_CMP(v); } break;  // CMP IZX
    case 0xC4: { ea = ARG(); POLL(); v = RD(ea); OP_CPY(v); } break;  // CPY ZP
    case 0xC5: { ea = ARG(); POLL(); v = RD(ea); OP_CMP(v); } break;  // CMP ZP
    case 0xC6: { ea = ARG(); v = RD(ea); WR(ea, v); OP_DEC(v); POLL(); WR(ea, v); } break;  // DEC ZP
    case 0xC9: { POLL(); v = ARG(); OP_CMP(v); } break;  // CMP IMM
    case 0xCC: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_CPY(v); } break;  // CPY ABS
    case 0xCD: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_CMP(v); } break;  // CMP ABS
    case 0xCE: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } v = RD(ea); WR(ea, v); OP_DEC(v); POLL(); WR(ea, v); } break;  // DEC ABS
    case 0xD1: { { const uint8_t o_ = ARG(); const uint16_t l_ = RD(o_); const uint16_t h_ = RD((uint8_t)(o_ + 1)); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_CMP(v); } break;  // CMP IZY
    case 0xD5: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); v = RD(ea); OP_CMP(v); } break;  // CMP ZPX
    case 0xD6: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } v = RD(ea); WR(ea, v); OP_DEC(v); POLL(); WR(ea, v); } break;  // DEC ZPX
    case 0xD9: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_CMP(v); } break;  // CMP ABY
    case 0xDD: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); v = RD(ea); OP_CMP(v); } break;  // CMP ABX
    case 0xDE: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_M(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } v = RD(ea); WR(ea, v); OP_DEC(v); POLL(); WR(ea, v); } break;  // DEC ABX
    case 0xE0: { POLL(); v = ARG(); OP_CPX(v); } break;  // CPX IMM
    case 0xE1: { { const uint8_t o_ = ARG(); IO(pc); const uint8_t z_ = (uint8_t)(o_ + X); const uint16_t l_ = RD(z_); const uint16_t h_ = RD((uint8_t)(z_ + 1)); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_SBC(v); } break;  // SBC IZX
    case 0xE4: { ea = ARG(); POLL(); v = RD(ea); OP_CPX(v); } break;  // CPX ZP
    case 0xE5: { ea = ARG(); POLL(); v = RD(ea); OP_SBC(v); } break;  // SBC ZP
    case 0xE6: { ea = ARG(); v = RD(ea); WR(ea, v); OP_INC(v); POLL(); WR(ea, v); } break;  // INC ZP
    case 0xE9: { POLL(); v = ARG(); OP_SBC(v); } break;  // SBC IMM
    case 0xEC: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_CPX(v); } break;  // CPX ABS
    case 0xED: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } POLL(); v = RD(ea); OP_SBC(v); } break;  // SBC ABS
    case 0xEE: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); ea = (uint16_t)(l_ | (h_ << 8)); } v = RD(ea); WR(ea, v); OP_INC(v); POLL(); WR(ea, v); } break;  // INC ABS
    case 0xF1: { { const uint8_t o_ = ARG(); const uint16_t l_ = RD(o_); const uint16_t h_ = RD((uint8_t)(o_ + 1)); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_SBC(v); } break;  // SBC IZY
    case 0xF5: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } POLL(); v = RD(ea); OP_SBC(v); } break;  // SBC ZPX
    case 0xF6: { { const uint8_t o_ = ARG(); IO(pc); ea = (uint8_t)(o_ + X); } v = RD(ea); WR(ea, v); OP_INC(v); POLL(); WR(ea, v); } break;  // INC ZPX
    case 0xF9: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + Y); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + Y); } POLL(); v = RD(ea); OP_SBC(v); } break;  // SBC ABY
    case 0xFD: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_R(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } POLL(); v = RD(ea); OP_SBC(v); } break;  // SBC ABX
    case 0xFE: { { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); const uint16_t s_ = (uint16_t)(l_ + X); CROSS_IO_M(s_, h_); ea = (uint16_t)((l_ | (h_ << 8)) + X); } v = RD(ea); WR(ea, v); OP_INC(v); POLL(); WR(ea, v); } break;  // INC ABX

    // ---- branches
    case 0x10: BRANCH(!(nz & 0x180));
    case 0x30: BRANCH(nz & 0x180);
    case 0x50: BRANCH(!(P & F_V));
    case 0x70: BRANCH(P & F_V);
    case 0x90: BRANCH(!(P & F_C));
    case 0xB0: BRANCH(P & F_C);
    case 0xD0: BRANCH(nz & 0xFF);
    case 0xF0: BRANCH(!(nz & 0xFF));

    // ---- jumps, subroutines
    case 0x4C: { const uint16_t l_ = ARG(); POLL(); const uint16_t h_ = ARG(); pc = (uint16_t)(l_ | (h_ << 8)); } break;
    case 0x6C: { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); vec = (uint16_t)(l_ | (h_ << 8)); }
    jumpVec:   { const uint16_t a_ = RD(vec); POLL(); const uint16_t b_ = RD((uint16_t)(vec + 1));  // (interrupts and BRK too)
                 pc = (uint16_t)(a_ | (b_ << 8)); } break;
    case 0x20: { const uint16_t l_ = ARG(); const uint16_t h_ = ARG(); IO(pc); const uint16_t r_ = (uint16_t)(pc - 1);
                 PUSH((uint8_t)(r_ >> 8)); POLL(); PUSH((uint8_t)r_); pc = (uint16_t)(l_ | (h_ << 8)); } break;
    case 0x60: { IO(pc); IO(0x100 | S); const uint16_t l_ = PULL(); const uint16_t h_ = PULL(); POLL(); IO(0x100 | S);
                 pc = (uint16_t)((l_ | (h_ << 8)) + 1); } break;
    case 0x40: { IO(pc); IO(0x100 | S); UNPACK_P(PULL()); const uint16_t l_ = PULL(); POLL(); const uint16_t h_ = PULL();
                 pc = (uint16_t)(l_ | (h_ << 8)); } break;

    // ---- stack
    case 0x48: { IO(pc); POLL(); PUSH(A); } break;                                       // PHA
    case 0x08: { IO(pc); POLL(); PUSH(PACK_P()); } break;                                // PHP
    case 0x68: { IO(pc); IO(0x100 | S); POLL(); const uint8_t b_ = PULL(); NZ(A = b_); } break;  // PLA
    case 0x28: { IO(pc); IO(0x100 | S); POLL(); UNPACK_P(PULL()); } break;               // PLP

    // ---- implied
    case 0x18: IMP(P &= (uint8_t)~F_C);                                                  // CLC
    case 0x38: IMP(P |= F_C);                                                            // SEC
    case 0x58: IMP(P &= (uint8_t)~F_I);                                                  // CLI
    case 0x78: IMP(P |= F_I);                                                            // SEI
    case 0xB8: IMP(P &= (uint8_t)~F_V);                                                  // CLV
    case 0xD8: IMP(P &= (uint8_t)~F_D);                                                  // CLD
    case 0xF8: IMP(P |= F_D);                                                            // SED
    case 0xAA: IMP(NZ(X = A));                                                           // TAX
    case 0xA8: IMP(NZ(Y = A));                                                           // TAY
    case 0x8A: IMP(NZ(A = X));                                                           // TXA
    case 0x98: IMP(NZ(A = Y));                                                           // TYA
    case 0xBA: IMP(NZ(X = S));                                                           // TSX
    case 0x9A: IMP(S = X);                                                               // TXS
    case 0xE8: IMP(NZ(++X));                                                             // INX
    case 0xC8: IMP(NZ(++Y));                                                             // INY
    case 0xCA: IMP(NZ(--X));                                                             // DEX
    case 0x88: IMP(NZ(--Y));                                                             // DEY
    case 0x0A: IMP(OP_ASL(A));                                                           // ASL A
    case 0x4A: IMP(OP_LSR(A));                                                           // LSR A
    case 0x2A: IMP(OP_ROL(A));                                                           // ROL A
    case 0x6A: IMP(OP_ROR(A));                                                           // ROR A
    case 0xEA: IMP((void)0);                                                             // NOP

    case 0x00: (void)ARG(); vec = 0xFFFE; pushB = 0xFF; goto intSeq;                     // BRK (and its signature byte)

    default: __builtin_unreachable();  // not reached: w65c_handled[]
        break;
        }
    }

#ifdef __arm__
    // After the function, never run: with it the size is what it was before BRK was here (0x8FD8), so the code that
    // follows stays at its address (an edit or another compiler: check that w65i_rd() hasn't moved).
    __asm volatile(".subsection 1\n.space 0x64\n.previous");
#endif
    c->pc = pc;
    *(uint8_t*)&c->a = A;  // (the low byte)
    c->x = X;
    c->y = Y;
    c->s = (uint16_t)(0x100 | S);
    c->p = PACK_P();
    c->poll = poll;
    c->nmi_line = nmiLine;
    c->nmi_edge = nmiEdge;
    return !needCore;

#undef ARG
#undef RD
#undef WR
#undef IO
#undef POLL
#undef CROSS_IO_R
#undef CROSS_IO_W
#undef CROSS_IO_M
#undef NZ
#undef PACK_P
#undef UNPACK_P
#undef OP_LDA
#undef OP_LDX
#undef OP_LDY
#undef OP_ORA
#undef OP_AND
#undef OP_EOR
#undef BCD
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
#undef PUSH
#undef PULL
#undef IMP
#undef BRANCH
}

#endif
