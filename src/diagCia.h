// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's (diag.cpp) CIA tests, free of any hardware (as diagRam.h): the same code runs on the computer
// against simulated CIAs (tests/test_diagcia.cpp).
//
// Env:  void w(uint8_t reg, uint8_t data);   uint8_t r(uint8_t reg);   // the CIA's 16 registers; r() after all writes
//       bool intLow();                       // its interrupt line is LOW (CIA 1: /IRQ, CIA 2: /NMI)
//       uint32_t us();   void wait(uint32_t us);
//       bool stop();                         // give up
//       void fault(const char* f, ...);      // one more thing wrong
#pragma once
#include <stdint.h>

enum { CIA_PRA, CIA_PRB, CIA_DDRA, CIA_DDRB, CIA_TALO, CIA_TAHI, CIA_TBLO, CIA_TBHI, CIA_TOD10, CIA_TODS, CIA_TODM,
       CIA_TODH, CIA_SDR, CIA_ICR, CIA_CRA, CIA_CRB };

struct CiaResult {
  int faults = 0;
  bool portsWork = false;      // the port registers answer (the keyboard can be read)
  int mainsHz = 0;             // what the time of day clock gets: 50, 60 (0: nothing)
  uint64_t held = 0;           // CIA 1: the keyboard contacts closed, bit PA * 8 + PB
};

template <class Env> void ciaQuiet(Env& e) {       // as after a reset
  e.w(CIA_ICR, 0x7F);
  e.w(CIA_CRA, 0);
  e.w(CIA_CRB, 0);
  e.r(CIA_ICR);
}

// The timers' latches and counters, the rate they count at, the interrupt flags and the interrupt line.
template <class Env> void ciaTimers(Env& e, CiaResult& res, uint32_t clockHz, const char* intName) {
  static const uint16_t patterns[] = { 0x0000, 0xFFFF, 0x5555, 0xAAAA, 0x00FF, 0xFF00, 0x0F0F, 0x3333 };
  for (int t = 0; t < 2 && !e.stop(); t++) {
    const uint8_t lo = t ? CIA_TBLO : CIA_TALO, cr = t ? CIA_CRB : CIA_CRA, flag = t ? 2 : 1;
    const char name = t ? 'B' : 'A';
    const uint8_t hi = (uint8_t)(lo + 1);
    ciaQuiet(e);
    uint16_t bad = 0;
    for (uint16_t p : patterns) {
      e.w(lo, (uint8_t)p);
      e.w(hi, (uint8_t)(p >> 8));
      e.w(cr, 0x10);                                // load, stopped
      const uint16_t got = (uint16_t)(e.r(lo) | e.r(hi) << 8);
      bad |= (uint16_t)(got ^ p);
    }
    if (bad) { e.fault("TIMER %c: BITS $%04X WRONG", name, bad); res.faults++; continue; }
    // 20ms of PHI2
    e.w(lo, 0xFF); e.w(hi, 0xFF);
    e.w(cr, 0x11);
    e.r(cr);
    const uint32_t t0 = e.us();
    e.wait(20000);
    e.w(cr, 0);
    e.r(cr);
    const uint32_t cycles = (uint32_t)((uint64_t)(e.us() - t0) * clockHz / 1000000u);
    const uint32_t counted = 0xFFFFu - (uint32_t)(e.r(lo) | e.r(hi) << 8);
    if (counted < cycles - cycles / 50 || counted > cycles + cycles / 50) {
      if (!counted) e.fault("TIMER %c DOESN'T COUNT", name);
      else e.fault("TIMER %c COUNTS %lu, NOT %lu", name, (unsigned long)counted, (unsigned long)cycles);
      res.faults++;
      continue;
    }
    // One shot: it stops, sets its flag, and pulls the interrupt line when it may
    e.r(CIA_ICR);
    e.w(lo, 0xE8); e.w(hi, 0x03);
    e.w(cr, 0x19);
    e.wait(3000);
    const bool lineLow = e.intLow();
    const uint8_t crAfter = e.r(cr), icr = e.r(CIA_ICR), again = e.r(CIA_ICR);
    if (crAfter & 1) { e.fault("TIMER %c: ONE SHOT DOESN'T STOP", name); res.faults++; }
    if ((icr & 0x1F) != flag || (again & 0x1F)) { e.fault("TIMER %c: FLAGS $%02X THEN $%02X", name, icr, again); res.faults++; continue; }
    if (lineLow) { e.fault("%s LOW WITHOUT BEING ALLOWED", intName); res.faults++; continue; }
    e.w(CIA_ICR, (uint8_t)(0x80 | flag));
    e.w(cr, 0x19);
    e.wait(3000);
    const bool low = e.intLow();
    const uint8_t icr2 = e.r(CIA_ICR);
    e.wait(100);
    if (!low) { e.fault("%s STAYS HIGH (TIMER %c)", intName, name); res.faults++; }
    else if (e.intLow()) { e.fault("%s STAYS LOW (TIMER %c)", intName, name); res.faults++; }
    else if (icr2 != (uint8_t)(0x80 | flag)) { e.fault("INTERRUPT REGISTER $%02X, NOT $%02X", icr2, 0x80 | flag); res.faults++; }
    e.w(CIA_ICR, 0x7F);
  }
  if (res.faults || e.stop()) return;
  // Timer B counting timer A's underflows (every 100 cycles)
  ciaQuiet(e);
  e.w(CIA_TALO, 99); e.w(CIA_TAHI, 0);
  e.w(CIA_TBLO, 0xFF); e.w(CIA_TBHI, 0xFF);
  e.w(CIA_CRB, 0x51);
  e.w(CIA_CRA, 0x11);
  e.r(CIA_CRA);
  const uint32_t t0 = e.us();
  e.wait(20000);
  e.w(CIA_CRB, 0);
  e.r(CIA_CRB);
  const uint32_t want = (uint32_t)((uint64_t)(e.us() - t0) * clockHz / 100000000u);
  const uint32_t got = 0xFFFFu - (uint32_t)(e.r(CIA_TBLO) | e.r(CIA_TBHI) << 8);
  if (got + 5 < want || got > want + 5) { e.fault("TIMER B COUNTS %lu OF TIMER A'S %lu", (unsigned long)got, (unsigned long)want); res.faults++; }
  ciaQuiet(e);
}

