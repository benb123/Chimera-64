// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * w65816.h - W65C816S core, run-to-completion with bus callouts.
 *
 * w65_exec() executes ONE complete instruction (or interrupt/reset sequence)
 * as straight-line code.  Every bus cycle of the real chip is issued, in the
 * real order, through callouts that YOU provide.  A callout is where the host
 * lets the rest of the machine (VIC-II, CIAs, PIO bus ...) advance by one
 * clock, so the CPU can sit blocked in the middle of an instruction for as long
 * as the bus requires (e.g. VIC-II BA low) without any state-machine return.
 *
 * Callouts (declare them BEFORE including this header; define them anywhere in
 * the same translation unit, e.g. as static inline functions after the include):
 *
 *   void readRequest(uint8_t bank, uint16_t address);
 *        A READ cycle starts.  The host must eventually call
 *        w65_readDataReceived(&cpu, data) - either before readRequest returns
 *        (synchronous host) or later from the bus loop / an ISR.  w65_exec()
 *        waits for it (spinning on W65_WAIT_DATA(), see below).
 *   W65_FETCH_RESPONSE   
 *        A macro to wait and call w65_readDataReceived(cpu, data) 
 *        on read data available.
 *   void writeData(uint8_t bank, uint16_t address, uint8_t data);
 *        A WRITE cycle.  Fire and forget, never stalled by BA/RDY.
 *   void internalCycle(uint8_t bank, uint16_t address);
 *        An internal (no VDA/VPA) cycle.  It still takes a clock and, like a
 *        read, is stalled by RDY.  Do whatever your idle tick does.
 *   bool isIRQ(void);   true = IRQ line asserted (level).
 *   bool isNMI(void);   true = NMI line asserted (level, the core detects the
 *                       falling edge).  With -DW65_NMI_IS_EDGE it instead means
 *                       "an NMI edge happened since you last asked" (latch it
 *                       in the host and clear it when read).
 *   bool isReset(void); true = RESET asserted.
 *
 * Interrupts are sampled once per instruction, at the cycle before the last
 * one, exactly like the older per-cycle core did (CLI/SEI/PLP delay included).
 * isIRQ()/isNMI() are therefore called about once per instruction, at the right
 * bus-cycle boundary.  A level-type NMI shorter than one instruction can be
 * missed; use W65_NMI_IS_EDGE if your host can latch edges.
 *
 * API
 *   w65_reset(&cpu)               zero the struct first; starts the 7 cycle reset
 *   bool w65_exec(&cpu)           one instruction; false once STP has executed
 *   void w65_run(&cpu)            while (w65_exec()) {}
 *   w65_readDataReceived(&cpu,d)  answer the outstanding readRequest()
 *
 * Optional tuning macros (define before including):
 *   W65_SYNC_READS      data is always delivered before readRequest() returns:
 *                       no wait loop, no volatile.
 *   W65_NO_CYCLE_COUNT  do not maintain cpu->cycles.
 *   W65_INLINE          attribute for the bus primitives (default: static inline)
 */
#ifndef W65816_H
#define W65816_H

#include <stdint.h>
#include <stdbool.h>

/* P register bits */
#define W65_P_C 0x01
#define W65_P_Z 0x02
#define W65_P_I 0x04
#define W65_P_D 0x08
#define W65_P_X 0x10 /* index width (native) / B flag (emulation)  */
#define W65_P_M 0x20 /* accumulator width (native)                  */
#define W65_P_V 0x40
#define W65_P_N 0x80

#ifndef W65_STALL_WAIT
#define W65_STALL_WAIT() //do {} while (0)
#endif

#ifndef W65_WAIT_DATA
#define W65_WAIT_DATA() //do {} while (0)
#endif

#ifndef W65_INLINE
#define W65_INLINE static inline
#endif

#ifndef W65_VOL
#define W65_VOL volatile
#endif

typedef struct w65 {
    /* programmer visible */
    uint16_t a, x, y, s, d, pc;
    uint8_t  dbr, pbr, p;
    bool     e;

    /* interrupt state */
    bool     poll;          /* "take an interrupt at the next fetch" (sampled before the last cycle) */
    bool     nmi_line;      /* last NMI level seen                                                   */
    bool     nmi_edge;      /* latched NMI                                                           */
    bool     reset_pending;
    bool     wai;           /* idling in WAI (a host may fast-forward)                               */
    bool     stopped;       /* STP executed                                                          */

    W65_VOL uint8_t din;

#ifndef W65_NO_CYCLE_COUNT
    uint64_t cycles;        /* bus cycles issued */
#endif
} w65_t;

/* Answer the outstanding readRequest(). */
static inline void w65_readDataReceived(w65_t *cpu, uint8_t data) {
    cpu->din = data;
}

/* ===================== implementation (internal, w65i_ prefix) ===================== */

#define P_C W65_P_C
#define P_Z W65_P_Z
#define P_I W65_P_I
#define P_D W65_P_D
#define P_X W65_P_X
#define P_M W65_P_M
#define P_V W65_P_V
#define P_N W65_P_N

