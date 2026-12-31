// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's (diag.cpp) VIC-II and SID tests, free of any hardware (as diagCia.h): the same code runs on the
// computer against simulated chips (tests/test_diagvicsid.cpp).
//
// Env:  void w(uint8_t reg, uint8_t data);   uint8_t r(uint8_t reg);   // the chip's registers; r() after all writes
//       uint32_t us();   void wait(uint32_t us);   bool stop();   void fault(const char* f, ...);
//  VIC: bool intLow();                       // /IRQ
//       void pen(bool low);                  // the light pen line (CIA 1's PB4)
//       void ram(uint16_t addr, uint8_t d);  void bank(int b);          // for vicMemory()
#pragma once
#include <stdint.h>

struct VicResult { int faults = 0; int lines = 0, cycles = 0; };

static const uint8_t SPRITE_LINE = 230;               // over the solid block the caller shows at columns 34-36, row 23
static const uint16_t SPRITE_X = 24 + 34 * 8;

template <class Env> int vicLine(Env& e) {            // 0-311
  for (int i = 0; i < 4; i++) {
    const uint8_t a = e.r(0x12), hi = e.r(0x11), b = e.r(0x12);
    if (a == b) return a | (hi & 0x80) << 1;
  }
  return -1;
}
template <class Env> bool vicWaitLine(Env& e, uint8_t line) {     // (0-255), up to 2 frames
  const uint32_t t0 = e.us();
  while (e.us() - t0 < 42000) if (e.r(0x12) == line && !(e.r(0x11) & 0x80)) return true;
  return false;
}

template <class Env> void vicRegisters(Env& e, VicResult& res) {
  struct Reg { uint8_t reg, mask; };
  static const Reg regs[] = {
    { 0x00, 0xFF }, { 0x01, 0xFF }, { 0x02, 0xFF }, { 0x03, 0xFF }, { 0x04, 0xFF }, { 0x05, 0xFF }, { 0x06, 0xFF },
    { 0x07, 0xFF }, { 0x08, 0xFF }, { 0x09, 0xFF }, { 0x0A, 0xFF }, { 0x0B, 0xFF }, { 0x0C, 0xFF }, { 0x0D, 0xFF },
    { 0x0E, 0xFF }, { 0x0F, 0xFF }, { 0x10, 0xFF }, { 0x11, 0x7F }, { 0x16, 0x3F }, { 0x17, 0xFF }, { 0x18, 0xFE },
    { 0x1B, 0xFF }, { 0x1C, 0xFF }, { 0x1D, 0xFF }, { 0x20, 0x0F }, { 0x21, 0x0F }, { 0x22, 0x0F }, { 0x23, 0x0F },
    { 0x24, 0x0F }, { 0x25, 0x0F }, { 0x26, 0x0F }, { 0x27, 0x0F }, { 0x28, 0x0F }, { 0x29, 0x0F }, { 0x2A, 0x0F },
    { 0x2B, 0x0F }, { 0x2C, 0x0F }, { 0x2D, 0x0F }, { 0x2E, 0x0F } };
  // $D015 and $D01A last and apart: sprites on, interrupts (with none pending they do nothing)
  int bad = 0;
  auto test = [&](uint8_t reg, uint8_t mask) {
    const uint8_t was = e.r(reg);
    uint8_t wrong = 0;
    for (uint8_t v : { 0x00, 0xFF, 0x55, 0xAA }) {
      e.w(reg, (uint8_t)(v & mask));
      const uint8_t got = e.r(reg);
      wrong |= (uint8_t)((got ^ v) & mask);
      if (reg != 0x11) wrong |= (uint8_t)(~got & ~mask);        // bits there aren't read as 1
    }
    e.w(reg, (uint8_t)(was & mask));
    if (wrong && !bad++) e.fault("REGISTER $D0%02X: BITS $%02X WRONG", reg, wrong);
  };
  // In the vertical blank, where nothing shows, the ones that would show first. (Nothing in the VIC-II's tests may
  // flash: photosensitive epilepsy. What they draw is in the paper's colour: collisions don't care.)
  const int blank = res.lines > 300 ? 300 : 14;
  for (const uint32_t t0 = e.us(); vicLine(e) != blank && e.us() - t0 < 42000; ) { }
  for (uint8_t reg : { 0x20, 0x21, 0x11, 0x16, 0x18 }) for (const Reg& g : regs) if (g.reg == reg) test(g.reg, g.mask);
  for (const Reg& g : regs) if (g.reg != 0x20 && g.reg != 0x21 && g.reg != 0x11 && g.reg != 0x16 && g.reg != 0x18) test(g.reg, g.mask);
  test(0x15, 0xFF);
  e.w(0x19, 0xFF);
  test(0x1A, 0x0F);
  for (uint8_t reg = 0x2F; reg < 0x40; reg++) if (e.r(reg) != 0xFF && !bad++) e.fault("REGISTER $D0%02X (NOT THERE) READS $%02X", reg, e.r(reg));
  if (bad > 1) e.fault("%d REGISTERS WRONG", bad);
  res.faults += bad != 0;
}