// A byte out of the shift register, clocked by timer A.
template <class Env> void ciaShift(Env& e, CiaResult& res) {
  ciaQuiet(e);
  e.w(CIA_TALO, 10); e.w(CIA_TAHI, 0);
  e.w(CIA_CRA, 0x51);
  e.w(CIA_SDR, 0xA5);
  e.wait(1500);
  const uint8_t icr = e.r(CIA_ICR);
  if (!(icr & 8)) { e.fault("SHIFT REGISTER NEVER DONE"); res.faults++; }
  ciaQuiet(e);
}

// The time of day clock over noon (every digit carries), and the mains frequency its pin gets (9V AC).
template <class Env> void ciaTod(Env& e, CiaResult& res, bool pal) {
  const uint8_t cra = pal ? 0x80 : 0x00;
  e.w(CIA_CRA, cra);
  e.w(CIA_CRB, 0);
  e.w(CIA_TODH, 0x11); e.w(CIA_TODM, 0x59); e.w(CIA_TODS, 0x59); e.w(CIA_TOD10, 5);   // 11:59:59.5 AM
  uint8_t was = e.r(CIA_TOD10) & 0x0F;
  uint32_t first = 0, last = 0;
  int ticks = 0;
  const uint32_t t0 = e.us();
  while (ticks < 8 && e.us() - t0 < 1300000 && !e.stop()) {
    const uint8_t now = e.r(CIA_TOD10) & 0x0F;
    if (now == was) { e.wait(200); continue; }
    last = e.us();
    if (!ticks++) first = last;
    was = now;
  }
  if (e.stop()) return;
  if (!ticks) {
    e.fault("TIME OF DAY STOPPED: 9V AC OR CIA");
    res.faults++;
  } else if (ticks < 8) {
    e.fault("TIME OF DAY: %d TENTHS IN 1.3 SECONDS", ticks);
    res.faults++;
  } else {
    const uint8_t h = e.r(CIA_TODH), m = e.r(CIA_TODM), s = e.r(CIA_TODS), d = e.r(CIA_TOD10);
    const uint32_t tenth = (last - first) / 7;      // us: 100000 when the frequency is what CRA says
    const uint32_t hz = ((pal ? 5000000u : 6000000u) + tenth / 2) / tenth;
    res.mainsHz = (int)hz;
    if (hz < 48 || hz > 62) { e.fault("TIME OF DAY GETS %lu HZ", (unsigned long)hz); res.faults++; }
    else if (h != 0x92 || m || s || d != 3) { e.fault("TIME OF DAY %02X:%02X:%02X.%X, NOT 92:00:00.3", h, m, s, d); res.faults++; }
  }
  e.w(CIA_CRA, 0);
}

static inline const char* ciaBits(uint8_t bits, char* s) {   // "3 5"
  char* o = s;
  for (int i = 0; i < 8; i++) if (bits >> i & 1) { if (o != s) *o++ = ' '; *o++ = (char)('0' + i); }
  *o = 0;
  return s;
}

// The direction registers, on the lines nothing else minds (MASK).
template <class Env> bool ciaDirections(Env& e, CiaResult& res, uint8_t reg, uint8_t mask, uint8_t others) {
  uint8_t bad = 0;
  for (uint8_t v : { 0x00, 0xFF, 0x55, 0xAA, 0x33, 0x0F }) {
    e.w(reg, (uint8_t)((v & mask) | others));
    bad |= (uint8_t)((e.r(reg) ^ v) & mask);
  }
  e.w(reg, others);
  if (!bad) return true;
  char s[20];
  e.fault("PORT %c: DIRECTION BITS %s WRONG", reg == CIA_DDRA ? 'A' : 'B', ciaBits(bad, s));
  res.faults++;
  return false;
}