/* ------------------------------------------------------------------ ops */
enum {
    /* read class */
    W65I_O_ORA, W65I_O_AND, W65I_O_EOR, W65I_O_ADC, W65I_O_LDA, W65I_O_CMP, W65I_O_SBC, W65I_O_BIT,
    W65I_O_LDX, W65I_O_LDY, W65I_O_CPX, W65I_O_CPY,
    /* write class */
    W65I_O_STA, W65I_O_STX, W65I_O_STY, W65I_O_STZ,
    /* read-modify-write class */
    W65I_O_ASL, W65I_O_LSR, W65I_O_ROL, W65I_O_ROR, W65I_O_INC, W65I_O_DEC, W65I_O_TSB, W65I_O_TRB,
    /* implied */
    W65I_O_NONE, W65I_O_NOP, W65I_O_TAX, W65I_O_TAY, W65I_O_TXA, W65I_O_TYA, W65I_O_TSX, W65I_O_TXS, W65I_O_TXY, W65I_O_TYX,
    W65I_O_TCD, W65I_O_TCS, W65I_O_TDC, W65I_O_TSC, W65I_O_INX, W65I_O_INY, W65I_O_DEX, W65I_O_DEY,
    W65I_O_ASLA, W65I_O_LSRA, W65I_O_ROLA, W65I_O_RORA, W65I_O_INCA, W65I_O_DECA,
    W65I_O_CLC, W65I_O_SEC, W65I_O_CLI, W65I_O_SEI, W65I_O_CLV, W65I_O_CLD, W65I_O_SED, W65I_O_XCE, W65I_O_XBA,
    W65I_O_REP, W65I_O_SEP,
    /* branch conditions */
    W65I_B_PL, W65I_B_MI, W65I_B_VC, W65I_B_VS, W65I_B_CC, W65I_B_CS, W65I_B_NE, W65I_B_EQ, W65I_B_AL,
    /* stack ops */
    W65I_K_PHA, W65I_K_PHX, W65I_K_PHY, W65I_K_PHP, W65I_K_PHB, W65I_K_PHD, W65I_K_PHK,
    W65I_K_PLA, W65I_K_PLX, W65I_K_PLY, W65I_K_PLP, W65I_K_PLB, W65I_K_PLD
};

/* interrupt kinds (also used as op of the BRK/COP table entries) */
enum { W65I_I_NONE = 0, W65I_I_IRQ, W65I_I_NMI, W65I_I_BRK, W65I_I_COP, W65I_I_RST };

/* ---------------------------------------------------------------- modes */
enum {
    W65I_MD_FETCH = 0, W65I_MD_DATA, W65I_MD_INT,
    /* data addressing modes (contiguous, see w65i_decode()) */
    W65I_MD_IMM, W65I_MD_ABS, W65I_MD_ABX, W65I_MD_ABY, W65I_MD_ALG, W65I_MD_ALX, W65I_MD_DP, W65I_MD_DPX, W65I_MD_DPY,
    W65I_MD_IND, W65I_MD_INX, W65I_MD_INY, W65I_MD_INL, W65I_MD_ILY, W65I_MD_SR, W65I_MD_SRY,
    /* everything else */
    W65I_MD_IMP, W65I_MD_IMP3, W65I_MD_BRA, W65I_MD_BRL, W65I_MD_JMP, W65I_MD_JMPI, W65I_MD_JMPX, W65I_MD_JML,
    W65I_MD_JMLI, W65I_MD_JSR, W65I_MD_JSRX, W65I_MD_JSL, W65I_MD_RTS, W65I_MD_RTL, W65I_MD_RTI, W65I_MD_BRK,
    W65I_MD_PUSH, W65I_MD_PULL, W65I_MD_PEA, W65I_MD_PEI, W65I_MD_PER, W65I_MD_MVN, W65I_MD_MVP, W65I_MD_REP,
    W65I_MD_WDM, W65I_MD_WAI, W65I_MD_STP
};

enum { W65I_CLS_R, W65I_CLS_W, W65I_CLS_M };

/* data phase sub-states */
enum { W65I_DT_START, W65I_DT_RLO, W65I_DT_RLO2, W65I_DT_RHI2, W65I_DT_EXEC, W65I_DT_MOD, W65I_DT_WHI, W65I_DT_WLO,
       W65I_DT_SLO, W65I_DT_SHI };

#define ST(m, t) (((m) << 4) | (t))   /* t must stay < 16 */

typedef struct { uint8_t op, md; } w65i_ins_t;