// Lines in a frame, cycles in a line; and that they go with the clock.
template <class Env> void vicRaster(Env& e, VicResult& res, uint32_t clockHz) {
  int most = 0, last = -1, wraps = 0;
  uint32_t t0 = e.us(), from = 0, to = 0;
  while (wraps < 6 && e.us() - t0 < 200000) {
    const int l = vicLine(e);
    if (l < 0) continue;
    if (l < 50 && last > 200) { to = e.us(); if (!wraps++) from = to; }
    if (l > most) most = l;
    last = l;
  }
  if (wraps < 6) {
    if (!most) e.fault("THE RASTER DOESN'T MOVE");
    else e.fault("THE RASTER STOPS (LINE %d)", most);
    res.faults++;
    return;
  }
  res.lines = most + 1;
  const uint32_t frame = (uint32_t)((uint64_t)(to - from) * clockHz / 5000000u);
  res.cycles = (int)((frame + (uint32_t)res.lines / 2) / (uint32_t)res.lines);
  const bool pal = clockHz < 1004000;
  const bool ok = pal ? res.lines == 312 && res.cycles == 63
                      : (res.lines == 263 && res.cycles == 65) || (res.lines == 262 && res.cycles == 64);
  if (!ok) { e.fault("%d LINES OF %d CYCLES: NOT %s", res.lines, res.cycles, pal ? "PAL" : "NTSC"); res.faults++; }
}

template <class Env> void vicInterrupt(Env& e, VicResult& res) {
  const uint8_t d011 = (uint8_t)(e.r(0x11) & 0x7F);
  e.w(0x1A, 0);
  for (int line : { 200, 258 }) {
    e.w(0x11, (uint8_t)(d011 | (line > 255 ? 0x80 : 0)));
    e.w(0x12, (uint8_t)line);
    e.w(0x19, 0xFF);
    e.r(0x19);
    e.wait(25000);
    if (!(e.r(0x19) & 1)) { e.fault("NO RASTER INTERRUPT AT LINE %d", line); res.faults++; break; }
    if (e.intLow()) { e.fault("/IRQ LOW WITHOUT BEING ALLOWED"); res.faults++; break; }
    e.w(0x19, 0xFF);
    e.w(0x1A, 1);
    e.r(0x1A);
    const uint32_t t0 = e.us();
    while (!e.intLow() && e.us() - t0 < 25000) { }
    const bool low = e.intLow();
    const int at = vicLine(e);
    const uint8_t flags = e.r(0x19);
    e.w(0x19, 0xFF);
    e.w(0x1A, 0);
    e.r(0x1A);
    e.wait(20);
    if (!low) { e.fault("/IRQ STAYS HIGH"); res.faults++; break; }
    if (e.intLow()) { e.fault("/IRQ STAYS LOW"); res.faults++; break; }
    if ((flags & 0x81) != 0x81) { e.fault("INTERRUPT FLAGS $%02X", flags); res.faults++; break; }
    if (at < line || at > line + 2) { e.fault("RASTER INTERRUPT AT LINE %d, NOT %d", at, line); res.faults++; break; }
  }
  e.w(0x11, d011);
}

static inline const char* vicBits(uint8_t bits, char* s) {
  char* o = s;
  for (int i = 0; i < 8; i++) if (bits >> i & 1) { *o++ = ' '; *o++ = (char)('0' + i); }
  *o = 0;
  return s;
}