// CIA 1's ports are the keyboard and the joysticks: all inputs, pulled up. Each line LOW alone must be seen on its own
// pin and nowhere else: anywhere else is a key held down, or a short.
template <class Env> void ciaKeyboardPorts(Env& e, CiaResult& res) {
  char s[20];
  e.w(CIA_PRA, 0xFF); e.w(CIA_PRB, 0xFF);
  const bool a = ciaDirections(e, res, CIA_DDRA, 0xFF, 0), b = ciaDirections(e, res, CIA_DDRB, 0xFF, 0);
  res.portsWork = a && b;
  if (!res.portsWork) return;
  e.wait(100);
  const uint8_t idle[2] = { e.r(CIA_PRA), e.r(CIA_PRB) };
  for (int p = 0; p < 2; p++) if (idle[p] != 0xFF) {
    e.fault("P%c%s LOW: JOYSTICK %d HELD, OR A SHORT", 'A' + p, ciaBits((uint8_t)~idle[p], s), p ? 1 : 2);
    res.faults++;
  }
  uint8_t dead[2] = { 0, 0 }, together[2] = { 0, 0 };
  uint64_t seen[2] = { 0, 0 };
  for (int p = 0; p < 2; p++) for (int i = 0; i < 8; i++) {
    const uint8_t bit = (uint8_t)(1u << i);
    if (!(idle[p] & bit)) continue;
    e.w((uint8_t)(CIA_PRA + p), (uint8_t)~bit);
    e.w((uint8_t)(CIA_DDRA + p), bit);
    e.wait(20);
    const uint8_t own = e.r((uint8_t)(CIA_PRA + p)), other = e.r((uint8_t)(CIA_PRB - p));
    if (own & bit) dead[p] |= bit;
    if (idle[p] & ~own & ~bit) together[p] |= (uint8_t)(bit | (idle[p] & ~own));
    for (int j = 0; j < 8; j++) if ((idle[1 - p] & ~other) >> j & 1) seen[p] |= 1ull << (p ? j * 8 + i : i * 8 + j);
    e.w((uint8_t)(CIA_DDRA + p), 0);
    e.w((uint8_t)(CIA_PRA + p), 0xFF);
    e.wait(20);
  }
  res.held = seen[0] | seen[1];
  for (int p = 0; p < 2; p++) {
    if (dead[p]) { e.fault("P%c%s DOESN'T GO LOW", 'A' + p, ciaBits(dead[p], s)); res.faults++; }
    if (together[p] && !res.held) { e.fault("P%c%s SHORTED TOGETHER", 'A' + p, ciaBits(together[p], s)); res.faults++; }
  }
}

// CIA 2's: the VIC's bank (PA0-1), the serial bus through its drivers (PA4 CLK out seen on PA6, PA5 DATA out on PA7).
// Not touched: ATN (PA3: every drive would listen), the user port's lines (something may be plugged in) but for their
// direction, driven HIGH.
template <class Env> void ciaSerialPorts(Env& e, CiaResult& res) {
  char s[20];
  e.w(CIA_PRA, 0x07); e.w(CIA_PRB, 0xFF);
  const bool a = ciaDirections(e, res, CIA_DDRA, 0x07, 0x38), b = ciaDirections(e, res, CIA_DDRB, 0xFF, 0);
  res.portsWork = a && b;
  if (!res.portsWork) return;
  e.w(CIA_DDRA, 0x3F);
  uint8_t bad = 0;
  for (uint8_t v = 0; v < 8; v++) { e.w(CIA_PRA, v); e.wait(20); bad |= (uint8_t)((e.r(CIA_PRA) ^ v) & 7); }
  e.w(CIA_PRA, 0x07);
  if (bad) { e.fault("PA%s STUCK%s", ciaBits(bad, s), bad & 3 ? " (VIC BANK)" : ""); res.faults++; }
  // The drives had the C64's reset too: up to 3 seconds for them to let go of the bus.
  const uint32_t t0 = e.us();
  while ((e.r(CIA_PRA) & 0xC0) != 0xC0 && e.us() - t0 < 3000000 && !e.stop()) e.wait(1000);
  for (int i = 0; i < 2 && !e.stop(); i++) {
    const uint8_t out = (uint8_t)(0x10u << i), in = (uint8_t)(0x40u << i);
    const char* const name = i ? "DATA" : "CLK";
    if (!(e.r(CIA_PRA) & in)) { e.fault("SERIAL %s LOW: A DRIVE OR THE 7406", name); res.faults++; continue; }
    e.w(CIA_PRA, (uint8_t)(0x07 | out));
    e.wait(100);
    const uint8_t got = e.r(CIA_PRA);
    e.w(CIA_PRA, 0x07);
    e.wait(100);
    if (got & in) { e.fault("SERIAL %s DOESN'T GO LOW", name); res.faults++; }
    else if (!(e.r(CIA_PRA) & in)) { e.fault("SERIAL %s STAYS LOW", name); res.faults++; }
  }
}