static const w65i_ins_t w65i_tbl[256] = {
/*00*/ {W65I_I_BRK,W65I_MD_BRK},{W65I_O_ORA,W65I_MD_INX},{W65I_I_COP,W65I_MD_BRK},{W65I_O_ORA,W65I_MD_SR},{W65I_O_TSB,W65I_MD_DP},{W65I_O_ORA,W65I_MD_DP},{W65I_O_ASL,W65I_MD_DP},{W65I_O_ORA,W65I_MD_INL},
       {W65I_K_PHP,W65I_MD_PUSH},{W65I_O_ORA,W65I_MD_IMM},{W65I_O_ASLA,W65I_MD_IMP},{W65I_K_PHD,W65I_MD_PUSH},{W65I_O_TSB,W65I_MD_ABS},{W65I_O_ORA,W65I_MD_ABS},{W65I_O_ASL,W65I_MD_ABS},{W65I_O_ORA,W65I_MD_ALG},
/*10*/ {W65I_B_PL,W65I_MD_BRA},{W65I_O_ORA,W65I_MD_INY},{W65I_O_ORA,W65I_MD_IND},{W65I_O_ORA,W65I_MD_SRY},{W65I_O_TRB,W65I_MD_DP},{W65I_O_ORA,W65I_MD_DPX},{W65I_O_ASL,W65I_MD_DPX},{W65I_O_ORA,W65I_MD_ILY},
       {W65I_O_CLC,W65I_MD_IMP},{W65I_O_ORA,W65I_MD_ABY},{W65I_O_INCA,W65I_MD_IMP},{W65I_O_TCS,W65I_MD_IMP},{W65I_O_TRB,W65I_MD_ABS},{W65I_O_ORA,W65I_MD_ABX},{W65I_O_ASL,W65I_MD_ABX},{W65I_O_ORA,W65I_MD_ALX},
/*20*/ {W65I_O_NONE,W65I_MD_JSR},{W65I_O_AND,W65I_MD_INX},{W65I_O_NONE,W65I_MD_JSL},{W65I_O_AND,W65I_MD_SR},{W65I_O_BIT,W65I_MD_DP},{W65I_O_AND,W65I_MD_DP},{W65I_O_ROL,W65I_MD_DP},{W65I_O_AND,W65I_MD_INL},
       {W65I_K_PLP,W65I_MD_PULL},{W65I_O_AND,W65I_MD_IMM},{W65I_O_ROLA,W65I_MD_IMP},{W65I_K_PLD,W65I_MD_PULL},{W65I_O_BIT,W65I_MD_ABS},{W65I_O_AND,W65I_MD_ABS},{W65I_O_ROL,W65I_MD_ABS},{W65I_O_AND,W65I_MD_ALG},
/*30*/ {W65I_B_MI,W65I_MD_BRA},{W65I_O_AND,W65I_MD_INY},{W65I_O_AND,W65I_MD_IND},{W65I_O_AND,W65I_MD_SRY},{W65I_O_BIT,W65I_MD_DPX},{W65I_O_AND,W65I_MD_DPX},{W65I_O_ROL,W65I_MD_DPX},{W65I_O_AND,W65I_MD_ILY},
       {W65I_O_SEC,W65I_MD_IMP},{W65I_O_AND,W65I_MD_ABY},{W65I_O_DECA,W65I_MD_IMP},{W65I_O_TSC,W65I_MD_IMP},{W65I_O_BIT,W65I_MD_ABX},{W65I_O_AND,W65I_MD_ABX},{W65I_O_ROL,W65I_MD_ABX},{W65I_O_AND,W65I_MD_ALX},
/*40*/ {W65I_O_NONE,W65I_MD_RTI},{W65I_O_EOR,W65I_MD_INX},{W65I_O_NONE,W65I_MD_WDM},{W65I_O_EOR,W65I_MD_SR},{W65I_O_NONE,W65I_MD_MVP},{W65I_O_EOR,W65I_MD_DP},{W65I_O_LSR,W65I_MD_DP},{W65I_O_EOR,W65I_MD_INL},
       {W65I_K_PHA,W65I_MD_PUSH},{W65I_O_EOR,W65I_MD_IMM},{W65I_O_LSRA,W65I_MD_IMP},{W65I_K_PHK,W65I_MD_PUSH},{W65I_O_NONE,W65I_MD_JMP},{W65I_O_EOR,W65I_MD_ABS},{W65I_O_LSR,W65I_MD_ABS},{W65I_O_EOR,W65I_MD_ALG},
/*50*/ {W65I_B_VC,W65I_MD_BRA},{W65I_O_EOR,W65I_MD_INY},{W65I_O_EOR,W65I_MD_IND},{W65I_O_EOR,W65I_MD_SRY},{W65I_O_NONE,W65I_MD_MVN},{W65I_O_EOR,W65I_MD_DPX},{W65I_O_LSR,W65I_MD_DPX},{W65I_O_EOR,W65I_MD_ILY},
       {W65I_O_CLI,W65I_MD_IMP},{W65I_O_EOR,W65I_MD_ABY},{W65I_K_PHY,W65I_MD_PUSH},{W65I_O_TCD,W65I_MD_IMP},{W65I_O_NONE,W65I_MD_JML},{W65I_O_EOR,W65I_MD_ABX},{W65I_O_LSR,W65I_MD_ABX},{W65I_O_EOR,W65I_MD_ALX},
/*60*/ {W65I_O_NONE,W65I_MD_RTS},{W65I_O_ADC,W65I_MD_INX},{W65I_O_NONE,W65I_MD_PER},{W65I_O_ADC,W65I_MD_SR},{W65I_O_STZ,W65I_MD_DP},{W65I_O_ADC,W65I_MD_DP},{W65I_O_ROR,W65I_MD_DP},{W65I_O_ADC,W65I_MD_INL},
       {W65I_K_PLA,W65I_MD_PULL},{W65I_O_ADC,W65I_MD_IMM},{W65I_O_RORA,W65I_MD_IMP},{W65I_O_NONE,W65I_MD_RTL},{W65I_O_NONE,W65I_MD_JMPI},{W65I_O_ADC,W65I_MD_ABS},{W65I_O_ROR,W65I_MD_ABS},{W65I_O_ADC,W65I_MD_ALG},
/*70*/ {W65I_B_VS,W65I_MD_BRA},{W65I_O_ADC,W65I_MD_INY},{W65I_O_ADC,W65I_MD_IND},{W65I_O_ADC,W65I_MD_SRY},{W65I_O_STZ,W65I_MD_DPX},{W65I_O_ADC,W65I_MD_DPX},{W65I_O_ROR,W65I_MD_DPX},{W65I_O_ADC,W65I_MD_ILY},
       {W65I_O_SEI,W65I_MD_IMP},{W65I_O_ADC,W65I_MD_ABY},{W65I_K_PLY,W65I_MD_PULL},{W65I_O_TDC,W65I_MD_IMP},{W65I_O_NONE,W65I_MD_JMPX},{W65I_O_ADC,W65I_MD_ABX},{W65I_O_ROR,W65I_MD_ABX},{W65I_O_ADC,W65I_MD_ALX},
/*80*/ {W65I_B_AL,W65I_MD_BRA},{W65I_O_STA,W65I_MD_INX},{W65I_O_NONE,W65I_MD_BRL},{W65I_O_STA,W65I_MD_SR},{W65I_O_STY,W65I_MD_DP},{W65I_O_STA,W65I_MD_DP},{W65I_O_STX,W65I_MD_DP},{W65I_O_STA,W65I_MD_INL},
       {W65I_O_DEY,W65I_MD_IMP},{W65I_O_BIT,W65I_MD_IMM},{W65I_O_TXA,W65I_MD_IMP},{W65I_K_PHB,W65I_MD_PUSH},{W65I_O_STY,W65I_MD_ABS},{W65I_O_STA,W65I_MD_ABS},{W65I_O_STX,W65I_MD_ABS},{W65I_O_STA,W65I_MD_ALG},
/*90*/ {W65I_B_CC,W65I_MD_BRA},{W65I_O_STA,W65I_MD_INY},{W65I_O_STA,W65I_MD_IND},{W65I_O_STA,W65I_MD_SRY},{W65I_O_STY,W65I_MD_DPX},{W65I_O_STA,W65I_MD_DPX},{W65I_O_STX,W65I_MD_DPY},{W65I_O_STA,W65I_MD_ILY},
       {W65I_O_TYA,W65I_MD_IMP},{W65I_O_STA,W65I_MD_ABY},{W65I_O_TXS,W65I_MD_IMP},{W65I_O_TXY,W65I_MD_IMP},{W65I_O_STZ,W65I_MD_ABS},{W65I_O_STA,W65I_MD_ABX},{W65I_O_STZ,W65I_MD_ABX},{W65I_O_STA,W65I_MD_ALX},
/*A0*/ {W65I_O_LDY,W65I_MD_IMM},{W65I_O_LDA,W65I_MD_INX},{W65I_O_LDX,W65I_MD_IMM},{W65I_O_LDA,W65I_MD_SR},{W65I_O_LDY,W65I_MD_DP},{W65I_O_LDA,W65I_MD_DP},{W65I_O_LDX,W65I_MD_DP},{W65I_O_LDA,W65I_MD_INL},
       {W65I_O_TAY,W65I_MD_IMP},{W65I_O_LDA,W65I_MD_IMM},{W65I_O_TAX,W65I_MD_IMP},{W65I_K_PLB,W65I_MD_PULL},{W65I_O_LDY,W65I_MD_ABS},{W65I_O_LDA,W65I_MD_ABS},{W65I_O_LDX,W65I_MD_ABS},{W65I_O_LDA,W65I_MD_ALG},
/*B0*/ {W65I_B_CS,W65I_MD_BRA},{W65I_O_LDA,W65I_MD_INY},{W65I_O_LDA,W65I_MD_IND},{W65I_O_LDA,W65I_MD_SRY},{W65I_O_LDY,W65I_MD_DPX},{W65I_O_LDA,W65I_MD_DPX},{W65I_O_LDX,W65I_MD_DPY},{W65I_O_LDA,W65I_MD_ILY},
       {W65I_O_CLV,W65I_MD_IMP},{W65I_O_LDA,W65I_MD_ABY},{W65I_O_TSX,W65I_MD_IMP},{W65I_O_TYX,W65I_MD_IMP},{W65I_O_LDY,W65I_MD_ABX},{W65I_O_LDA,W65I_MD_ABX},{W65I_O_LDX,W65I_MD_ABY},{W65I_O_LDA,W65I_MD_ALX},
/*C0*/ {W65I_O_CPY,W65I_MD_IMM},{W65I_O_CMP,W65I_MD_INX},{W65I_O_REP,W65I_MD_REP},{W65I_O_CMP,W65I_MD_SR},{W65I_O_CPY,W65I_MD_DP},{W65I_O_CMP,W65I_MD_DP},{W65I_O_DEC,W65I_MD_DP},{W65I_O_CMP,W65I_MD_INL},
       {W65I_O_INY,W65I_MD_IMP},{W65I_O_CMP,W65I_MD_IMM},{W65I_O_DEX,W65I_MD_IMP},{W65I_O_NONE,W65I_MD_WAI},{W65I_O_CPY,W65I_MD_ABS},{W65I_O_CMP,W65I_MD_ABS},{W65I_O_DEC,W65I_MD_ABS},{W65I_O_CMP,W65I_MD_ALG},
/*D0*/ {W65I_B_NE,W65I_MD_BRA},{W65I_O_CMP,W65I_MD_INY},{W65I_O_CMP,W65I_MD_IND},{W65I_O_CMP,W65I_MD_SRY},{W65I_O_NONE,W65I_MD_PEI},{W65I_O_CMP,W65I_MD_DPX},{W65I_O_DEC,W65I_MD_DPX},{W65I_O_CMP,W65I_MD_ILY},
       {W65I_O_CLD,W65I_MD_IMP},{W65I_O_CMP,W65I_MD_ABY},{W65I_K_PHX,W65I_MD_PUSH},{W65I_O_NONE,W65I_MD_STP},{W65I_O_NONE,W65I_MD_JMLI},{W65I_O_CMP,W65I_MD_ABX},{W65I_O_DEC,W65I_MD_ABX},{W65I_O_CMP,W65I_MD_ALX},
/*E0*/ {W65I_O_CPX,W65I_MD_IMM},{W65I_O_SBC,W65I_MD_INX},{W65I_O_SEP,W65I_MD_REP},{W65I_O_SBC,W65I_MD_SR},{W65I_O_CPX,W65I_MD_DP},{W65I_O_SBC,W65I_MD_DP},{W65I_O_INC,W65I_MD_DP},{W65I_O_SBC,W65I_MD_INL},
       {W65I_O_INX,W65I_MD_IMP},{W65I_O_SBC,W65I_MD_IMM},{W65I_O_NOP,W65I_MD_IMP},{W65I_O_XBA,W65I_MD_IMP3},{W65I_O_CPX,W65I_MD_ABS},{W65I_O_SBC,W65I_MD_ABS},{W65I_O_INC,W65I_MD_ABS},{W65I_O_SBC,W65I_MD_ALG},
/*F0*/ {W65I_B_EQ,W65I_MD_BRA},{W65I_O_SBC,W65I_MD_INY},{W65I_O_SBC,W65I_MD_IND},{W65I_O_SBC,W65I_MD_SRY},{W65I_O_NONE,W65I_MD_PEA},{W65I_O_SBC,W65I_MD_DPX},{W65I_O_INC,W65I_MD_DPX},{W65I_O_SBC,W65I_MD_ILY},
       {W65I_O_SED,W65I_MD_IMP},{W65I_O_SBC,W65I_MD_ABY},{W65I_K_PLX,W65I_MD_PULL},{W65I_O_XCE,W65I_MD_IMP},{W65I_O_NONE,W65I_MD_JSRX},{W65I_O_SBC,W65I_MD_ABX},{W65I_O_INC,W65I_MD_ABX},{W65I_O_SBC,W65I_MD_ALX},
};