// The sprites, all solid (the caller's data): what they touch, a frame at a time.
template <class Env> void vicTouch(Env& e, uint8_t& sprites, uint8_t& text) {
  e.wait(21000);
  e.r(0x1E); e.r(0x1F);
  e.wait(21000);
  sprites = e.r(0x1E);
  text = e.r(0x1F);
}
template <class Env> void vicSprites(Env& e, VicResult& res) {
  char s[20];
  uint8_t a, b;
  for (uint8_t r : { 0x17, 0x1C, 0x1D, 0x10 }) e.w(r, 0);
  e.w(0x1B, 0xFF);                                    // behind the text
  for (int i = 0; i < 8; i++) { e.w((uint8_t)(i * 2), (uint8_t)(24 + i * 28)); e.w((uint8_t)(i * 2 + 1), 12); e.w((uint8_t)(0x27 + i), e.paper()); }
  e.w(0x15, 0xFF);                                    // side by side, in the top border
  vicTouch(e, a, b);
  if (a || b) { e.fault("SPRITES%s TOUCH WHEN APART", vicBits((uint8_t)(a | b), s)); res.faults++; }
  for (int i = 0; i < 8; i++) e.w((uint8_t)(i * 2), 100);
  e.w(0x19, 0xFF);
  vicTouch(e, a, b);
  const uint8_t f1 = e.r(0x19);
  if (a != 0xFF) { e.fault("SPRITES%s DON'T TOUCH THE OTHERS", vicBits((uint8_t)~a, s)); res.faults++; }
  else if (!(f1 & 4)) { e.fault("NO SPRITE COLLISION INTERRUPT"); res.faults++; }
  for (int i = 0; i < 8; i++) { e.w((uint8_t)(i * 2), (uint8_t)SPRITE_X); e.w((uint8_t)(i * 2 + 1), SPRITE_LINE); }
  e.w(0x10, 0xFF);                                    // on the text
  e.w(0x19, 0xFF);
  vicTouch(e, a, b);
  const uint8_t f2 = e.r(0x19);
  if (b != 0xFF) { e.fault("SPRITES%s DON'T TOUCH THE TEXT", vicBits((uint8_t)~b, s)); res.faults++; }
  else if (!(f2 & 2)) { e.fault("NO TEXT COLLISION INTERRUPT"); res.faults++; }
  e.w(0x15, 0);
  e.w(0x10, 0);
}

template <class Env> void vicPen(Env& e, VicResult& res) {
  e.w(0x19, 0xFF);
  if (!vicWaitLine(e, 120)) return;
  e.pen(true);
  e.wait(10);
  e.pen(false);
  const uint8_t y = e.r(0x14), f = e.r(0x19);
  if (!(f & 8) || y < 120 || y > 123) { e.fault("LIGHT PEN: LINE %d, NOT 120 (FLAGS $%02X)", y, f); res.faults++; }
  e.w(0x19, 0xFF);
}

// What the VIC-II itself reads from the C64's memory (the board's screen is off): a sprite touches the text only if the
// character there has its pixels. In each of the four banks, by the bank lines; and the character ROM.
template <class Env> void vicMemory(Env& e, VicResult& res) {
  uint8_t a, b;
  auto glyph = [&](int k, uint8_t v) { for (int i = 0; i < 8; i++) e.ram((uint16_t)(k * 0x4000 + 0x2000 + i), v); };
  for (int k = 0; k < 4; k++) {
    const uint16_t at = (uint16_t)(k * 0x4000);
    for (int i = 0; i < 1024; i++) e.ram((uint16_t)(at + 0x0C00 + i), 0);
    for (int i = 0; i < 63; i++) e.ram((uint16_t)(at + 0x0A00 + i), 0xFF);
    e.ram((uint16_t)(at + 0x0FF8), 0x28);
  }
  e.w(0x18, 0x38);                                    // the screen at $0C00, characters at $2000
  e.w(0x27, e.paper());
  const uint8_t text = e.banner();                    // sprites the caller shows meanwhile (not 0), or 0
  e.w(0x10, 0); e.w(0x00, 160); e.w(0x01, 60); e.w(0x15, (uint8_t)(1 | text));
  int bad = 0;
  for (int k = 0; k < 4 && !e.stop(); k++) {
    e.bank(k);
    for (int j = 0; j < 4; j++) glyph(j, j == k ? 0xFF : 0);
    vicTouch(e, a, b);
    const bool seen = b & 1;
    for (int j = 0; j < 4; j++) glyph(j, j == k ? 0 : 0xFF);
    vicTouch(e, a, b);
    if ((!seen || (b & 1)) && !bad++) { e.fault("VIC BANK %d: DOESN'T SEE ITS RAM", k); res.faults++; }
  }
  e.bank(0);
  if (!bad && !e.stop()) {
    e.w(0x18, 0x34);                                  // characters at $1000: the ROM
    for (int i = 0; i < 8; i++) { e.ram((uint16_t)(0x1500 + i), 0); e.ram((uint16_t)(0x1100 + i), 0xFF); }   // (the RAM there says the opposite)
    for (int i = 0; i < 1000; i++) e.ram((uint16_t)(0x0C00 + i), 0xA0);
    vicTouch(e, a, b);
    const bool seen = b & 1;
    for (int i = 0; i < 1000; i++) e.ram((uint16_t)(0x0C00 + i), 0x20);
    vicTouch(e, a, b);
    if (!seen || (b & 1)) { e.fault("VIC DOESN'T SEE THE CHARACTER ROM"); res.faults++; }
  }
  e.w(0x15, 0);
}

