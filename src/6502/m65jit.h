// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * m65jit.h - the virtual 6510's JIT (turbo at JIT_MIN_MHZ and up, and MAX): 6502 code translated to Thumb-2 and
 * run from a code cache in SRAM. The fast interpreter (w65fast.h) stays the fallback: whatever the JIT doesn't
 * translate runs there, one instruction at a time, and what that doesn't handle runs on the full core (m6502.h).
 *
 * The Pico's is m65jit.cpp (its own file: m65jit_host.h says why), linked last in the 6510's CPU overlay (ld/). The
 * host test (test_m65jit.c) defines JIT_HOST_TEST and the host interface below, and runs the code in Unicorn.
 *
 * jitRun() has w65f_run()'s contract and gives the same results, cycle counts and bus accesses (the test compares
 * them), except that it only stops for the budget or an interrupt between blocks, not between instructions.
 *
 * Blocks: straight line code in one page, up to JIT_MAX_INS instructions, ending at a jump, JSR, RTS, RTI, PLP or
 * CLI (a branch not taken goes on in the block, taken leaves it). Any page but 1 (the stack) and $00/$01. A block is
 * found by the host address of its first byte and its PC (a hash table), from the dispatcher (generated code): it
 * checks the budget and the interrupt lines, then jumps to the block. A jump to a known address (JMP, JSR, a branch,
 * the next block) goes to its block's linked entry if that's been translated (else it's linked when it is), which
 * checks the budget, the lines and its page's mapping. JSR leaves a return cell (by S) that RTS checks to go
 * straight back; RTI, JMP () and an RTS to elsewhere go through the dispatcher. A block whose bytes changed is made
 * a jump to the dispatcher (the links to it stay), and translated again.
 *
 * Registers in the generated code: A X Y S P NZ cycles in r4-r10 (P and NZ as w65f_run() keeps them: N and Z are
 * in NZ), r11 the RAM, lr rdPage. Reads and writes go through rdPage / wrPage at run time, so a change of the memory
 * map needs no flush; I/O, $00/$01 and writes the C64 must see too (wrPage) call the host's f_rd() / f_wr(), through
 * a stub each.
 *
 * Self modifying code: a block in RAM (or a cart: anything but the C64's ROMs) compares its source bytes on entry
 * and is translated again if they changed. That catches writes from anywhere: the interpreter, the full core, the
 * 1MHz mode, the REU. Inside a block, a store that could reach a later instruction of the same block ends it there
 * (an absolute address: translated so) or, at run time (an indexed one), has the interpreter run it. In page 0
 * (BASIC's CHRGET increments its own LDA's address), and in a RAM block that has gone out of date twice, operands
 * are read at run time instead, and not compared.
 */
#ifndef M65JIT_H
#define M65JIT_H

// The JIT's code goes in .jit_text: linked last in the 6510's overlay, in a fixed size region
// (section_copy_to_ram_text.incl); its tables in .jit_rodata, after it; its variables (zeroed, no initialisers) in
// .jit_bss, after all the other .bss (section_copy_to_ram_data.incl). So it growing moves nothing else: the 1MHz
// core is sensitive to where its code and data are (a 4KB shift gave 679 jiffies, not 678). Every function,
// table and variable here takes one of these; no string literals (.rodata).
#ifdef JIT_HOST_TEST
#define JIT_FUNC(name)  name
#define JIT_CONST(name) name
#define JIT_DATA(name)  name
#endif
#ifndef JIT_FUNC
#define JIT_FUNC(name)  __attribute__((section(".jit_text." #name))) name
#define JIT_DATA(name)  __attribute__((section(".jit_bss." #name))) name
#endif
#ifndef JIT_CONST
#define JIT_CONST(name) __attribute__((section(".jit_rodata." #name))) name
#endif

// ---- The host (m65jit.cpp: the Pico, test_m65jit.c) defines:
// JIT_TA(p)                 a host pointer as the generated code's address
// JIT_PAGE_HOST(p)          page p's bytes for reading code, or null (rdPage)
// JIT_RDPAGE_T, JIT_WRPAGE_T  the page map's addresses (rdPage: 256 pointers, wrPage: 256 bytes: JIT_WR_*)
// JIT_RAM_HOST              the C64's RAM
// JIT_IMMUTABLE(h)          the bytes at h never change (the C64's ROMs): blocks there aren't checked on entry
// JIT_LINES_T, JIT_IRQ_BIT, JIT_NMI_BIT  the interrupt lines' register and bits (LOW = asserted)
// JIT_LINES(), JIT_EXT(), JIT_IRQ_CONFIRM()  F_LINES(), f_extIrq() || f_extNmi(), f_irqConfirm()
// JIT_RD(a, now), JIT_WR(a, v, now), JIT_INTERP(c, n)  f_rd(), f_wr(), w65f_run()
// JIT_STAT_CYCLES           statCycles (an lvalue)
// JIT_SLOW_WRITES()         a count that changes when the interpreter may have ended its batch for an I/O write
// JIT_CODE_HOST, JIT_CODE_BYTES, JIT_HASH_HOST, JIT_HASH_BITS, JIT_CTX_HOST  the code cache, the hash table
//                           (3 << JIT_HASH_BITS words: sets of 2 entries {key, PC, code | 1}), the context (10 words)
// JIT_SHADOW_HOST           256 words for the return cells (by S)
// JIT_HELPER_T(fn)          a C function's address for the generated code to call (Thumb)
// JIT_SYNC_CODE(a, b)       code was written from a to b
// JIT_NOW_US()              a microsecond clock (translating is limited to a share of the time)
// JIT_ENTER(t)              run the generated code at t with r0 = the context
#define JIT_WR_SLOW  0   // wrPage: writeToC64() (I/O)
#define JIT_WR_CACHE 1   // wrPage: RAM only (WR_MIRROR: RAM and the C64's too)
#define JIT_MAX_INS   32
#define JIT_HASH_SIZE (1u << JIT_HASH_BITS)
// The hash table: 2 way sets (a pair of hot blocks on one set would otherwise translate each other again and again:
// Armalyte's title screen flushed the cache 150 times a second), by a multiplicative hash of the key.
#define JIT_HASH_MUL  0x9E3779B1u
#define JIT_SET_SHIFT (33 - JIT_HASH_BITS)

enum { JR_BUDGET, JR_IRQ, JR_MISS, JR_INTERP, JR_STOP, JR_STALE, JR_COUNT };    // why the generated code returned
enum { JC_A, JC_X, JC_Y, JC_S, JC_P, JC_NZ, JC_CYC, JC_PC, JC_REASON, JC_AUX };  // the context (JIT_CTX_HOST)

// ---- Thumb-2 ----
// lr: rdPage (JIT_RDPAGE_T), all through the generated code (set again after a call); r12: scratch
enum { R0, R1, R2, R3, R12 = 12, LR = 14, RA = 4, RX = 5, RY = 6, RS = 7, RP = 8, RNZ = 9, RCYC = 10, RRAM = 11 };
enum { C_EQ, C_NE, C_CS, C_CC, C_MI, C_PL, C_VS, C_VC, C_HI, C_LS, C_GE, C_LT, C_GT, C_LE, C_AL };
enum { D_AND = 0, D_BIC = 1, D_ORR = 2, D_EOR = 4, D_ADD = 8, D_ADC = 10, D_SBC = 11, D_SUB = 13, D_RSB = 14 };
enum { SH_LSL, SH_LSR, SH_ASR, SH_ROR };
enum { LDRB_I = 0xF890, LDRH_I = 0xF8B0, LDR_I = 0xF8D0, STRB_I = 0xF880, STR_I = 0xF8C0,
       LDRB_R = 0xF810, LDRH_R = 0xF830, LDR_R = 0xF850, STRB_R = 0xF800, STR_R = 0xF840 };

static uint16_t* JIT_DATA(jitP);  // where the next instruction goes

static void JIT_FUNC(jE16)(uint32_t h) { *jitP++ = (uint16_t)h; }
static void JIT_FUNC(jE32)(uint32_t a, uint32_t b) { jitP[0] = (uint16_t)a; jitP[1] = (uint16_t)b; jitP += 2; }
static void JIT_FUNC(jMul)(int rd, int rn, int rm) { jE32(0xFB00u | (uint32_t)rn, 0xF000u | (uint32_t)rd << 8 | (uint32_t)rm); }

// A modified immediate (i:imm3:imm8), or -1.
static int32_t JIT_FUNC(jModImm)(uint32_t v) {
  if (v <= 0xFF) return (int32_t)v;
  const uint32_t b = v & 0xFF, c = (v >> 8) & 0xFF;
  if (b && v == (b | b << 16)) return (int32_t)(0x100 | b);
  if (c && v == (c << 8 | c << 24)) return (int32_t)(0x200 | c);
  if (b && v == b * 0x01010101u) return (int32_t)(0x300 | b);
  for (uint32_t rot = 8; rot < 32; rot++) {
    const uint32_t u = (v << rot) | (v >> (32 - rot));
    if (u >= 0x80 && u <= 0xFF) return (int32_t)((rot << 7) | (u & 0x7F));
  }
  return -1;
}
static void JIT_FUNC(jMovw)(int rd, uint32_t v) {
  jE32(0xF240 | ((v >> 11) & 1) << 10 | ((v >> 12) & 0xF), ((v >> 8) & 7) << 12 | rd << 8 | (v & 0xFF));
}
static void JIT_FUNC(jMovt)(int rd, uint32_t v) {
  jE32(0xF2C0 | ((v >> 11) & 1) << 10 | ((v >> 12) & 0xF), ((v >> 8) & 7) << 12 | rd << 8 | (v & 0xFF));
}
static void JIT_FUNC(jMov32)(int rd, uint32_t v) { jMovw(rd, v & 0xFFFF); if (v >> 16) jMovt(rd, v >> 16); }
static void JIT_FUNC(jMov32F)(int rd, uint32_t v) { jMovw(rd, v & 0xFFFF); jMovt(rd, v >> 16); }  // always 8 bytes
static void JIT_FUNC(jDpReg)(int op, int s, int rd, int rn, int rm, int type, int amt) {
  jE32(0xEA00 | op << 5 | s << 4 | rn, ((amt >> 2) & 7) << 12 | rd << 8 | (amt & 3) << 6 | type << 4 | rm);
}
static void JIT_FUNC(jDpImm)(int op, int s, int rd, int rn, uint32_t v) {
  const int32_t m = jModImm(v);
  if (m < 0) { jMov32(R12, v); jDpReg(op, s, rd, rn, R12, SH_LSL, 0); return; }  // (never with r12 as rd or rn)
  jE32(0xF000 | ((m >> 11) & 1) << 10 | op << 5 | s << 4 | rn, ((m >> 8) & 7) << 12 | rd << 8 | (m & 0xFF));
}
static void JIT_FUNC(jMovI)(int rd, uint32_t v) {
  if (jModImm(v) >= 0) jDpImm(D_ORR, 0, rd, 15, v); else jMov32(rd, v);
}
static void JIT_FUNC(jMov)(int rd, int rm) { jE16(0x4600 | (rd & 8) << 4 | rm << 3 | (rd & 7)); }
static void JIT_FUNC(jShift)(int rd, int rm, int type, int amt) { jDpReg(D_ORR, 0, rd, 15, rm, type, amt); }
static void JIT_FUNC(jCmpI)(int rn, uint32_t v) { if (rn < 8 && v < 256) jE16(0x2800 | rn << 8 | v); else jDpImm(D_SUB, 1, 15, rn, v); }
static void JIT_FUNC(jCmp)(int rn, int rm) { jDpReg(D_SUB, 1, 15, rn, rm, SH_LSL, 0); }
static void JIT_FUNC(jTstI)(int rn, uint32_t v) { jDpImm(D_AND, 1, 15, rn, v); }
static void JIT_FUNC(jAddw)(int rd, int rn, uint32_t v) {  // 0-4095, flags unchanged
  jE32(0xF200 | ((v >> 11) & 1) << 10 | rn, ((v >> 8) & 7) << 12 | rd << 8 | (v & 0xFF));
}
static void JIT_FUNC(jLd)(uint32_t op, int rt, int rn, uint32_t off) { jE32(op | rn, rt << 12 | off); }
static void JIT_FUNC(jLdR)(uint32_t op, int rt, int rn, int rm, int sh) { jE32(op | rn, rt << 12 | sh << 4 | rm); }
static void JIT_FUNC(jUxtb)(int rd, int rm) { jE32(0xFA5F, 0xF080 | rd << 8 | rm); }
static void JIT_FUNC(jUxth)(int rd, int rm) { jE32(0xFA1F, 0xF080 | rd << 8 | rm); }
static void JIT_FUNC(jBfi)(int rd, int rn, int lsb, int width) {
  jE32(0xF360 | rn, (lsb >> 2) << 12 | rd << 8 | (lsb & 3) << 6 | (lsb + width - 1));
}
static void JIT_FUNC(jIt)(int cond) { jE16(0xBF00 | cond << 4 | 8); }
static void JIT_FUNC(jPush01)(void) { jE32(0xE92D, 0x0003); }
static void JIT_FUNC(jPop01)(void) { jE32(0xE8BD, 0x0003); }
static void JIT_FUNC(jBl)(const uint16_t* to);

// A 32 bit branch at `at` to `to`: B<cond>.W (T3, +-1MB) or B.W (T4).
static void JIT_FUNC(jPatch)(uint16_t* at, const uint16_t* to, int cond) {
  const int32_t off = (int32_t)((const uint8_t*)to - ((const uint8_t*)at + 4));
  if (cond == C_AL) {
    const uint32_t s = (off >> 24) & 1, i1 = (off >> 23) & 1, i2 = (off >> 22) & 1;
    at[0] = (uint16_t)(0xF000 | s << 10 | ((off >> 12) & 0x3FF));
    at[1] = (uint16_t)(0x9000 | ((~(i1 ^ s)) & 1) << 13 | ((~(i2 ^ s)) & 1) << 11 | ((off >> 1) & 0x7FF));
  } else {
    at[0] = (uint16_t)(0xF000 | ((off >> 20) & 1) << 10 | cond << 6 | ((off >> 12) & 0x3F));
    at[1] = (uint16_t)(0x8000 | ((off >> 18) & 1) << 13 | ((off >> 19) & 1) << 11 | ((off >> 1) & 0x7FF));
  }
}
static uint16_t* JIT_FUNC(jBFwd)(void) { uint16_t* const at = jitP; jitP += 2; return at; }
static void JIT_FUNC(jB)(const uint16_t* to, int cond) { jPatch(jBFwd(), to, cond); }
static void JIT_FUNC(jBl)(const uint16_t* to) { uint16_t* const at = jBFwd(); jPatch(at, to, C_AL); at[1] |= 0x4000; }

// ---- The 6502's instructions: addressing mode, operation, cycles ----
enum { JM_NONE, JM_IMP, JM_ACC, JM_IMM, JM_ZP, JM_ZPX, JM_ZPY, JM_ABS, JM_ABX, JM_ABY, JM_IZX, JM_IZY, JM_REL, JM_IND };
enum { JO_ORA, JO_AND, JO_EOR, JO_ADC, JO_STA, JO_LDA, JO_CMP, JO_SBC,       // the ALU group's order (opcode bits 5-7)
       JO_ASL, JO_ROL, JO_LSR, JO_ROR, JO_DEC, JO_INC, JO_LDX, JO_LDY, JO_STX, JO_STY, JO_CPX, JO_CPY, JO_BIT,
       JO_LAX, JO_SAX, JO_BR, JO_JMP, JO_JSR, JO_RTS, JO_RTI, JO_PHP, JO_PLP, JO_PHA, JO_PLA,
       JO_CLC, JO_SEC, JO_CLI, JO_SEI, JO_CLV, JO_CLD, JO_SED, JO_TAX, JO_TAY, JO_TXA, JO_TYA, JO_TSX, JO_TXS,
       JO_INX, JO_INY, JO_DEX, JO_DEY, JO_NOP };
static uint8_t JIT_DATA(jitMode)[256];
static uint8_t JIT_DATA(jitOp)[256];
static uint8_t JIT_DATA(jitCyc)[256];  // as w65f_run() counts them (the extra cycles for a page crossed are added at run time)

static void JIT_FUNC(jDef)(uint32_t o, uint32_t m, uint32_t op, uint32_t cyc) {
  jitMode[o] = (uint8_t)m; jitOp[o] = (uint8_t)op; jitCyc[o] = (uint8_t)cyc;
}
static void JIT_FUNC(jitDefs)(void) {
  for (uint32_t g = 0; g < 8; g++) {  // ORA AND EOR ADC STA LDA CMP SBC
    const uint32_t o = g << 5, st = g == JO_STA;
    if (!st) jDef(o + 0x09, JM_IMM, g, 2);
    jDef(o + 0x05, JM_ZP, g, 3);   jDef(o + 0x15, JM_ZPX, g, 4); jDef(o + 0x0D, JM_ABS, g, 4);
    jDef(o + 0x1D, JM_ABX, g, st ? 5 : 4); jDef(o + 0x19, JM_ABY, g, st ? 5 : 4);
    jDef(o + 0x01, JM_IZX, g, 6);  jDef(o + 0x11, JM_IZY, g, st ? 6 : 5);
  }
  jDef(0xEB, JM_IMM, JO_SBC, 2);
  static const uint8_t JIT_CONST(rmw)[6] = { JO_ASL, JO_ROL, JO_LSR, JO_ROR, JO_DEC, JO_INC };
  static const uint8_t JIT_CONST(rmwBase)[6] = { 0x00, 0x20, 0x40, 0x60, 0xC0, 0xE0 };
  for (uint32_t i = 0; i < 6; i++) {
    const uint32_t o = rmwBase[i];
    jDef(o + 0x06, JM_ZP, rmw[i], 5); jDef(o + 0x16, JM_ZPX, rmw[i], 6);
    jDef(o + 0x0E, JM_ABS, rmw[i], 6); jDef(o + 0x1E, JM_ABX, rmw[i], 7);
    if (i < 4) jDef(o + 0x0A, JM_ACC, rmw[i], 2);
  }
  jDef(0xA2, JM_IMM, JO_LDX, 2); jDef(0xA6, JM_ZP, JO_LDX, 3); jDef(0xB6, JM_ZPY, JO_LDX, 4);
  jDef(0xAE, JM_ABS, JO_LDX, 4); jDef(0xBE, JM_ABY, JO_LDX, 4);
  jDef(0xA0, JM_IMM, JO_LDY, 2); jDef(0xA4, JM_ZP, JO_LDY, 3); jDef(0xB4, JM_ZPX, JO_LDY, 4);
  jDef(0xAC, JM_ABS, JO_LDY, 4); jDef(0xBC, JM_ABX, JO_LDY, 4);
  jDef(0x86, JM_ZP, JO_STX, 3); jDef(0x96, JM_ZPY, JO_STX, 4); jDef(0x8E, JM_ABS, JO_STX, 4);
  jDef(0x84, JM_ZP, JO_STY, 3); jDef(0x94, JM_ZPX, JO_STY, 4); jDef(0x8C, JM_ABS, JO_STY, 4);
  jDef(0xE0, JM_IMM, JO_CPX, 2); jDef(0xE4, JM_ZP, JO_CPX, 3); jDef(0xEC, JM_ABS, JO_CPX, 4);
  jDef(0xC0, JM_IMM, JO_CPY, 2); jDef(0xC4, JM_ZP, JO_CPY, 3); jDef(0xCC, JM_ABS, JO_CPY, 4);
  jDef(0x24, JM_ZP, JO_BIT, 3); jDef(0x2C, JM_ABS, JO_BIT, 4);
  jDef(0xA7, JM_ZP, JO_LAX, 3); jDef(0xB7, JM_ZPY, JO_LAX, 4); jDef(0xAF, JM_ABS, JO_LAX, 4);
  jDef(0xBF, JM_ABY, JO_LAX, 4); jDef(0xA3, JM_IZX, JO_LAX, 6); jDef(0xB3, JM_IZY, JO_LAX, 5);
  jDef(0x87, JM_ZP, JO_SAX, 3); jDef(0x97, JM_ZPY, JO_SAX, 4); jDef(0x8F, JM_ABS, JO_SAX, 4); jDef(0x83, JM_IZX, JO_SAX, 6);
  for (uint32_t i = 0; i < 8; i++) jDef(0x10 + (i << 5), JM_REL, JO_BR, 2);
  jDef(0x4C, JM_ABS, JO_JMP, 3); jDef(0x6C, JM_IND, JO_JMP, 5); jDef(0x20, JM_ABS, JO_JSR, 6);
  jDef(0x60, JM_IMP, JO_RTS, 6); jDef(0x40, JM_IMP, JO_RTI, 6);
  jDef(0x08, JM_IMP, JO_PHP, 3); jDef(0x28, JM_IMP, JO_PLP, 4); jDef(0x48, JM_IMP, JO_PHA, 3); jDef(0x68, JM_IMP, JO_PLA, 4);
  jDef(0x18, JM_IMP, JO_CLC, 2); jDef(0x38, JM_IMP, JO_SEC, 2); jDef(0x58, JM_IMP, JO_CLI, 2); jDef(0x78, JM_IMP, JO_SEI, 2);
  jDef(0xB8, JM_IMP, JO_CLV, 2); jDef(0xD8, JM_IMP, JO_CLD, 2); jDef(0xF8, JM_IMP, JO_SED, 2);
  jDef(0xAA, JM_IMP, JO_TAX, 2); jDef(0xA8, JM_IMP, JO_TAY, 2); jDef(0x8A, JM_IMP, JO_TXA, 2); jDef(0x98, JM_IMP, JO_TYA, 2);
  jDef(0xBA, JM_IMP, JO_TSX, 2); jDef(0x9A, JM_IMP, JO_TXS, 2);
  jDef(0xE8, JM_IMP, JO_INX, 2); jDef(0xC8, JM_IMP, JO_INY, 2); jDef(0xCA, JM_IMP, JO_DEX, 2); jDef(0x88, JM_IMP, JO_DEY, 2);
  jDef(0xEA, JM_IMP, JO_NOP, 2);
}
static uint32_t JIT_FUNC(jitLen)(uint32_t m) {
  return m <= JM_ACC ? 1 : (m >= JM_ABS && m <= JM_ABY) || m == JM_IND ? 3 : 2;
}
static bool JIT_FUNC(jitIsStore)(uint32_t op) { return op == JO_STA || op == JO_STX || op == JO_STY || op == JO_SAX; }
static bool JIT_FUNC(jitIsRmw)(uint32_t op) { return op >= JO_ASL && op <= JO_INC; }
// In a block with dyn operands, an operand read at run time: IMM, ABS, ABX, ABY (JMP's too, through the dispatcher:
// Armalyte's raster IRQ changes its JMP every other frame; not JSR's).
static bool JIT_FUNC(jitDynOp)(bool zp, uint32_t o) {
  const uint32_t m = jitMode[o], op = jitOp[o];
  return zp && (m == JM_IMM || m == JM_ABS || m == JM_ABX || m == JM_ABY) && op != JO_JSR;
}

// ---- State ----
static uint16_t* JIT_DATA(jitBlocks);            // the blocks start here, after the stubs
static uint16_t* JIT_DATA(jitDispatch);
static uint32_t* JIT_DATA(jitNoCell);           // a return cell that never matches
static uint16_t* JIT_DATA(jitExit)[JR_COUNT];
static uint32_t JIT_DATA(jitEnterT);
static uint32_t JIT_DATA(jitBudget);             // the batch's cycles so far = the context's cycles + jitBudget
static bool JIT_DATA(jitReady);
static uint32_t JIT_DATA(jitStatBlocks);
static uint32_t JIT_DATA(jitStatFlushes);
static uint32_t JIT_DATA(jitStatInterp);
static uint32_t JIT_DATA(jitStatMiss);
static uint32_t JIT_DATA(jitStatLinks);
static uint32_t JIT_DATA(jitStatBackoffs);
// Thrashing: the hot code is bigger than the cache (Armalyte's title screen: ~180KB of it), so it's translated
// again and again (there: a flush every ~310000 cycles). Two flushes less than JIT_THRASH cycles apart, with more
// than half of the blocks between them translated before in the last 16M cycles too (not just new code, as the
// KERNAL's boot): the interpreter runs for the next backoff's cycles (JIT_BACKOFF, doubled each time again, up to 8
// times).
#ifndef JIT_THRASH
#define JIT_THRASH   4000000u
#endif
#define JIT_BACKOFF 48000000u
static uint32_t JIT_DATA(jitClock);         // cycles run (jitRun()'s budgets)
static uint32_t JIT_DATA(jitFlushAt);
static uint32_t JIT_DATA(jitBackoffEnd);
static uint32_t JIT_DATA(jitBackoffLen);
static uint32_t JIT_DATA(jitQuickFlushes);
// Translating takes at most 1/JIT_DUTY of the time (a budget in microseconds, up to JIT_TOKENS_MAX, each translation
// taking what it took): a miss with none left runs in the interpreter (JIT_COLD_CYCLES) and comes back. So the CPU is
// never stalled for long (a burst of translations after a flush: Armalyte's title screen, raster IRQs late, its
// anti-tamper check wiping the game).
#define JIT_DUTY         8
#define JIT_TOKENS_MAX  20
#define JIT_COLD_CYCLES 32
static int32_t JIT_DATA(jitTokens);
static uint32_t JIT_DATA(jitTokensAt);
static uint32_t JIT_DATA(jitStatDeferred);
static uint32_t JIT_DATA(jitStatTransMax);  // the longest translation (us)
static volatile uint32_t JIT_DATA(jitStatTransMaxPc);     // its PC
static volatile uint32_t JIT_DATA(jitStatTransMaxBytes);  // its code (bytes)
static volatile uint32_t JIT_DATA(jitStatTransSlow);      // translations over 50us
static volatile uint32_t JIT_DATA(jitStatTrans);          // translations (timed)
static uint32_t JIT_DATA(jitStatFlushMax);       // the longest flush (us)
static uint32_t JIT_DATA(jitSeen)[128];  // PCs translated since jitSeenAt (a hash, 4096 bits)
static uint32_t JIT_DATA(jitSeenAt);
static uint32_t JIT_DATA(jitGenBlocks);  // since the flush: blocks translated, ones seen before
static uint32_t JIT_DATA(jitGenAgain);
static void JIT_FUNC(jitGenNote)(uint32_t pc) {
  const uint32_t h = (pc * 0x9E3779B1u) >> 20, bit = 1u << (h & 31);
  jitGenBlocks++;
  if (jitSeen[h >> 5] & bit) jitGenAgain++;
  jitSeen[h >> 5] |= bit;
}

// Blocks that went out of date (their bytes changed), by PC: twice, and they're translated with their operands read
// at run time (self modifying code nearly always changes operands: an immediate, an address).
static uint32_t JIT_DATA(jitSmcTab)[256];  // PC | count << 16
static uint32_t JIT_FUNC(jitSmcCount)(uint32_t pc) {
  const uint32_t e = jitSmcTab[(pc ^ (pc >> 8)) & 255];
  return (e & 0xFFFF) == pc ? e >> 16 : 0;
}
static void JIT_FUNC(jitSmcSeen)(uint32_t pc) {
  uint32_t* const e = &jitSmcTab[(pc ^ (pc >> 8)) & 255];
  const uint32_t n = (*e & 0xFFFF) == pc ? (*e >> 16) + 1 : 1;
  *e = pc | (n < 0xFFFF ? n : 0xFFFF) << 16;
}

// Links waiting for their target block: a B.W at site (to the dispatcher for now) to the block at key / pc.
typedef struct { uint16_t* site; uint32_t key; uint16_t pc; bool cell; } jitLink;  // cell: a return cell's word, not a B.W
#define JIT_MAX_LINKS 128
static jitLink JIT_DATA(jitLinks)[JIT_MAX_LINKS];
static uint32_t JIT_DATA(jitNLinks);
static uint16_t* JIT_FUNC(jitHostCode)(uint32_t t) {  // generated code's address to the host's
  return (uint16_t*)((uint8_t*)JIT_CODE_HOST + (t - JIT_TA(JIT_CODE_HOST)));
}

// The block being translated, and its cold paths (after its code: they branch back)
enum { CK_INTERP, CK_STOP, CK_TAKEN, CK_RD, CK_WR, CK_RMW };
enum { WM_PLAIN, WM_KEEP, WM_STOP };  // a write: nothing after, keep r0/r1 (RMW), the batch ends after an I/O write
typedef struct {
  uint16_t* from[2];
  uint16_t* back;
  int32_t addr;          // CK_RD: a constant address (else it's in r0)
  uint16_t pc, cyc;      // CK_INTERP/TAKEN/STOP: the PC to go to, the cycles to add; CK_RD/WR: the cycles not in r10 yet
  uint16_t pc2, cyc2;    // CK_WR, WM_STOP: the next PC, and the cycles to add, if the write ends the batch
  uint8_t kind, cond, cond2, wm, rv;  // rv: CK_WR's value register, CK_RMW's operation
} jitCold;
#define JIT_MAX_COLD (JIT_MAX_INS * 3)  // (a block ends early if it would need more)
// A block also ends early when its code passes JIT_MAX_CODE bytes (its cold paths ~24 each): translating one takes
// ~1us for 24 bytes of code, and Armalyte's anti-tamper check fails if its raster IRQ is ~80us late (a 2.8KB block
// took 117us).
#define JIT_MAX_CODE 768
// Room left for a block at its translation, or the cache is flushed first (a block is ~2.3KB at most: 768 bytes of
// code and the instruction after, up to 32 cold paths, the linked entry; the host test checks).
#define JIT_MARGIN 3072
typedef struct {
  const uint8_t* page;
  uint32_t pc[JIT_MAX_INS + 1];   // not wrapped at $FFFF (a MOVW of one does that)
  uint32_t n, end, pend, ncold;  // pend: cycles not added to r10 yet
  bool inRam, interpEnd;
  bool zp;    // in page 0 (BASIC's CHRGET, which changes its LDA's address)
  bool dynOps;  // operands are read at run time (dyn): page 0, or a block in RAM that keeps changing (jitSmcTab)
  bool dyn;   // the instruction being translated reads its operand (IMM, ABS, ABX, ABY) at run time
  uint16_t* cellFix;  // a JSR's MOVW/MOVT of its return cell's address (emitted after the block), or null
  uint32_t cellR;     // and the address it returns to
  uint16_t* stale[JIT_MAX_INS * 3 + 4];  // the entry check's branches (to its bytes changed)
  jitCold cold[JIT_MAX_COLD];
} jitBlock;
static jitBlock JIT_DATA(jb);
// End the block before the next instruction? (cold paths nearly all used, or its code at JIT_MAX_CODE)
static bool JIT_FUNC(jitBlockFull)(const uint16_t* code) {
  return jb.ncold > JIT_MAX_COLD - 8 || (uint32_t)((const uint8_t*)jitP - (const uint8_t*)code) + 24 * jb.ncold > JIT_MAX_CODE;
}
static int32_t JIT_DATA(jitWrOff);  // wrPage - rdPage if up to 4095 - 255 (wrPage is then lr + it), else -1

// The helpers' stubs (BL to one: it calls the C function, sets lr to rdPage again, returns)
static uint16_t* JIT_DATA(jitStubRd);
static uint16_t* JIT_DATA(jitStubWr);
static uint16_t* JIT_DATA(jitStubJmpInd);
static uint16_t* JIT_DATA(jitStubJsr);  // JSR's pushes and return cell, shared (BL: r0 = its PC, r3 = the cell)
static uint16_t* JIT_DATA(jitStubRts);  // RTS, shared (B: the cycles added)
static uint16_t* JIT_FUNC(jitEmitHelperStub)(uint32_t t) {
  uint16_t* const at = jitP;
  jE16(0xB500);            // push {lr}
  jMov32(R12, t);
  jE16(0x47E0);            // blx r12
  jE32(0xF85D, 0xCB04);    // pop {r12} (ldr r12, [sp], #4)
  jMov32(LR, JIT_RDPAGE_T);
  jE16(0x4760);            // bx r12
  return at;
}
// rd = wrPage[page] (a constant page), wrPage[rp] (a register)
static void JIT_FUNC(jitWrPageC)(int rd, uint32_t page) {
  if (jitWrOff >= 0) { jLd(LDRB_I, rd, LR, (uint32_t)jitWrOff + page); return; }
  jMov32(rd, JIT_WRPAGE_T + page); jLd(LDRB_I, rd, rd, 0);
}
static void JIT_FUNC(jitWrPageR)(int rd, int rp) {
  if (jitWrOff >= 0) jAddw(rd, LR, (uint32_t)jitWrOff); else jMov32(rd, JIT_WRPAGE_T);
  jLdR(LDRB_R, rd, rd, rp, 0);
}

static jitCold* JIT_FUNC(jitColdNew)(int kind, int cond) {
  jitCold* const k = &jb.cold[jb.ncold++];
  k->kind = (uint8_t)kind; k->cond = (uint8_t)cond; k->cond2 = 0; k->from[0] = jBFwd(); k->from[1] = 0; k->back = 0;
  k->addr = -1; k->pc = k->cyc = k->pc2 = k->cyc2 = 0; k->wm = 0;
  return k;
}
static void JIT_FUNC(jitInterpIf)(int cond, uint32_t k) {  // to the interpreter for instruction k
  jitCold* const c = jitColdNew(CK_INTERP, cond);
  c->pc = (uint16_t)jb.pc[k]; c->cyc = (uint16_t)jb.pend;
}
static void JIT_FUNC(jitFlushCyc)(void) { if (jb.pend) jAddw(RCYC, RCYC, jb.pend); jb.pend = 0; }
static uint32_t* JIT_FUNC(jitFind)(uint32_t key, uint32_t pc);
// To PC t, adding cyc cycles: to its block's linked entry (now, or when it's translated), else (and for pages 0 and
// 1) the dispatcher. r0 = t, the flags from adding the cycles (N: the budget isn't used up).
#define JIT_PRE 52  // a block's linked entry, before its entry: bytes
static void JIT_FUNC(jitChainTo)(uint32_t t, uint32_t cyc) {
  t &= 0xFFFF;
  const uint8_t* const tp = (t >> 8) != 1 && t >= 2 && t != 0xE444 ? JIT_PAGE_HOST(t >> 8) : 0;
  if (!tp) { if (cyc) jAddw(RCYC, RCYC, cyc); jMovw(R0, t); jB(jitDispatch, C_AL); return; }
  if (cyc) jDpImm(D_ADD, 1, RCYC, RCYC, cyc); else jCmpI(RCYC, 0);
  jMovw(R0, t);
  const uint32_t key = JIT_TA(tp + (t & 0xFF));
  const uint32_t* const e = jitFind(key, t);
  if (e) { jB(jitHostCode(e[2] & ~1u) - JIT_PRE / 2, C_AL); jitStatLinks++; return; }
  uint16_t* const at = jBFwd();
  jPatch(at, jitDispatch, C_AL);
  if (jitNLinks < JIT_MAX_LINKS) { jitLink* const l = &jitLinks[jitNLinks++]; l->site = at; l->key = key; l->pc = (uint16_t)t; l->cell = false; }
}
// A return cell at c for PC t: {its block's linked entry (now, or when it's translated) or the dispatcher, t}.
static void JIT_FUNC(jitCell)(uint32_t* c, uint32_t t) {
  t &= 0xFFFF;
  c[0] = JIT_TA(jitDispatch) | 1; c[1] = t;
  const uint8_t* const tp = (t >> 8) != 1 && t >= 2 && t != 0xE444 ? JIT_PAGE_HOST(t >> 8) : 0;
  if (!tp) return;
  const uint32_t key = JIT_TA(tp + (t & 0xFF));
  const uint32_t* const e = jitFind(key, t);
  if (e) { c[0] = JIT_TA(jitHostCode(e[2] & ~1u) - JIT_PRE / 2) | 1; return; }
  if (jitNLinks < JIT_MAX_LINKS) {
    jitLink* const l = &jitLinks[jitNLinks++]; l->site = (uint16_t*)c; l->key = key; l->pc = (uint16_t)t; l->cell = true;
  }
}
// A block's linked entry: r0 = its PC, N clear if the budget is used up. To the dispatcher then, or if an interrupt
// line is LOW or its page is mapped differently; else r2 = its first byte (the entry's check), on to the entry.
static void JIT_FUNC(jitLinkedEntry)(uint32_t pc, const uint8_t* page) {
  jB(jitDispatch, C_PL);
  jMov32F(R1, JIT_LINES_T);
  jLd(LDR_I, R1, R1, 0);
  jDpImm(D_AND, 0, R1, R1, JIT_IRQ_BIT | JIT_NMI_BIT);
  jDpImm(D_SUB, 1, 15, R1, JIT_IRQ_BIT | JIT_NMI_BIT);  // (a fixed size)
  jB(jitDispatch, C_NE);
  jLd(LDR_I, R1, LR, (pc >> 8) * 4);
  jMov32F(R3, JIT_TA(page));
  jCmp(R1, R3);
  jB(jitDispatch, C_NE);
  jAddw(R2, R1, pc & 0xFF);
}
static void JIT_FUNC(jitExitTo)(uint32_t pc) { const uint32_t c = jb.pend; jb.pend = 0; jitChainTo(pc, c); }

// ---- Generated code: reads and writes ----
static uint32_t JIT_FUNC(jitHRd)(uint32_t a, uint32_t cyc, uint32_t u) { (void)u; return JIT_RD(a, cyc + jitBudget); }
static uint32_t JIT_FUNC(jitHWr)(uint32_t a, uint32_t v, uint32_t cyc) { return JIT_WR(a, v, cyc + jitBudget); }
static uint32_t JIT_FUNC(jitHJmpInd)(uint32_t ea, uint32_t cyc, uint32_t u) {  // JMP ($xxFF) wraps in its page
  (void)u;
  const uint32_t lo = JIT_RD(ea, cyc + jitBudget);
  return lo | (uint32_t)JIT_RD((ea & 0xFF00) | ((ea + 1) & 0xFF), cyc + jitBudget) << 8;
}

// r0 = the byte at a constant address.
static void JIT_FUNC(jitRdConst)(uint32_t a) {
  if (a < 2) { jMovw(R0, a); jAddw(R1, RCYC, jb.pend); jBl(jitStubRd); return; }
  if (a < 0x1000) { jLd(LDRB_I, R0, RRAM, a); return; }  // pages 0-$0F are always RAM (buildMap())
  jLd(LDR_I, R1, LR, (a >> 8) * 4);
  jCmpI(R1, 0);
  jitCold* const k = jitColdNew(CK_RD, C_EQ);
  jLd(LDRB_I, R0, R1, a & 0xFF);
  k->addr = (int32_t)a; k->cyc = (uint16_t)jb.pend; k->back = jitP;
}
// r0 = the byte at the address in r0. page0: it's in page 0 (ZRD()); low2: it can be $00/$01.
static void JIT_FUNC(jitRdR0)(bool page0, bool low2) {
  jitCold* k;
  if (page0) {
    jCmpI(R0, 2);
    k = jitColdNew(CK_RD, C_CC);
    jLdR(LDRB_R, R0, RRAM, R0, 0);
  } else {
    jShift(R1, R0, SH_LSR, 8);
    jLdR(LDR_R, R2, LR, R1, 2);
    jCmpI(R2, 0);
    k = jitColdNew(CK_RD, C_EQ);
    if (low2) { jCmpI(R0, 2); k->cond2 = C_CC; k->from[1] = jBFwd(); }
    jUxtb(R1, R0);
    jLdR(LDRB_R, R0, R2, R1, 0);
  }
  k->cyc = (uint16_t)jb.pend; k->back = jitP;
}
// Write rv to the address ca (a constant, 2-$FFFF) or else in r0 (instruction k). page: its page if known, else
// -1. low2: it can be $00/$01. Uses r2 r3 (and r0 r1 on the slow path: the address, the value).
static void JIT_FUNC(jitWrite)(int page, bool low2, int wm, uint32_t k, int rv, int32_t ca) {
  if (ca >= 0 && ca < 2) { jMovw(R0, (uint32_t)ca); ca = -1; }
  if (page >= 0) jitWrPageC(R3, (uint32_t)page);
  else { jShift(R2, R0, SH_LSR, 8); jitWrPageR(R3, R2); }
  jCmpI(R3, JIT_WR_CACHE);
  jitCold* const c = jitColdNew(CK_WR, C_NE);
  if (low2 && ca < 0) { jCmpI(R0, 2); c->cond2 = C_CC; c->from[1] = jBFwd(); }
  c->addr = ca;  // the slow path sets r0
  if (ca >= 0 && ca < 0x1000) jLd(STRB_I, rv, RRAM, (uint32_t)ca);
  else { if (ca >= 0) jMovw(R0, (uint32_t)ca); jLdR(STRB_R, rv, RRAM, R0, 0); }
  c->rv = (uint8_t)rv;
  c->back = jitP; c->wm = (uint8_t)wm; c->cyc = (uint16_t)jb.pend;
  c->pc2 = (uint16_t)jb.pc[k + 1]; c->cyc2 = (uint16_t)(jb.pend + jitCyc[jb.page[jb.pc[k] & 0xFF]]);
}
// A store with its address in r0 (not constant) that could reach a later instruction of this block: the
// interpreter runs it (the block after it is checked on entry). Uses r2.
static void JIT_FUNC(jitSmcCheck)(uint32_t k) {
  const uint32_t lo = jb.pc[k + 1], len = jb.end - lo;
  if (!jb.inRam || !len) return;
  jMovw(R2, lo);
  jDpReg(D_SUB, 0, R2, R0, R2, SH_LSL, 0);
  jCmpI(R2, len);
  jitInterpIf(C_CC, k);
}

// rd = instruction k's operand (byte or halfword, from RAM: dyn)
static void JIT_FUNC(jitLdOperand)(uint32_t k, int rd, bool half) {
  const uint32_t a = (jb.pc[k] + 1) & 0xFFFF;
  if (a < 0x1000) { jLd(half ? LDRH_I : LDRB_I, rd, RRAM, a); return; }
  jMovw(rd, a);
  jLdR(half ? LDRH_R : LDRB_R, rd, RRAM, rd, 0);
}
// The effective address of instruction k (a: its operand). Returns it if constant (r0 not set), else -1 with it
// in r0. read: add the cycle for a page crossed (indexed reads), as w65f_run() before the read.
static int32_t JIT_FUNC(jitEA)(uint32_t k, uint32_t m, uint32_t a, bool read) {
  if (jb.dyn) {  // ABS ABX ABY: the operand from RAM (unaligned LDRH)
    jitLdOperand(k, R0, true);  // (unaligned LDRH)
    if (m == JM_ABS) return -1;
    const int ri = m == JM_ABX ? RX : RY;
    if (read) {
      jUxtb(R1, R0);
      jDpReg(D_ADD, 0, R1, R1, ri, SH_LSL, 0);
      jDpReg(D_ADD, 0, RCYC, RCYC, R1, SH_LSR, 8);
    }
    jDpReg(D_ADD, 0, R0, R0, ri, SH_LSL, 0);
    jUxth(R0, R0);
    return -1;
  }
  switch (m) {
    case JM_ZP: case JM_ABS: return (int32_t)a;
    case JM_ZPX: case JM_ZPY:
      jDpImm(D_ADD, 0, R0, m == JM_ZPX ? RX : RY, a);
      jUxtb(R0, R0);
      return -1;
    case JM_ABX: case JM_ABY: {
      const int ri = m == JM_ABX ? RX : RY;
      if (read && (a & 0xFF)) {  // + ((base & $FF) + index) >> 8
        jDpImm(D_ADD, 0, R1, ri, a & 0xFF);
        jDpReg(D_ADD, 0, RCYC, RCYC, R1, SH_LSR, 8);
      }
      jMovw(R0, a);
      jDpReg(D_ADD, 0, R0, R0, ri, SH_LSL, 0);
      jUxth(R0, R0);
      return -1;
    }
    case JM_IZX:  // the pointer at (a + X) & $FF; at $00/$01/$FF (the 6510 port): the interpreter
      jDpImm(D_ADD, 0, R0, RX, a);
      jUxtb(R0, R0);
      jDpImm(D_SUB, 0, R1, R0, 2);
      jCmpI(R1, 0xFD);
      jitInterpIf(C_CS, k);
      jDpReg(D_ADD, 0, R1, RRAM, R0, SH_LSL, 0);
      jLd(LDRB_I, R0, R1, 0);
      jLd(LDRB_I, R1, R1, 1);
      jDpReg(D_ORR, 0, R0, R0, R1, SH_LSL, 8);
      return -1;
    case JM_IZY:  // a is 2-$FE (jitAlwaysInterp())
      jLd(LDRB_I, R0, RRAM, a);
      jLd(LDRB_I, R1, RRAM, a + 1);
      if (read) {
        jDpReg(D_ADD, 0, R2, R0, RY, SH_LSL, 0);
        jDpReg(D_ADD, 0, RCYC, RCYC, R2, SH_LSR, 8);
      }
      jDpReg(D_ORR, 0, R0, R0, R1, SH_LSL, 8);
      jDpReg(D_ADD, 0, R0, R0, RY, SH_LSL, 0);
      jUxth(R0, R0);
      return -1;
  }
  return -1;
}
// Can an address of mode m (operand a) be $00/$01?
static bool JIT_FUNC(jitLow2)(uint32_t m, uint32_t a) {
  if (jb.dyn) return true;
  if (m == JM_ABX || m == JM_ABY) return a < 2 || a > 0xFF00;
  if (m == JM_ZP || m == JM_ABS) return a < 2;
  return true;
}
// r0 = the operand of read instruction k.
static void JIT_FUNC(jitOperand)(uint32_t k, uint32_t m, uint32_t a) {
  if (m == JM_IMM) { if (jb.dyn) jitLdOperand(k, R0, false); else jMovI(R0, a); return; }
  const int32_t ea = jitEA(k, m, a, true);
  if (ea >= 0) jitRdConst((uint32_t)ea);
  else jitRdR0(m == JM_ZPX || m == JM_ZPY, jitLow2(m, a));
}

// Flags: NZ as w65f_run()'s nz, P's C (bit 0) and V (bit 6).
static void JIT_FUNC(jitShiftOp)(uint32_t op, int r) {  // ASL LSR ROL ROR INC DEC on r
  switch (op) {
    case JO_ASL: jShift(R2, r, SH_LSR, 7); jBfi(RP, R2, 0, 1); jShift(r, r, SH_LSL, 1); jUxtb(r, r); break;
    case JO_LSR: jBfi(RP, r, 0, 1); jShift(r, r, SH_LSR, 1); break;
    case JO_ROL: jDpImm(D_AND, 0, R2, RP, 1); jShift(R3, r, SH_LSR, 7); jBfi(RP, R3, 0, 1);
                 jDpReg(D_ORR, 0, r, R2, r, SH_LSL, 1); jUxtb(r, r); break;
    case JO_ROR: jDpImm(D_AND, 0, R2, RP, 1); jBfi(RP, r, 0, 1); jShift(r, r, SH_LSR, 1);
                 jDpReg(D_ORR, 0, r, r, R2, SH_LSL, 7); break;
    case JO_INC: jDpImm(D_ADD, 0, r, r, 1); jUxtb(r, r); break;
    case JO_DEC: jDpImm(D_SUB, 0, r, r, 1); jUxtb(r, r); break;
  }
  jMov(RNZ, r);
}
static void JIT_FUNC(jitAdc)(void) {  // A + r0 + C (binary)
  jDpImm(D_AND, 0, R2, RP, 1);
  jDpReg(D_ADD, 0, R3, RA, R0, SH_LSL, 0);
  jDpReg(D_ADD, 0, R3, R3, R2, SH_LSL, 0);           // r = A + m + c
  jDpReg(D_EOR, 0, R2, RA, R0, SH_LSL, 0);           // A ^ m
  jDpReg(D_EOR, 0, R12, RA, R3, SH_LSL, 0);          // A ^ r
  jDpReg(D_BIC, 0, R12, R12, R2, SH_LSL, 0);         // V: bit 7 of (A ^ r) & ~(A ^ m)
  jDpImm(D_BIC, 0, RP, RP, 0x41);
  jDpReg(D_ORR, 0, RP, RP, R3, SH_LSR, 8);           // C
  jDpImm(D_AND, 0, R12, R12, 0x80);
  jDpReg(D_ORR, 0, RP, RP, R12, SH_LSR, 1);          // V
  jUxtb(RA, R3);
  jMov(RNZ, RA);
}
static void JIT_FUNC(jitCmp)(int r) {  // r - r0: C = no borrow
  jDpReg(D_SUB, 1, R3, r, R0, SH_LSL, 0);
  jDpImm(D_BIC, 0, RP, RP, 1);
  jDpImm(D_ADC, 0, RP, RP, 0);
  jUxtb(RNZ, R3);
}
static void JIT_FUNC(jitPackP)(int rd) {  // PACK_P() | $30
  jDpImm(D_BIC, 0, rd, RP, 0x82);
  jTstI(RNZ, 0x180); jIt(C_NE); jDpImm(D_ORR, 0, rd, rd, 0x80);
  jTstI(RNZ, 0xFF); jIt(C_EQ); jDpImm(D_ORR, 0, rd, rd, 0x02);
  jDpImm(D_ORR, 0, rd, rd, 0x30);
}
static void JIT_FUNC(jitUnpackP)(int r) {  // UNPACK_P(r)
  jDpImm(D_ORR, 0, RP, r, 0x30);
  jShift(RNZ, r, SH_LSL, 1);
  jDpImm(D_AND, 0, RNZ, RNZ, 0x100);
  jTstI(r, 0x02); jIt(C_EQ); jDpImm(D_ORR, 0, RNZ, RNZ, 1);
}
// Instruction k pushes: the stack page must be plain RAM (else the interpreter runs it: it's mirrored for the VIC-II).
static void JIT_FUNC(jitStackCheck)(uint32_t k) {
  jitWrPageC(R3, 1);
  jCmpI(R3, JIT_WR_CACHE);
  jitInterpIf(C_NE, k);
}
static void JIT_FUNC(jitPush)(int r) {  // PUSH(r) (after jitStackCheck())
  jDpReg(D_ADD, 0, R2, RRAM, RS, SH_LSL, 0);
  jLd(STRB_I, r, R2, 0x100);
  jDpImm(D_SUB, 0, RS, RS, 1);
  jUxtb(RS, RS);
}
static void JIT_FUNC(jitPop)(int rd) {  // rd = POP()
  jDpImm(D_ADD, 0, RS, RS, 1);
  jUxtb(RS, RS);
  jDpReg(D_ADD, 0, R2, RRAM, RS, SH_LSL, 0);
  jLd(LDRB_I, rd, R2, 0x100);
}

// Instruction k. Returns true if it ended the block (it went to the dispatcher).
static bool JIT_FUNC(jitIns)(uint32_t k, const uint8_t* b) {
  const uint32_t o = b[0], m = jitMode[o], op = jitOp[o], len = jitLen(m);
  const uint32_t a = len == 1 ? 0 : len == 2 ? b[1] : (uint32_t)(b[1] | b[2] << 8);
  const uint32_t next = jb.pc[k] + len;
#ifdef JIT_HOST_TEST
  jitCovered[o]++;
#endif
  jb.dyn = jitDynOp(jb.dynOps, o);
  switch (op) {
    case JO_ORA: case JO_AND: case JO_EOR: case JO_LDA: case JO_LDX: case JO_LDY: case JO_LAX:
    case JO_CMP: case JO_CPX: case JO_CPY: case JO_BIT:
      jitOperand(k, m, a);
      switch (op) {
        case JO_ORA: jDpReg(D_ORR, 0, RA, RA, R0, SH_LSL, 0); jMov(RNZ, RA); break;
        case JO_AND: jDpReg(D_AND, 0, RA, RA, R0, SH_LSL, 0); jMov(RNZ, RA); break;
        case JO_EOR: jDpReg(D_EOR, 0, RA, RA, R0, SH_LSL, 0); jMov(RNZ, RA); break;
        case JO_LDA: jMov(RA, R0); jMov(RNZ, R0); break;
        case JO_LDX: jMov(RX, R0); jMov(RNZ, R0); break;
        case JO_LDY: jMov(RY, R0); jMov(RNZ, R0); break;
        case JO_LAX: jMov(RA, R0); jMov(RX, R0); jMov(RNZ, R0); break;
        case JO_CMP: jitCmp(RA); break;
        case JO_CPX: jitCmp(RX); break;
        case JO_CPY: jitCmp(RY); break;
        case JO_BIT:  // nz = (A & m) | (m & $80) << 1; V = m's bit 6
          jDpReg(D_AND, 0, RNZ, RA, R0, SH_LSL, 0);
          jDpImm(D_AND, 0, R1, R0, 0x80);
          jDpReg(D_ORR, 0, RNZ, RNZ, R1, SH_LSL, 1);
          jShift(R1, R0, SH_LSR, 6);
          jBfi(RP, R1, 6, 1);
          break;
      }
      break;
    case JO_ADC: case JO_SBC:
      jTstI(RP, 0x08);  // decimal mode: the full core (via the interpreter)
      jitInterpIf(C_NE, k);
      jitOperand(k, m, a);
      if (op == JO_SBC) jDpImm(D_EOR, 0, R0, R0, 0xFF);
      jitAdc();
      break;
    case JO_STA: case JO_STX: case JO_STY: case JO_SAX: {
      const int32_t ea = jitEA(k, m, a, false);
      if (ea < 0) jitSmcCheck(k);
      if (op == JO_SAX) jDpReg(D_AND, 0, R1, RA, RX, SH_LSL, 0);
      jitWrite(ea >= 0 ? (int)((uint32_t)ea >> 8) : m == JM_ZPX || m == JM_ZPY ? 0 : -1, jitLow2(m, a), WM_STOP, k,
               op == JO_STA ? RA : op == JO_STX ? RX : op == JO_STY ? RY : R1, ea);
      break;
    }
    case JO_ASL: case JO_ROL: case JO_LSR: case JO_ROR: case JO_INC: case JO_DEC: {
      if (m == JM_ACC) { jitShiftOp(op, RA); break; }
      // A read-modify-write of I/O, $00/$01 or an unmapped page goes to the full core (f_slowRMW()).
      const int32_t ea = jitEA(k, m, a, false);
      if (ea >= 0x1000) {
        jLd(LDR_I, R2, LR, ((uint32_t)ea >> 8) * 4);
        jCmpI(R2, 0);
        jitInterpIf(C_EQ, k);
        jitWrPageC(R3, (uint32_t)ea >> 8);
        jCmpI(R3, JIT_WR_SLOW);
        jitInterpIf(C_EQ, k);
        jLd(LDRB_I, R1, R2, (uint32_t)ea & 0xFF);
        jMovw(R0, (uint32_t)ea);
      } else if (ea >= 0) {  // pages 0-$0F (not $00/$01: jitAlwaysInterp())
        jLd(LDRB_I, R1, RRAM, (uint32_t)ea);
        jMovw(R0, (uint32_t)ea);
      } else if (m == JM_ZPX) {
        if (jb.zp) jitSmcCheck(k);
        jCmpI(R0, 2);
        jitInterpIf(C_CC, k);
        jLdR(LDRB_R, R1, RRAM, R0, 0);
      } else {  // ABX
        jitSmcCheck(k);
        if (jitLow2(m, a)) { jCmpI(R0, 2); jitInterpIf(C_CC, k); }
        jShift(R1, R0, SH_LSR, 8);
        jLdR(LDR_R, R2, LR, R1, 2);
        jCmpI(R2, 0);
        jitInterpIf(C_EQ, k);
        jitWrPageR(R3, R1);
        jCmpI(R3, JIT_WR_SLOW);
        jitInterpIf(C_EQ, k);
        jUxtb(R1, R0);
        jLdR(LDRB_R, R1, R2, R1, 0);
      }
      // Plain RAM: just the new value. Else (mirrored) the slow path writes the old value first, as the 6502.
      const int page = ea >= 0 ? (int)((uint32_t)ea >> 8) : m == JM_ZPX ? 0 : -1;
      if (page >= 0) jitWrPageC(R3, (uint32_t)page);
      else { jShift(R2, R0, SH_LSR, 8); jitWrPageR(R3, R2); }
      jCmpI(R3, JIT_WR_CACHE);
      jitCold* const c = jitColdNew(CK_RMW, C_NE);
      c->cyc = (uint16_t)jb.pend; c->rv = (uint8_t)op;
      jitShiftOp(op, R1);
      jLdR(STRB_R, R1, RRAM, R0, 0);
      c->back = jitP;
      break;
    }
    case JO_BR: {
      const uint32_t t = (uint16_t)(next + (int8_t)a);
      const uint32_t cc = o >> 6, set = (o >> 5) & 1;  // the flag: N V C Z; branch if it is set
      if (cc == 0) jTstI(RNZ, 0x180);
      else if (cc == 1) jTstI(RP, 0x40);
      else if (cc == 2) jTstI(RP, 0x01);
      else jTstI(RNZ, 0xFF);                           // Z is set if nz's low byte is 0
      const int cond = cc == 3 ? (set ? C_EQ : C_NE) : (set ? C_NE : C_EQ);
      jitCold* const c = jitColdNew(CK_TAKEN, cond);
      c->pc = (uint16_t)t;
      c->cyc = (uint16_t)(jb.pend + 3 + (((t ^ (uint16_t)next) >> 8) ? 1 : 0));
      jb.pend += 2;
      return false;
    }
    case JO_JMP:
      if (m == JM_ABS && jb.dyn) {  // its target read at run time
        jitLdOperand(k, R0, true);
        jb.pend += 3; jitFlushCyc(); jB(jitDispatch, C_AL);
        return true;
      }
      if (m == JM_ABS) { jb.pend += 3; jitExitTo(a); return true; }
      jMovw(R0, a); jAddw(R1, RCYC, jb.pend); jBl(jitStubJmpInd);
      jb.pend += 5; jitFlushCyc(); jB(jitDispatch, C_AL);
      return true;
    case JO_JSR: {
      const uint32_t r = jb.pc[k] + 2;
      // The return cell (after the block), by S: RTS checks it to go straight back
      jitFlushCyc();
      jMovw(R0, jb.pc[k]);
      jb.cellFix = jitP; jMov32F(R3, 0); jb.cellR = r + 1;
      jBl(jitStubJsr);
      jb.pend += 6; jitExitTo(a);
      return true;
    }
    case JO_RTS:  // jitStubRts
      jb.pend += 6; jitFlushCyc();
      jB(jitStubRts, C_AL);
      return true;
    case JO_RTI:
      jitPop(R1); jitUnpackP(R1);
      jitPop(R0); jitPop(R1);
      jDpReg(D_ORR, 0, R0, R0, R1, SH_LSL, 8);
      jb.pend += 6; jitFlushCyc(); jB(jitDispatch, C_AL);
      return true;
    case JO_PHA: jitStackCheck(k); jitPush(RA); break;
    case JO_PHP: jitStackCheck(k); jitPackP(R1); jitPush(R1); break;
    case JO_PLA: jitPop(RA); jMov(RNZ, RA); break;
    case JO_PLP: jitPop(R1); jitUnpackP(R1); jb.pend += 4; jitExitTo(next); return true;
    case JO_CLC: jDpImm(D_BIC, 0, RP, RP, 0x01); break;
    case JO_SEC: jDpImm(D_ORR, 0, RP, RP, 0x01); break;
    case JO_CLI: jDpImm(D_BIC, 0, RP, RP, 0x04); jb.pend += 2; jitExitTo(next); return true;
    case JO_SEI: jDpImm(D_ORR, 0, RP, RP, 0x04); break;
    case JO_CLV: jDpImm(D_BIC, 0, RP, RP, 0x40); break;
    case JO_CLD: jDpImm(D_BIC, 0, RP, RP, 0x08); break;
    case JO_SED: jDpImm(D_ORR, 0, RP, RP, 0x08); break;
    case JO_TAX: jMov(RX, RA); jMov(RNZ, RA); break;
    case JO_TAY: jMov(RY, RA); jMov(RNZ, RA); break;
    case JO_TXA: jMov(RA, RX); jMov(RNZ, RX); break;
    case JO_TYA: jMov(RA, RY); jMov(RNZ, RY); break;
    case JO_TSX: jMov(RX, RS); jMov(RNZ, RS); break;
    case JO_TXS: jMov(RS, RX); break;
    case JO_INX: jitShiftOp(JO_INC, RX); break;
    case JO_INY: jitShiftOp(JO_INC, RY); break;
    case JO_DEX: jitShiftOp(JO_DEC, RX); break;
    case JO_DEY: jitShiftOp(JO_DEC, RY); break;
    case JO_NOP: break;
  }
  jb.pend += jitCyc[o];
  return false;
}

// Instructions the generated code never runs, decided from their bytes.
static bool JIT_FUNC(jitAlwaysInterp)(const uint8_t* b) {
  const uint32_t o = b[0], m = jitMode[o], op = jitOp[o];
  if (m == JM_NONE) return true;
  if (m == JM_IZY && (b[1] < 2 || b[1] == 0xFF)) return true;          // the pointer in $00/$01
  if (jitIsRmw(op) && m == JM_ZP && b[1] < 2) return true;             // RMW of the 6510 port: the full core
  if (jitIsRmw(op) && m == JM_ABS && (b[1] | b[2] << 8) < 2) return true;
  return false;
}

// ---- The stubs: enter, the dispatcher, the exits ----
static void JIT_FUNC(jitEmitStubs)(void) {
  jitP = JIT_CODE_HOST;
  uint16_t* const common = jitP;  // the registers to the context, back to C
  jMov32(R2, JIT_TA(JIT_CTX_HOST));
  for (int i = 0; i < 7; i++) jLd(STR_I, RA + i, R2, i * 4);
  jLd(STR_I, R0, R2, JC_PC * 4);
  jLd(STR_I, R1, R2, JC_REASON * 4);
  jLd(STR_I, R3, R2, JC_AUX * 4);
  jE32(0xE8BD, 0x8FF0);  // pop {r4-r11, pc}
  for (int r = 0; r < JR_COUNT; r++) {
    jitExit[r] = jitP;
    jMovI(R1, (uint32_t)r);
    jB(common, C_AL);
  }
  jitStubRd = jitEmitHelperStub(JIT_HELPER_T(jitHRd));
  jitStubWr = jitEmitHelperStub(JIT_HELPER_T(jitHWr));
  jitStubJmpInd = jitEmitHelperStub(JIT_HELPER_T(jitHJmpInd));
  // The dispatcher: r0 = the PC. Then to the block with r0 = the PC, r2 = its key (its first byte's address).
  jitDispatch = jitP;
  jCmpI(RCYC, 0);
  jB(jitExit[JR_BUDGET], C_GE);
  jMov32(R1, JIT_LINES_T);
  jLd(LDR_I, R1, R1, 0);
  jTstI(R1, JIT_NMI_BIT);
  jB(jitExit[JR_IRQ], C_EQ);
  jTstI(R1, JIT_IRQ_BIT);
  uint16_t* const irqHigh = jBFwd();
  jTstI(RP, 0x04);
  jB(jitExit[JR_IRQ], C_EQ);
  jPatch(irqHigh, jitP, C_NE);
  jShift(R1, R0, SH_LSR, 8);
  jLdR(LDR_R, R2, LR, R1, 2);
  jCmpI(R2, 0);
  jB(jitExit[JR_MISS], C_EQ);
  jUxtb(R3, R0);
  jDpReg(D_ADD, 0, R2, R2, R3, SH_LSL, 0);
  jMov32(R3, JIT_HASH_MUL);
  jMul(R3, R2, R3);
  jShift(R3, R3, SH_LSR, JIT_SET_SHIFT);
  jMov32(R12, JIT_TA(JIT_HASH_HOST));
  jDpReg(D_ADD, 0, R3, R3, R3, SH_LSL, 1);
  jDpReg(D_ADD, 0, R12, R12, R3, SH_LSL, 3);  // the set: 24 bytes
  for (int w = 0; w < 2; w++) {
    jLd(LDR_I, R3, R12, w * 12);
    jCmp(R3, R2);
    uint16_t* const no1 = jBFwd();
    jLd(LDR_I, R3, R12, w * 12 + 4);
    jCmp(R3, R0);
    uint16_t* const no2 = jBFwd();
    jLd(LDR_I, R12, R12, w * 12 + 8);
    jE16(0x4760);  // bx r12
    jPatch(no1, jitP, C_NE); jPatch(no2, jitP, C_NE);
  }
  jB(jitExit[JR_MISS], C_AL);
  // JSR (BL; r0 = its PC, r3 = its return cell, the cycles before it added): the stack page not plain RAM, the
  // interpreter runs it; else push the return address, and the cell by S. Shared: JSR and RTS were ~80 bytes each,
  // a quarter of BASIC's code (its hot code then didn't fit the cache).
  jitStubJsr = jitP;
  jMov(R12, LR);
  jMov32(R2, JIT_WRPAGE_T + 1);
  jLd(LDRB_I, R2, R2, 0);
  jCmpI(R2, JIT_WR_CACHE);
  uint16_t* const jsrSlow = jBFwd();
  jDpImm(D_ADD, 0, R1, R0, 2);
  jUxth(R1, R1);
  jShift(R0, R1, SH_LSR, 8);
  jitPush(R0); jitPush(R1);
  jMov32(R2, JIT_TA(JIT_SHADOW_HOST));
  jLdR(STR_R, R3, R2, RS, 2);
  jMov32(LR, JIT_RDPAGE_T);
  jE16(0x4760);  // bx r12
  jPatch(jsrSlow, jitP, C_NE);
  jMov32(LR, JIT_RDPAGE_T);
  jB(jitExit[JR_INTERP], C_AL);
  // RTS (B; its cycles added): to the return cell's block if it's for this address (JSR left it), else the
  // dispatcher.
  jitStubRts = jitP;
  jMov32(R12, JIT_TA(JIT_SHADOW_HOST));
  jLdR(LDR_R, R3, R12, RS, 2);
  jitPop(R0); jitPop(R1);
  jDpReg(D_ORR, 0, R0, R0, R1, SH_LSL, 8);
  jDpImm(D_ADD, 0, R0, R0, 1);
  jUxth(R0, R0);
  jLd(LDR_I, R1, R3, 4);
  jCmp(R0, R1);
  jB(jitDispatch, C_NE);
  jCmpI(RCYC, 0);  // the linked entry's budget check
  jLd(LDR_I, R12, R3, 0);
  jE16(0x4760);  // bx r12
  // Enter: r0 = the context.
  while ((uintptr_t)jitP & 3) jE16(0xBF00);
  jitEnterT = JIT_TA(jitP);
  jE32(0xE92D, 0x4FF0);  // push {r4-r11, lr}
  for (int i = 0; i < 7; i++) jLd(LDR_I, RA + i, R0, i * 4);
  jMov32(RRAM, JIT_TA(JIT_RAM_HOST));
  jMov32(LR, JIT_RDPAGE_T);
  jLd(LDR_I, R0, R0, JC_PC * 4);
  jB(jitDispatch, C_AL);
  while ((uintptr_t)jitP & 3) jE16(0xBF00);
  jitNoCell = (uint32_t*)jitP;
  jitNoCell[0] = JIT_TA(jitDispatch) | 1; jitNoCell[1] = ~0u;
  jitP += 4;
  jitBlocks = jitP;
}

static void JIT_FUNC(jitFlush)(void) {
  const uint32_t f0 = JIT_NOW_US();
  const bool again = 2 * jitGenAgain > jitGenBlocks;
  jitGenBlocks = jitGenAgain = 0;
  if (jitClock - jitSeenAt > 16000000u) { for (uint32_t i = 0; i < 128; i++) jitSeen[i] = 0; jitSeenAt = jitClock; }
  jitQuickFlushes = jitClock - jitFlushAt < JIT_THRASH && again ? jitQuickFlushes + 1 : 0;
  if (jitQuickFlushes >= 1) {
    jitQuickFlushes = 0;
    jitBackoffLen = !jitBackoffLen ? JIT_BACKOFF : jitBackoffLen < 8 * JIT_BACKOFF ? 2 * jitBackoffLen : jitBackoffLen;
    jitBackoffEnd = jitClock + jitBackoffLen;
    jitStatBackoffs++;
  } else if (jitClock - jitFlushAt > 2 * jitBackoffLen + JIT_THRASH) jitBackoffLen = 0;
  jitFlushAt = jitClock;
  jitP = jitBlocks;
  for (uint32_t i = 0; i < 3 * JIT_HASH_SIZE; i++) JIT_HASH_HOST[i] = 0;
  jitNLinks = 0;
  for (uint32_t i = 0; i < 256; i++) JIT_SHADOW_HOST[i] = JIT_TA(jitNoCell);
  jitStatFlushes++;
  if (JIT_NOW_US() - f0 > jitStatFlushMax) jitStatFlushMax = JIT_NOW_US() - f0;
}
static uint32_t* JIT_FUNC(jitSet)(uint32_t key) { return JIT_HASH_HOST + 6 * ((key * JIT_HASH_MUL) >> JIT_SET_SHIFT); }
// The entry for the block at key / pc, or null.
static uint32_t* JIT_FUNC(jitFind)(uint32_t key, uint32_t pc) {
  uint32_t* const e = jitSet(key);
  if (e[0] == key && e[1] == pc) return e;
  if (e[3] == key && e[4] == pc) return e + 3;
  return 0;
}
// An entry for a new block at key: a free one, else the set's first (its block before goes to the second; the
// second's block isn't found any more, but blocks linked to it still go there).
static uint32_t* JIT_FUNC(jitNewEntry)(uint32_t key) {
  uint32_t* const e = jitSet(key);
  if (!e[2]) return e;
  if (e[5]) { e[3] = e[0]; e[4] = e[1]; e[5] = e[2]; }
  else return e + 3;
  return e;
}

// Translate the block at pc if the time budget allows (true), else not.
static void JIT_FUNC(jitTranslate)(uint32_t pc);
static bool JIT_FUNC(jitTranslateTimed)(uint32_t pc) {
  const uint32_t now = JIT_NOW_US(), d = (now - jitTokensAt) / JIT_DUTY;
  jitTokensAt += d * JIT_DUTY;
  jitTokens = jitTokens + (int32_t)d > JIT_TOKENS_MAX ? JIT_TOKENS_MAX : jitTokens + (int32_t)d;
  if (jitTokens <= 0) { jitStatDeferred++; return false; }
  const uint16_t* const p0 = jitP;
  jitTranslate(pc);
  const uint32_t t = JIT_NOW_US() - now;
  jitTokens -= (int32_t)t;
  jitStatTrans++;
  if (t > 50) jitStatTransSlow++;
  if (t > jitStatTransMax) {
    jitStatTransMax = t; jitStatTransMaxPc = pc;
    jitStatTransMaxBytes = (uint32_t)((const uint8_t*)jitP - (const uint8_t*)(jitP > p0 ? p0 : jitBlocks));
  }
  return true;
}

static void JIT_FUNC(jitInit)(void) {
#ifdef JIT_HOST_INIT
  JIT_HOST_INIT();
#endif
  jitDefs();
  const uint32_t d = JIT_WRPAGE_T - JIT_RDPAGE_T;
  jitWrOff = d <= 4095 - 255 ? (int32_t)d : -1;
  jitEmitStubs();
  jitFlushAt = jitClock - JIT_THRASH;
  jitFlush();
  jitFlushAt = jitClock - JIT_THRASH;  // (this one isn't a flush for the thrashing check)
  jitStatFlushes = 0;
  jitTokens = JIT_TOKENS_MAX; jitTokensAt = JIT_NOW_US();
  JIT_SYNC_CODE(JIT_CODE_HOST, jitP);
  jitReady = true;
}

// Translate the block at pc (in a mapped page; not $00/$01 or page 1).
static void JIT_FUNC(jitTranslate)(uint32_t pc) {
#ifdef JIT_HOST_TEST
  if (jitTrace) {
    const uint32_t* const te = jitSet(JIT_TA(JIT_PAGE_HOST(pc >> 8) + (pc & 0xFF)));
    fprintf(stderr, "T %04X flush=%u used=%u set=%04X,%04X\n", pc, jitStatFlushes, (unsigned)((uint8_t*)jitP - (uint8_t*)JIT_CODE_HOST),
            te[1], te[4]);
  }
#endif
  if ((uint8_t*)jitP + JIT_MARGIN > (uint8_t*)JIT_CODE_HOST + JIT_CODE_BYTES) jitFlush();
#ifdef JIT_HOST_TEST
  jitProfBlock(pc);
#endif
  const uint8_t* const page = JIT_PAGE_HOST(pc >> 8);
  const uint8_t* const src = page + (pc & 0xFF);
  jb.page = page;
  // The instructions
  uint32_t p = pc, n = 0;
  jb.interpEnd = false;
  while (n < JIT_MAX_INS && (p >> 8) == (pc >> 8) && !(p == 0xE444 && n)) {
    const uint8_t* const b = page + (p & 0xFF);
    const uint32_t len = jitLen(jitMode[b[0]]);
    jb.pc[n] = p;
    if ((p & 0xFF) + len > 0x100 || jitAlwaysInterp(b)) { jb.interpEnd = true; break; }
    n++;
    p += len;
    const uint32_t op = jitOp[b[0]];
    if (op == JO_JMP || op == JO_JSR || op == JO_RTS || op == JO_RTI || op == JO_PLP || op == JO_CLI) break;
  }
  jb.pc[n] = p;
  jb.end = p;
  jb.inRam = !JIT_IMMUTABLE(src);
  jb.zp = (pc >> 8) == 0;
  jb.dynOps = jb.zp || (jb.inRam && page == JIT_RAM_HOST + (pc & 0xFF00) && jitSmcCount(pc) >= 2);
#ifdef JIT_HOST_TEST
  if (jitForceDyn && jb.inRam && page == JIT_RAM_HOST + (pc & 0xFF00)) jb.dynOps = true;
#endif
  // The bytes of operands read at run time (by offset from pc: the block is in one page)
  uint32_t dynMask[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  for (uint32_t j = 0; j < n; j++)
    if (jitDynOp(jb.dynOps, page[jb.pc[j] & 0xFF]))
      for (uint32_t o = jb.pc[j] + 1 - pc; o < jb.pc[j + 1] - pc; o++) dynMask[o >> 5] |= 1u << (o & 31);
#define JIT_DYN_BYTE(o) ((dynMask[(o) >> 5] >> ((o) & 31)) & 1)
  // A store to a constant address in a later instruction of the block (not an operand read at run time): the
  // block ends after it.
  if (jb.inRam) {
    for (uint32_t k = 0; k < n; k++) {
      const uint8_t* const b = page + (jb.pc[k] & 0xFF);
      const uint32_t m = jitMode[b[0]], op = jitOp[b[0]];
      if (!(m == JM_ABS || (m == JM_ZP && jb.zp)) || jitDynOp(jb.dynOps, b[0]) || !(jitIsStore(op) || jitIsRmw(op))) continue;
      const uint32_t a = m == JM_ZP ? b[1] : (uint32_t)(b[1] | b[2] << 8);
      if (a < jb.pc[k + 1] || a >= jb.end) continue;
      if (!JIT_DYN_BYTE(a - pc)) { n = k + 1; jb.end = jb.pc[n]; jb.interpEnd = false; break; }
    }
  }
  jb.n = n;
#ifdef JIT_HOST_TEST
  if (jitTrace) fprintf(stderr, "E %04X %04X %u\n", pc, jb.end, n);
#endif
  jb.pend = 0;
  jb.ncold = 0;
  jb.cellFix = 0;
  uint16_t* const link = jitP;
  jitLinkedEntry(pc, page);
  uint16_t* const code = jitP;
#ifdef JIT_HOST_TEST
  if ((uint8_t*)code - (uint8_t*)link != JIT_PRE) abort();
#endif
  uint16_t** const stale = jb.stale;
  uint32_t nstale = 0;
  if (n == 0) {  // the first instruction is the interpreter's
    jMovw(R0, pc);
    jB(jitExit[JR_INTERP], C_AL);
  } else {
    // Entry: r0 = pc, r2 = src. Still the bytes it was translated from?
    if (jb.inRam) {
      // Runs of bytes, skipping operands read at run time
      for (uint32_t r0 = 0, len = jb.end - pc; r0 < len;) {
        uint32_t r1 = r0;
        while (r1 < len && !JIT_DYN_BYTE(r1)) r1++;
        uint32_t off = r0;
        for (; off + 4 <= r1; off += 4) {
          jLd(LDR_I, R3, R2, off);
          jMov32(R1, (uint32_t)src[off] | (uint32_t)src[off + 1] << 8 | (uint32_t)src[off + 2] << 16 | (uint32_t)src[off + 3] << 24);
          jCmp(R3, R1);
          stale[nstale++] = jBFwd();
        }
        if (off + 2 <= r1) {
          jLd(LDRH_I, R3, R2, off);
          jMovw(R1, (uint32_t)src[off] | (uint32_t)src[off + 1] << 8);
          jCmp(R3, R1);
          stale[nstale++] = jBFwd();
          off += 2;
        }
        if (off < r1) {
          jLd(LDRB_I, R3, R2, off);
          jCmpI(R3, src[off]);
          stale[nstale++] = jBFwd();
        }
        r0 = r1 + 1;  // past a byte read at run time
      }
    }
    bool ended = false;
#ifdef JIT_HOST_TEST
    jitBytes[0] += (uint32_t)((uint8_t*)jitP - (uint8_t*)code);
    for (uint32_t k = 0; k < n && !ended; k++) {
      uint16_t* const q = jitP;
      ended = jitIns(k, page + (jb.pc[k] & 0xFF));
      if (!ended && k + 1 < n && jitBlockFull(code)) { jitExitTo(jb.pc[k + 1]); ended = true; }
      jitBytesOp[jitOp[page[jb.pc[k] & 0xFF]]] += (uint32_t)((uint8_t*)jitP - (uint8_t*)q);
      jitNOp[jitOp[page[jb.pc[k] & 0xFF]]]++;
    }
    jitQ0 = jitP;
#else
    for (uint32_t k = 0; k < n && !ended; k++) {
      ended = jitIns(k, page + (jb.pc[k] & 0xFF));
      if (!ended && k + 1 < n && jitBlockFull(code)) { jitExitTo(jb.pc[k + 1]); ended = true; }
    }
#endif
    if (!ended) {
      if (jb.interpEnd) { jitFlushCyc(); jMovw(R0, jb.end); jB(jitExit[JR_INTERP], C_AL); }
      else jitExitTo(jb.end);
    }
    // Its bytes changed: r3 = the block (for jitRun() to unlink it)
    if (nstale) {
      for (uint32_t i = 0; i < nstale; i++) jPatch(stale[i], jitP, C_NE);
      jMov32(R3, JIT_TA(code));
      jB(jitExit[JR_STALE], C_AL);
    }
    // The cold paths
    for (uint32_t i = 0; i < jb.ncold; i++) {
      jitCold* const c = &jb.cold[i];
      jPatch(c->from[0], jitP, c->cond);
      if (c->from[1]) jPatch(c->from[1], jitP, c->cond2);
      switch (c->kind) {
        case CK_TAKEN:
          jitChainTo(c->pc, c->cyc);
          break;
        case CK_INTERP: case CK_STOP:
          if (c->cyc) jAddw(RCYC, RCYC, c->cyc);
          jMovw(R0, c->pc);
          jB(c->kind == CK_INTERP ? jitExit[JR_INTERP] : jitExit[JR_STOP], C_AL);
          break;
        case CK_RD:
          if (c->addr >= 0) jMovw(R0, (uint32_t)c->addr);
          jAddw(R1, RCYC, c->cyc);
          jBl(jitStubRd);
          jB(c->back, C_AL);
          break;
        case CK_RMW:  // r0 = the address, r1 = the old value: both written
          jPush01();
          jAddw(R2, RCYC, c->cyc);
          jBl(jitStubWr);
          jPop01();
          jitShiftOp(c->rv, R1);
          jAddw(R2, RCYC, c->cyc);
          jBl(jitStubWr);
          jB(c->back, C_AL);
          break;
        case CK_WR:
          if (c->addr >= 0) jMovw(R0, (uint32_t)c->addr);
          if (c->rv != R1) jMov(R1, c->rv);
          if (c->wm == WM_KEEP) jPush01();
          jAddw(R2, RCYC, c->cyc);
          jBl(jitStubWr);
          if (c->wm == WM_KEEP) jPop01();
          if (c->wm == WM_STOP) {  // an I/O write: the batch ends after this instruction
            jCmpI(R0, 0);
            jB(c->back, C_EQ);
            jAddw(RCYC, RCYC, c->cyc2);
            jMovw(R0, c->pc2);
            jB(jitExit[JR_STOP], C_AL);
          } else {
            jB(c->back, C_AL);
          }
          break;
      }
    }
  }
  if (jb.cellFix) {  // the JSR's return cell
    while ((uintptr_t)jitP & 3) jE16(0xBF00);
    uint32_t* const c = (uint32_t*)jitP;
    jitP += 4;
    uint16_t* const save = jitP;
    jitP = jb.cellFix; jMov32F(R3, JIT_TA(c)); jitP = save;
    jitCell(c, jb.cellR);
  }
#ifdef JIT_HOST_TEST
  if (n) { jitBytes[1] += (uint32_t)((uint8_t*)jitP - (uint8_t*)jitQ0); jitBytes[2] += jb.ncold; jitBytes[3] += n; }
#endif
  while ((uintptr_t)jitP & 3) jE16(0xBF00);
  uint32_t* const e = jitNewEntry(JIT_TA(src));
  e[0] = JIT_TA(src); e[1] = pc; e[2] = JIT_TA(code) | 1;
  JIT_SYNC_CODE(link, jitP);
#ifdef JIT_HOST_TEST
  if ((uint32_t)((uint8_t*)jitP - (uint8_t*)code) > jitMaxBlock) jitMaxBlock = (uint32_t)((uint8_t*)jitP - (uint8_t*)code);
  if ((uint32_t)((uint8_t*)jitP - (uint8_t*)link) > JIT_MARGIN) { fprintf(stderr, "block %04X: %u bytes, over JIT_MARGIN\n", pc, (unsigned)((uint8_t*)jitP - (uint8_t*)link)); abort(); }
#endif
  for (uint32_t i = 0; i < jitNLinks;) {  // the links waiting for it
    jitLink* const l = &jitLinks[i];
    if (l->key != e[0] || l->pc != pc) { i++; continue; }
    if (l->cell) *(uint32_t*)l->site = JIT_TA(link) | 1;
    else jPatch(l->site, link, C_AL);
    JIT_SYNC_CODE(l->site, l->site + 2);
    jitStatLinks++;
    *l = jitLinks[--jitNLinks];
  }
  jitStatBlocks++;
  jitGenNote(pc);
}

// ---- Running ----
static void JIT_FUNC(jitLoad)(uint32_t* x, const w65_t* c) {
  x[JC_A] = c->a; x[JC_X] = c->x; x[JC_Y] = c->y; x[JC_S] = c->s;
  x[JC_P] = (uint32_t)(c->p | 0x30);
  x[JC_NZ] = ((c->p & 0x80) ? 0x100u : 0) | ((c->p & 0x02) ? 0 : 1);
  x[JC_PC] = c->pc;
}
static void JIT_FUNC(jitStore)(const uint32_t* x, w65_t* c) {
  const uint32_t nz = x[JC_NZ];
  const uint8_t p = (uint8_t)((x[JC_P] & ~0x82u) | ((nz & 0x180) ? 0x80 : 0) | ((nz & 0xFF) ? 0 : 0x02));
  c->pc = (uint16_t)x[JC_PC]; c->a = (uint8_t)x[JC_A]; c->x = (uint8_t)x[JC_X]; c->y = (uint8_t)x[JC_Y];
  c->s = (uint8_t)x[JC_S];
  c->p = (uint8_t)((p | 0x10) & ~0x20);  // as m6502.h keeps it
}
// The interpreter for up to n cycles from here (n = 1: one instruction). 0: the full core is next (c is right),
// 1: go on, 2: the batch ends (it may have written I/O).
static uint32_t JIT_FUNC(jitInterp)(w65_t* c, uint32_t* x, uint32_t n) {
  jitStatInterp++;
  jitStore(x, c);
  JIT_STAT_CYCLES += x[JC_CYC] + jitBudget;
  const uint32_t s0 = JIT_STAT_CYCLES, w0 = JIT_SLOW_WRITES();
  if (!JIT_INTERP(c, n)) return 0;
#ifdef JIT_HOST_TEST
  jitInterpCycles += JIT_STAT_CYCLES - s0;
#endif
  x[JC_CYC] += JIT_STAT_CYCLES - s0;
  jitBudget = 0u - x[JC_CYC];
  jitLoad(x, c);
  return JIT_SLOW_WRITES() != w0 ? 2 : 1;
}

// A block not translated (no time for it now): the interpreter runs JIT_COLD_CYCLES, then one instruction at a time
// up to one that jumps (JMP JSR RTS RTI, a branch taken; at most 16): where it stops is a block's start, not a
// place inside one (translated later, a block from there would be another copy of the code after it).
static uint32_t JIT_FUNC(jitInterpCold)(w65_t* c, uint32_t* x) {
  uint32_t r = jitInterp(c, x, JIT_COLD_CYCLES);
  for (uint32_t i = 0; i < 16 && r == 1; i++) {
    const uint32_t pc0 = x[JC_PC];
    const uint8_t* const pg = JIT_PAGE_HOST(pc0 >> 8);
    if (!pg) break;
    const uint32_t len = jitLen(jitMode[pg[pc0 & 0xFF]]);
    r = jitInterp(c, x, 1);
    if (x[JC_PC] != ((pc0 + len) & 0xFFFF)) break;
  }
  return r;
}

bool __attribute__((noinline)) JIT_FUNC(jitRun)(w65_t* c, uint32_t budget) {
  if (!jitReady) jitInit();
#ifdef JIT_ROM_CHANGED
  if (JIT_ROM_CHANGED()) jitFlush();      // the host changed ROM bytes: blocks from them are out of date
#endif
#ifdef JIT_W80_BUDGET
  if (const uint32_t b = JIT_W80_BUDGET()) {  // the host's batch instead, for the interpreter
    if (JIT_INTERP(c, b)) return true;
    JIT_W80_CORE();
    return false;
  }
#endif
  jitClock += budget;
  if ((int32_t)(jitBackoffEnd - jitClock) > 0) return JIT_INTERP(c, budget);  // thrashing: the interpreter for now
  if (c->pend || JIT_EXT()) return false;
  if (c->nmi_line) {
    if (!(JIT_LINES() & JIT_NMI_BIT)) return JIT_INTERP(c, budget);  // ignored until HIGH: the interpreter's short batches
    c->nmi_line = false;
  }
  uint32_t* const x = JIT_CTX_HOST;
  jitLoad(x, c);
  x[JC_CYC] = 0u - budget;
  jitBudget = budget;
  bool more = true;
  for (;;) {
    JIT_ENTER(jitEnterT);
    const uint32_t pc = x[JC_PC];
    uint32_t r = 1;
    switch (x[JC_REASON]) {
      case JR_BUDGET: case JR_STOP:
        goto done;
      case JR_IRQ: {  // as w65f_run()'s irqCheck
        const uint32_t g = JIT_LINES();
        if (!(g & JIT_NMI_BIT)) { c->nmi_line = true; c->pend |= W65_PEND_NMI; more = false; goto done; }
        if (!(x[JC_P] & 0x04) && !(g & JIT_IRQ_BIT) && JIT_IRQ_CONFIRM()) { c->pend |= W65_PEND_IRQ; more = false; goto done; }
        continue;
      }
      case JR_STALE: {  // the block at x[JC_AUX] (for pc) is out of date: make it a jump to the dispatcher
        uint16_t* const b = jitHostCode(x[JC_AUX]);
        uint16_t* const save = jitP;
        jitP = b; jMovw(R0, pc); jB(jitDispatch, C_AL);
        JIT_SYNC_CODE(b, jitP);
        jitP = save;
        uint32_t* const e = jitSet(JIT_TA(JIT_PAGE_HOST(pc >> 8) + (pc & 0xFF)));
        if (e[2] == (x[JC_AUX] | 1)) e[0] = e[1] = e[2] = 0;
        if (e[5] == (x[JC_AUX] | 1)) e[3] = e[4] = e[5] = 0;
        jitSmcSeen(pc);
#ifdef JIT_HOST_TEST
        if (jitTrace) fprintf(stderr, "S %04X\n", pc);
#endif
        jitStatMiss++;
        if (jitTranslateTimed(pc)) continue;  // it was hot
        r = jitInterpCold(c, x);
        break;
      }
      case JR_MISS:
        jitStatMiss++;
        if (pc == 0xE444) { more = false; goto done; }  // the welcome screen hook: the full core
        if ((pc >> 8) != 1 && pc >= 2 && JIT_PAGE_HOST(pc >> 8)) {
          if (jitTranslateTimed(pc)) continue;
          r = jitInterpCold(c, x);
          break;
        }
        r = jitInterp(c, x, (pc >> 8) < 2 ? 24 : 1);  // $00/$01, the stack page, I/O
        break;
      case JR_INTERP:
        r = jitInterp(c, x, 1);
        break;
    }
    if (r == 0) return false;
    if (r == 2) goto done;
  }
done:
  jitStore(x, c);
  JIT_STAT_CYCLES += x[JC_CYC] + jitBudget;
  return more;
}

#endif