static inline bool w65i_m8(const w65_t *c) { return c->e || (c->p & P_M); }
static inline bool w65i_x8(const w65_t *c) { return c->e || (c->p & P_X); }

/* Per-opcode decode flags (generated from the opcode table above):
 * bits 0-1 class (W65I_CLS_R/W/M), bit 2 "new" 65816 stack op, bits 4-5 data width:
 * 0 none, 1 follows M, 2 follows X, 3 always 16 bit. */
#define DF_SNEW 0x04
#define W65I_DF_SNEW 0x04  /* (kept: w65816_ops.inc is included again by w65fast.h) */
static const uint8_t w65i_dflags[256] = {
    0x00, 0x10, 0x00, 0x10, 0x12, 0x10, 0x12, 0x10, 0x00, 0x10, 0x00, 0x34, 0x12, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x10, 0x10, 0x12, 0x10, 0x12, 0x10, 0x00, 0x10, 0x00, 0x00, 0x12, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x04, 0x10, 0x10, 0x10, 0x12, 0x10, 0x00, 0x10, 0x00, 0x34, 0x10, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x10, 0x10, 0x10, 0x10, 0x12, 0x10, 0x00, 0x10, 0x00, 0x00, 0x10, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x00, 0x10, 0x00, 0x10, 0x12, 0x10, 0x10, 0x10, 0x00, 0x00, 0x00, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x10, 0x10, 0x00, 0x10, 0x12, 0x10, 0x00, 0x10, 0x20, 0x00, 0x00, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x04, 0x10, 0x11, 0x10, 0x12, 0x10, 0x10, 0x10, 0x00, 0x04, 0x00, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x10, 0x10, 0x11, 0x10, 0x12, 0x10, 0x00, 0x10, 0x20, 0x00, 0x00, 0x10, 0x12, 0x10,
    0x00, 0x11, 0x00, 0x11, 0x21, 0x11, 0x21, 0x11, 0x00, 0x10, 0x00, 0x00, 0x21, 0x11, 0x21, 0x11,
    0x00, 0x11, 0x11, 0x11, 0x21, 0x11, 0x21, 0x11, 0x00, 0x11, 0x00, 0x00, 0x11, 0x11, 0x11, 0x11,
    0x20, 0x10, 0x20, 0x10, 0x20, 0x10, 0x20, 0x10, 0x00, 0x10, 0x00, 0x00, 0x20, 0x10, 0x20, 0x10,
    0x00, 0x10, 0x10, 0x10, 0x20, 0x10, 0x20, 0x10, 0x00, 0x10, 0x00, 0x00, 0x20, 0x10, 0x20, 0x10,
    0x20, 0x10, 0x00, 0x10, 0x20, 0x10, 0x12, 0x10, 0x00, 0x10, 0x00, 0x00, 0x20, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x10, 0x10, 0x04, 0x10, 0x12, 0x10, 0x00, 0x10, 0x20, 0x00, 0x00, 0x10, 0x12, 0x10,
    0x20, 0x10, 0x00, 0x10, 0x20, 0x10, 0x12, 0x10, 0x00, 0x10, 0x00, 0x00, 0x20, 0x10, 0x12, 0x10,
    0x00, 0x10, 0x10, 0x10, 0x04, 0x10, 0x12, 0x10, 0x00, 0x10, 0x20, 0x00, 0x04, 0x10, 0x12, 0x10
};