// ---- the SID: voice 3's oscillator and envelope can be read ----
struct SidResult { int faults = 0; uint8_t potX = 0, potY = 0, combined = 0; };
enum { SID_F3LO = 0x0E, SID_F3HI, SID_PW3LO, SID_PW3HI, SID_CR3, SID_AD3, SID_SR3, SID_FCLO, SID_FCHI, SID_RES, SID_VOL,
       SID_POTX, SID_POTY, SID_OSC3, SID_ENV3 };

template <class Env> void sidQuiet(Env& e) { for (int i = 0x18; i >= 0; i--) e.w((uint8_t)i, 0); }

// The oscillator from 0 (the test bit) with frequency F and WAVE for US: the reading, and the 1/65536ths of a turn * 256
// it should be at.
template <class Env> uint8_t sidRun(Env& e, uint16_t f, uint8_t wave, uint32_t us, uint32_t clockHz, uint32_t& want) {
  e.w(SID_F3LO, (uint8_t)f);
  e.w(SID_F3HI, (uint8_t)(f >> 8));
  e.w(SID_CR3, 0x08);
  e.r(SID_OSC3);
  e.w(SID_CR3, wave);
  e.r(SID_ENV3);
  const uint32_t t0 = e.us();
  e.wait(us);
  const uint8_t got = e.r(SID_OSC3);
  want = (uint32_t)((uint64_t)(e.us() - t0) * clockHz / 1000000u * f >> 16);
  return got;
}
static inline bool sidNear(uint8_t got, uint32_t want, int tol) {
  const int d = (int8_t)(uint8_t)(got - (uint8_t)want);
  return d >= -tol && d <= tol;
}

template <class Env> void sidOscillator(Env& e, SidResult& res, uint32_t clockHz) {
  uint32_t want = 0;
  uint16_t bad = 0;
  for (int i = 0; i < 16 && !e.stop(); i++) {         // each bit of the frequency: 2.5 steps of the top 8 bits, or 64
    const uint32_t us = (i < 8 ? 166000u : 4258000u) >> i;
    bool ok = false;
    for (int n = 0; n < 4 && !ok; n++) {              // (an interrupt between the clock and the read: again)
      const uint8_t got = sidRun(e, (uint16_t)(1u << i), 0x20, us, clockHz, want);
      ok = i < 8 ? got == (uint8_t)want : sidNear(got, want, 6);
    }
    if (!ok) bad |= (uint16_t)(1u << i);
  }
  if (e.stop()) return;
  if (bad) {
    e.fault(bad == 0xFFFF ? "OSCILLATOR 3 DOESN'T RUN" : "FREQUENCY BITS $%04X WRONG", bad);
    res.faults++;
    if (bad == 0xFFFF) return;
  }
  // Triangle: half way up at a quarter of its turn, at the top at half
  bool tri = false;
  for (int n = 0; n < 3 && !tri; n++) {
    const uint8_t q = sidRun(e, 0x0100, 0x10, 16600, clockHz, want), h = sidRun(e, 0x0100, 0x10, 32800, clockHz, want);
    const uint8_t t = sidRun(e, 0x0100, 0x10, 49800, clockHz, want);
    tri = q > 0x74 && q < 0x8C && h > 0xF4 && t > 0x74 && t < 0x8C;
  }
  if (!tri) { e.fault("TRIANGLE WAVE WRONG"); res.faults++; }
  for (uint8_t w : { 0x04, 0x0C }) {                  // pulse: HIGH for 3/4, 1/4 of the time
    e.w(SID_PW3LO, 0); e.w(SID_PW3HI, w);
    e.w(SID_F3LO, 0x35); e.w(SID_F3HI, 0x13);
    e.w(SID_CR3, 0x40);
    int high = 0, odd = 0;
    for (int i = 0; i < 200; i++) { const uint8_t v = e.r(SID_OSC3); high += v == 0xFF; odd += v != 0 && v != 0xFF; e.wait(37); }
    const int expected = w == 4 ? 150 : 50;
    if (odd > 2 || high < expected - 25 || high > expected + 25) { e.fault("PULSE WAVE HIGH %d%%, NOT %d%%", high / 2, expected / 2); res.faults++; break; }
  }
  e.w(SID_F3LO, 0); e.w(SID_F3HI, 0x80);
  e.w(SID_CR3, 0x80);
  uint32_t seen[8] = { 0 };
  int different = 0;
  for (int i = 0; i < 100; i++) {
    const uint8_t v = e.r(SID_OSC3);
    if (!(seen[v >> 5] >> (v & 31) & 1)) { seen[v >> 5] |= 1u << (v & 31); different++; }
    e.wait(50);
  }
  if (different < 30) { e.fault("NOISE: ONLY %d VALUES", different); res.faults++; }
  // Sawtooth and triangle together: a 6581's are nearly nothing, an 8580's far more (the report's)
  // over a whole slow turn (33ms): only an 8580's ever reaches $80
  e.w(SID_F3LO, 0); e.w(SID_F3HI, 0x02);
  e.w(SID_CR3, 0x30);
  for (int i = 0; i < 2000; i++) { const uint8_t v = e.r(SID_OSC3); if (v > res.combined) res.combined = v; e.wait(23); }
  e.w(SID_CR3, 0);
}

template <class Env> void sidEnvelope(Env& e, SidResult& res) {
  e.w(SID_AD3, 0x00); e.w(SID_SR3, 0xF0);
  e.w(SID_CR3, 0x00);
  e.wait(60000);
  const uint8_t rest = e.r(SID_ENV3);
  e.w(SID_CR3, 0x01);
  e.wait(50000);
  const uint8_t top = e.r(SID_ENV3);
  e.w(SID_SR3, 0x80);
  e.wait(80000);
  const uint8_t held = e.r(SID_ENV3);
  e.w(SID_CR3, 0x00);
  e.wait(80000);
  const uint8_t gone = e.r(SID_ENV3);
  if (rest || top != 0xFF || held != 0x88 || gone) {
    if (rest == top && top == held) e.fault("ENVELOPE 3 STUCK AT $%02X", top);
    else e.fault("ENVELOPE 3: %02X %02X %02X %02X, NOT 00 FF 88 00", rest, top, held, gone);
    res.faults++;
    return;
  }
  e.w(SID_AD3, 0x80);                                 // attack 8: 100ms
  e.w(SID_CR3, 0x01);
  const uint32_t t0 = e.us();
  e.wait(50000);
  const uint8_t half = e.r(SID_ENV3);
  const int want = (int)((e.us() - t0) * 255u / 100000u);
  if (half < want - 16 || half > want + 16) { e.fault("ENVELOPE 3 AT %d AFTER 50 MS, NOT %d", half, want); res.faults++; }
  e.w(SID_CR3, 0x00);
  e.w(SID_AD3, 0x00); e.w(SID_SR3, 0x00);
}

template <class Env> void sidPots(Env& e, SidResult& res) { e.wait(2000); res.potX = e.r(SID_POTX); res.potY = e.r(SID_POTY); }

// For the ears: a note from each voice (C, E, G), then the three through a filter opening and closing.
// To listen to, three times through: a note from each voice, then all three through a filter sweep, up and down.
template <class Env> void sidSounds(Env& e) {
  static const uint16_t note[3] = { 0x1168, 0x15EE, 0x1A13 };
  for (int round = 0; round < 3 && !e.stop(); round++) {
    sidQuiet(e);
    e.w(SID_VOL, 0x0F);
    for (int v = 0; v < 3 && !e.stop(); v++) {
      const uint8_t b = (uint8_t)(v * 7);
      e.w(b, (uint8_t)note[v]); e.w((uint8_t)(b + 1), (uint8_t)(note[v] >> 8));
      e.w((uint8_t)(b + 5), 0x09); e.w((uint8_t)(b + 6), 0x00);
      e.w((uint8_t)(b + 4), 0x11);
      e.wait(350000);
      e.w((uint8_t)(b + 4), 0x10);
    }
    e.w(SID_RES, 0xF7);
    e.w(SID_VOL, 0x1F);
    for (int v = 0; v < 3; v++) { const uint8_t b = (uint8_t)(v * 7); e.w((uint8_t)(b + 6), 0xF0); e.w((uint8_t)(b + 4), 0x21); }
    for (int i = 0; i < 100 && !e.stop(); i++) {
      e.w(SID_FCHI, (uint8_t)((i < 50 ? i : 99 - i) * 4));
      e.wait(9000);
    }
    sidQuiet(e);
    e.wait(250000);
  }
}