/* N/Z flags of an 8-bit result: bit7 -> N, zero -> Z */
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
static inline void w65i_setnz(w65_t *c, uint16_t v, bool w)
{
    uint8_t f = w ? (uint8_t)(((v >> 8) & P_N) | (v ? 0 : P_Z)) : w65i_nz[v & 0xFF];
    c->p = (uint8_t)((c->p & ~(P_N | P_Z)) | f);
}
static inline void w65i_set_a(w65_t *c, uint16_t v, bool w)
{ c->a = w ? v : (uint16_t)((c->a & 0xFF00) | (v & 0xFF)); }
static inline void w65i_set_x(w65_t *c, uint16_t v, bool w) { c->x = w ? v : (v & 0xFF); }
static inline void w65i_set_y(w65_t *c, uint16_t v, bool w) { c->y = w ? v : (v & 0xFF); }

static inline void w65i_fix_index_width(w65_t *c)
{ if (w65i_x8(c)) { c->x &= 0xFF; c->y &= 0xFF; } }

/* ------------------------------------------------------------------ ALU */
static inline void w65i_do_adc(w65_t *c, uint16_t d, bool w)
{
    uint32_t mask = w ? 0xFFFF : 0xFF, sign = w ? 0x8000 : 0x80;
    uint32_t a = c->a & mask; d &= mask;
    int32_t r;
    if (!(c->p & P_D)) {
        r = (int32_t)(a + d + (c->p & P_C));
    } else {
        int nib = w ? 4 : 2, carry = c->p & P_C, t = 0, sh = 0;
        r = 0;
        for (int i = 0; i < nib; i++) {
            sh = 4 * i;
            t = (int)((a >> sh) & 0xF) + (int)((d >> sh) & 0xF) + carry;
            if (i < nib - 1) { if (t > 9) t += 6; carry = t > 0xF; r |= (t & 0xF) << sh; }
            else r |= t << sh;
        }
        c->p = (c->p & ~P_V) | ((~(a ^ d) & (a ^ (uint32_t)r) & sign) ? P_V : 0);
        if (t > 9) r += 6 << sh;
        goto done;
    }
    c->p = (c->p & ~P_V) | ((~(a ^ d) & (a ^ (uint32_t)r) & sign) ? P_V : 0);
done:
    c->p = (c->p & ~P_C) | ((r > (int32_t)mask) ? P_C : 0);
    w65i_set_a(c, (uint16_t)r, w);
    w65i_setnz(c, (uint16_t)r, w);
}

static inline void w65i_do_sbc(w65_t *c, uint16_t d, bool w)
{
    uint32_t mask = w ? 0xFFFF : 0xFF, sign = w ? 0x8000 : 0x80;
    uint32_t a = c->a & mask; d = (uint16_t)(~d) & mask;
    int32_t r;
    if (!(c->p & P_D)) {
        r = (int32_t)(a + d + (c->p & P_C));
        c->p = (c->p & ~P_V) | ((~(a ^ d) & (a ^ (uint32_t)r) & sign) ? P_V : 0);
    } else {
        int nib = w ? 4 : 2, carry = c->p & P_C, t = 0, sh = 0;
        r = 0;
        for (int i = 0; i < nib; i++) {
            sh = 4 * i;
            t = (int)((a >> sh) & 0xF) + (int)((d >> sh) & 0xF) + carry;
            if (i < nib - 1) { if (t <= 0xF) t -= 6; carry = t > 0xF; r |= (t & 0xF) << sh; }
            else r |= t << sh;
        }
        c->p = (c->p & ~P_V) | ((~(a ^ d) & (a ^ (uint32_t)r) & sign) ? P_V : 0);
        if (r <= (int32_t)mask) r -= 6 << sh;
    }
    c->p = (c->p & ~P_C) | ((r > (int32_t)mask) ? P_C : 0);
    w65i_set_a(c, (uint16_t)r, w);
    w65i_setnz(c, (uint16_t)r, w);
}

static inline void w65i_do_cmp(w65_t *c, uint16_t r, uint16_t d, bool w)
{
    uint32_t mask = w ? 0xFFFF : 0xFF, rr = r & mask, dd = d & mask;
    c->p = (c->p & ~P_C) | (rr >= dd ? P_C : 0);
    w65i_setnz(c, (uint16_t)((rr - dd) & mask), w);
}

static inline uint16_t w65i_rmw(w65_t *c, uint8_t op, uint16_t v, bool w)
{
    uint32_t mask = w ? 0xFFFF : 0xFF, sign = w ? 0x8000 : 0x80, r = 0;
    uint32_t cin = c->p & P_C, acc = c->a & mask;
    v &= mask;
    switch (op) {
    case W65I_O_ASL: c->p = (c->p & ~P_C) | ((v & sign) ? P_C : 0); r = (v << 1) & mask; break;
    case W65I_O_LSR: c->p = (c->p & ~P_C) | (v & 1); r = v >> 1; break;
    case W65I_O_ROL: c->p = (c->p & ~P_C) | ((v & sign) ? P_C : 0); r = ((v << 1) | cin) & mask; break;
    case W65I_O_ROR: c->p = (c->p & ~P_C) | (v & 1); r = (v >> 1) | (cin ? sign : 0); break;
    case W65I_O_INC: r = (v + 1) & mask; break;
    case W65I_O_DEC: r = (v - 1) & mask; break;
    case W65I_O_TSB: c->p = (c->p & ~P_Z) | (!(acc & v) ? P_Z : 0); return (uint16_t)(v | acc);
    case W65I_O_TRB: c->p = (c->p & ~P_Z) | (!(acc & v) ? P_Z : 0); return (uint16_t)(v & ~acc);
    }
    w65i_setnz(c, (uint16_t)r, w);
    return (uint16_t)r;
}

/* branch conditions: taken when (P & mask) == val; order matches W65I_B_PL .. W65I_B_AL */
static const uint8_t w65i_bmask[9] = { P_N, P_N, P_V, P_V, P_C, P_C, P_Z, P_Z, 0 };
static const uint8_t w65i_bval[9]  = { 0,   P_N, 0,   P_V, 0,   P_C, 0,   P_Z, 0 };
static inline bool w65i_cond(const w65_t *c, uint8_t op)
{
    return (c->p & w65i_bmask[op - W65I_B_PL]) == w65i_bval[op - W65I_B_PL];
}


/* ------------------------------------------------------------ bus primitives */
#ifndef W65_NO_CYCLE_COUNT
#define W65I_COUNT(c) ((c)->cycles++)
#else
#define W65I_COUNT(c) ((void)0)
#endif

W65_INLINE uint8_t w65i_rd(w65_t *cpu, uint32_t a)
{
    W65I_COUNT(cpu);
    readRequest((uint8_t)(a >> 16), (uint16_t)a);
    W65_FETCH_RESPONSE();
    return cpu->din;
}

W65_INLINE void w65i_io(w65_t *cpu, uint32_t a)
{
    W65I_COUNT(cpu);
    internalCycle((uint8_t)(a >> 16), (uint16_t)a);
}

W65_INLINE void w65i_wr(w65_t *cpu, uint32_t a, uint8_t v)
{
    W65I_COUNT(cpu);
    writeData((uint8_t)(a >> 16), (uint16_t)a, v);
}

/* sample the interrupt lines; returns the IRQ level, latches NMI edges */
W65_INLINE bool w65i_sample(w65_t *c)
{
    bool irq = isIRQ();
#ifdef W65_NMI_IS_EDGE
    if (isNMI()) c->nmi_edge = true;
#else
    bool n = isNMI();
    if (n && !c->nmi_line) c->nmi_edge = true;
    c->nmi_line = n;
#endif
    return irq;
}

/* Called immediately before the cycle that may turn out to be the instruction's last one;
 * the final call wins.  Decides whether the next fetch becomes an interrupt. */
W65_INLINE void w65i_poll(w65_t *c)
{
    bool irq = w65i_sample(c);
    c->poll = c->nmi_edge || (irq && !(c->p & P_I));
}

#define PCA()    ((((uint32_t)c->pbr) << 16) | c->pc)
#define RD(a)    w65i_rd(c, (a))
#define WR(a, v) w65i_wr(c, (a), (v))
#define IO(a)    w65i_io(c, (a))
#define POLL()   w65i_poll(c)
#define ARG()    w65i_arg(c)

/* operand fetch: read at PBR:PC, PC++ */
W65_INLINE uint8_t w65i_arg(w65_t *c) { uint8_t v = w65i_rd(c, PCA()); c->pc++; return v; }

/* stack.  "old" 6502-style instructions wrap in page 1 in emulation mode;
 * the 65816-added ones (snew) use the full 16 bit S during the instruction,
 * S high is forced back to 01 when the next instruction starts. */
static inline uint16_t w65i_s_dec(const w65_t *c, bool snew)
{ return (c->e && !snew) ? (uint16_t)(0x100 | ((c->s - 1) & 0xFF)) : (uint16_t)(c->s - 1); }
static inline uint16_t w65i_s_inc(const w65_t *c, bool snew)
{ return (c->e && !snew) ? (uint16_t)(0x100 | ((c->s + 1) & 0xFF)) : (uint16_t)(c->s + 1); }
W65_INLINE void w65i_push(w65_t *c, bool snew, uint8_t v) { WR(c->s, v); c->s = w65i_s_dec(c, snew); }
W65_INLINE uint8_t w65i_pull(w65_t *c, bool snew) { c->s = w65i_s_inc(c, snew); return RD(c->s); }

/* direct page address; emulation + DL==0 gives 6502 style page wrap */
static inline uint16_t w65i_dpa(const w65_t *c, uint32_t sum)
{
    if (c->e && !(c->d & 0xFF)) return (uint16_t)((c->d & 0xFF00) | (sum & 0xFF));
    return (uint16_t)(c->d + sum);
}
static inline uint32_t w65i_hi_addr(uint32_t ea, bool wrap16)
{ return wrap16 ? ((ea + 1) & 0xFFFF) : ((ea + 1) & 0xFFFFFF); }


/* ------------------------------------------------------- instruction effects */
static inline void w65i_exec_read(w65_t *c, uint8_t op, uint16_t d, bool w, uint8_t am)
{
    uint32_t mask = w ? 0xFFFF : 0xFF, sign = w ? 0x8000 : 0x80;
    switch (op) {
    case W65I_O_ORA: w65i_set_a(c, c->a | d, w); w65i_setnz(c, c->a, w); break;
    case W65I_O_AND: w65i_set_a(c, c->a & d, w); w65i_setnz(c, c->a, w); break;
    case W65I_O_EOR: w65i_set_a(c, c->a ^ d, w); w65i_setnz(c, c->a, w); break;
    case W65I_O_ADC: w65i_do_adc(c, d, w); break;
    case W65I_O_SBC: w65i_do_sbc(c, d, w); break;
    case W65I_O_LDA: w65i_set_a(c, d, w); w65i_setnz(c, c->a, w); break;
    case W65I_O_CMP: w65i_do_cmp(c, c->a, d, w); break;
    case W65I_O_BIT:
        c->p = (c->p & ~P_Z) | (!((c->a & d) & mask) ? P_Z : 0);
        if (am != W65I_MD_IMM) {
            c->p &= ~(P_N | P_V);
            if (d & sign)        c->p |= P_N;
            if (d & (sign >> 1)) c->p |= P_V;
        }
        break;
    case W65I_O_LDX: w65i_set_x(c, d, w); w65i_setnz(c, c->x, w); break;
    case W65I_O_LDY: w65i_set_y(c, d, w); w65i_setnz(c, c->y, w); break;
    case W65I_O_CPX: w65i_do_cmp(c, c->x, d, w); break;
    case W65I_O_CPY: w65i_do_cmp(c, c->y, d, w); break;
    }
}

static inline uint16_t w65i_store_val(const w65_t *c, uint8_t op)
{
    switch (op) {
    case W65I_O_STA: return c->a;
    case W65I_O_STX: return c->x;
    case W65I_O_STY: return c->y;
    default:    return 0;
    }
}

static inline void w65i_exec_imp(w65_t *c, uint8_t op)
{
    bool xw = !w65i_x8(c), mw = !w65i_m8(c);
    switch (op) {
    case W65I_O_NOP: break;
    case W65I_O_TAX: w65i_set_x(c, c->a, xw); w65i_setnz(c, c->x, xw); break;
    case W65I_O_TAY: w65i_set_y(c, c->a, xw); w65i_setnz(c, c->y, xw); break;
    case W65I_O_TXA: w65i_set_a(c, c->x, mw); w65i_setnz(c, c->a, mw); break;
    case W65I_O_TYA: w65i_set_a(c, c->y, mw); w65i_setnz(c, c->a, mw); break;
    case W65I_O_TSX: w65i_set_x(c, c->s, xw); w65i_setnz(c, c->x, xw); break;
    case W65I_O_TXS: c->s = c->e ? (uint16_t)(0x100 | (c->x & 0xFF)) : c->x; break;
    case W65I_O_TXY: w65i_set_y(c, c->x, xw); w65i_setnz(c, c->y, xw); break;
    case W65I_O_TYX: w65i_set_x(c, c->y, xw); w65i_setnz(c, c->x, xw); break;
    case W65I_O_TCD: c->d = c->a; w65i_setnz(c, c->d, true); break;
    case W65I_O_TDC: c->a = c->d; w65i_setnz(c, c->a, true); break;
    case W65I_O_TCS: c->s = c->e ? (uint16_t)(0x100 | (c->a & 0xFF)) : c->a; break;
    case W65I_O_TSC: c->a = c->s; w65i_setnz(c, c->a, true); break;
    case W65I_O_INX: w65i_set_x(c, c->x + 1, xw); w65i_setnz(c, c->x, xw); break;
    case W65I_O_INY: w65i_set_y(c, c->y + 1, xw); w65i_setnz(c, c->y, xw); break;
    case W65I_O_DEX: w65i_set_x(c, c->x - 1, xw); w65i_setnz(c, c->x, xw); break;
    case W65I_O_DEY: w65i_set_y(c, c->y - 1, xw); w65i_setnz(c, c->y, xw); break;
    case W65I_O_ASLA: w65i_set_a(c, w65i_rmw(c, W65I_O_ASL, c->a, mw), mw); break;
    case W65I_O_LSRA: w65i_set_a(c, w65i_rmw(c, W65I_O_LSR, c->a, mw), mw); break;
    case W65I_O_ROLA: w65i_set_a(c, w65i_rmw(c, W65I_O_ROL, c->a, mw), mw); break;
    case W65I_O_RORA: w65i_set_a(c, w65i_rmw(c, W65I_O_ROR, c->a, mw), mw); break;
    case W65I_O_INCA: w65i_set_a(c, w65i_rmw(c, W65I_O_INC, c->a, mw), mw); break;
    case W65I_O_DECA: w65i_set_a(c, w65i_rmw(c, W65I_O_DEC, c->a, mw), mw); break;
    case W65I_O_CLC: c->p &= ~P_C; break;
    case W65I_O_SEC: c->p |= P_C; break;
    case W65I_O_CLI: c->p &= ~P_I; break;
    case W65I_O_SEI: c->p |= P_I; break;
    case W65I_O_CLV: c->p &= ~P_V; break;
    case W65I_O_CLD: c->p &= ~P_D; break;
    case W65I_O_SED: c->p |= P_D; break;
    case W65I_O_XBA: c->a = (uint16_t)((c->a << 8) | (c->a >> 8)); w65i_setnz(c, c->a, false); break;
    case W65I_O_XCE: {
        bool ce = (c->p & P_C) != 0;
        c->p = (c->p & ~P_C) | (c->e ? P_C : 0);
        c->e = ce;
        if (c->e) {
            c->p |= P_M | P_X;
            c->x &= 0xFF; c->y &= 0xFF;
            c->s = (uint16_t)(0x100 | (c->s & 0xFF));
        }
        break; }
    }
}

static inline void w65i_apply_pull(w65_t *c, uint8_t op, uint16_t v, bool wide)
{
    switch (op) {
    case W65I_K_PLA: w65i_set_a(c, v, wide); w65i_setnz(c, c->a, wide); break;
    case W65I_K_PLX: w65i_set_x(c, v, wide); w65i_setnz(c, c->x, wide); break;
    case W65I_K_PLY: w65i_set_y(c, v, wide); w65i_setnz(c, c->y, wide); break;
    case W65I_K_PLB: c->dbr = (uint8_t)v; w65i_setnz(c, v, false); break;
    case W65I_K_PLD: c->d = v; w65i_setnz(c, c->d, true); break;
    case W65I_K_PLP:
        c->p = (uint8_t)v;
        if (c->e) c->p |= P_M | P_X;
        w65i_fix_index_width(c);
        break;
    }
}


static inline uint16_t w65i_vec_of(const w65_t *c, uint8_t intr)
{
    if (intr == W65I_I_RST) return 0xFFFC;
    if (c->e) {
        switch (intr) { case W65I_I_COP: return 0xFFF4; case W65I_I_NMI: return 0xFFFA; default: return 0xFFFE; }
    }
    switch (intr) { case W65I_I_COP: return 0xFFE4; case W65I_I_BRK: return 0xFFE6;
                    case W65I_I_NMI: return 0xFFEA; default: return 0xFFEE; }
}

/* IRQ / NMI / BRK / COP / RESET sequence.  The (discarded) opcode fetch has been done. */
static void w65i_interrupt(w65_t *c, uint8_t intr)
{
    uint8_t lo, hi, pv;
    uint16_t vec;
#define INT_PUSH(v) do { if (intr == W65I_I_RST) (void)RD(c->s); else WR(c->s, (v)); c->s = w65i_s_dec(c, false); } while (0)

    if (intr == W65I_I_BRK || intr == W65I_I_COP) (void)ARG();       /* signature byte */
    else IO(PCA());
    if (!c->e) INT_PUSH(c->pbr);
    INT_PUSH((uint8_t)(c->pc >> 8));
    INT_PUSH((uint8_t)c->pc);
    pv = c->p;
    if (c->e) { pv |= 0x20; if (intr == W65I_I_BRK) pv |= 0x10; else pv &= (uint8_t)~0x10; }
    INT_PUSH(pv);
    c->p |= P_I; c->p &= (uint8_t)~P_D; c->pbr = 0;
    vec = w65i_vec_of(c, intr);
    lo = RD(vec);
    POLL();                                  /* last cycle */
    hi = RD((uint32_t)vec + 1);
    c->pc = (uint16_t)(lo | (hi << 8)); c->pbr = 0;
#undef INT_PUSH
}

/* ------------------------------------------------------------ the core */
/* Execute one instruction.  Returns false (without a bus cycle) once STP has executed. */
static inline bool w65_exec(w65_t *c)
{
    uint8_t  opc, op, md, cls, intr;
    bool     wide, snew, wrap16;
    uint32_t ea;
    uint8_t  fl;
    w65i_ins_t ins;

    if (__builtin_expect(c->stopped, 0)) return false;
    if (c->e) c->s = (uint16_t)(0x100 | (c->s & 0xFF));
#ifdef W65_BOUNDARY_HOOK
    W65_BOUNDARY_HOOK(c);
#endif

    if (c->reset_pending)  { c->reset_pending = false; intr = W65I_I_RST; }
    else if (c->poll)      { (void)w65i_sample(c);          /* an NMI edge since the poll takes priority */
                             if (c->nmi_edge) { c->nmi_edge = false; intr = W65I_I_NMI; }
                             else intr = W65I_I_IRQ; }
    else                     intr = W65I_I_NONE;
    c->poll = false;

    if (intr) {
        (void)RD(PCA());                     /* discarded opcode fetch */
        w65i_interrupt(c, intr);
        return true;
    }
    opc = RD(PCA()); c->pc++;

#define W65O_DONE return true
#define PUSH(v) w65i_push(c, snew, (v))
#define PULL()  w65i_pull(c, snew)
#include "w65816_ops.inc"
#undef W65O_DONE
#undef PUSH
#undef PULL
}

/* run until STP or RESET initiation signal */
static inline void w65_run(w65_t *c) { 
    while (w65_exec(c) && !isReset());
}

/* ----------------------------------------------------------- public API */
/* Start executing at pbr:pc (debug / test / state restore). */
static inline void w65_start_at(w65_t *c, uint8_t pbr, uint16_t pc)
{
    c->pbr = pbr; c->pc = pc;
    c->stopped = false; c->wai = false;
    c->reset_pending = false; c->poll = false;
}

/* Begin the reset sequence (7 cycles, reads the RESET vector).  Zero the struct first. */
static inline void w65_reset(w65_t *c)
{
    c->e = true;
    c->p = P_M | P_X | P_I;
    c->d = 0; c->dbr = 0; c->pbr = 0;
    c->x &= 0xFF; c->y &= 0xFF;
    c->s = 0x01FF;
    c->nmi_edge = false;
    w65_start_at(c, 0, 0);
    c->reset_pending = true;
}

#undef P_C
#undef P_Z
#undef P_I
#undef P_D
#undef P_X
#undef P_M
#undef P_V
#undef P_N
#undef ST
#undef DF_SNEW
#undef PCA
#undef RD
#undef WR
#undef IO
#undef POLL
#undef ARG
#undef W65I_COUNT
#undef W65I_BUSWAIT

#endif /* W65816_H */