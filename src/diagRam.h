// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's RAM tests (diag.cpp), free of any hardware: a Bus does the reads and writes, so the same code runs
// on the computer against simulated faults (tests/test_diagram.cpp).
//
// Bus:  void w(uint16_t addr, uint8_t data);
//       void r(uint16_t addr, uint8_t want);   // may be queued: calls fault.check(addr, want, got) when it is known
//       void flush();                          // every read queued has been checked
//       uint8_t rd(uint16_t addr);             // a read now (after a flush)
//       bool stop();                           // give up
#pragma once
#include <stdint.h>

struct RamRange { uint32_t lo, hi; };  // [lo, hi)

struct RamFault {
  uint8_t mask = 0xFF;      // the bits there are (colour RAM: 0x0F)
  uint32_t count = 0;       // reads that were wrong
  uint8_t bits = 0;         // the data bits ever wrong
  uint8_t dataLines = 0;    // the bits wrong in the data line test (at every address tried)
  uint16_t addrLines = 0;   // the address lines that don't select separate cells
  uint16_t firstAddr = 0;   // the first wrong read
  uint8_t firstWant = 0, firstGot = 0;

  inline void check(uint16_t addr, uint8_t want, uint8_t got) {
    const uint8_t bad = (uint8_t)((want ^ got) & mask);
    if (!bad) return;
    if (!count) { firstAddr = addr; firstWant = want & mask; firstGot = got & mask; }
    count++;
    bits |= bad;
  }
  bool ok() const { return !count && !dataLines && !addrLines; }
};

static inline bool ramInRanges(uint32_t a, const RamRange* r, int n) {
  for (int i = 0; i < n; i++) if (a >= r[i].lo && a < r[i].hi) return true;
  return false;
}

// Each data bit alone HIGH, then alone LOW, at a few addresses. The complement goes to another address in between:
// with no RAM answering, the bus's capacitance would give back the byte just written. A bit is a data line fault if
// it is wrong at all of them.
template <class Bus> void ramTestDataLines(Bus& b, RamFault& f, const RamRange* rg, int n) {
  uint8_t all = f.mask;
  for (int i = 0; i < 4; i++) {
    const RamRange& r = rg[i % n];
    const uint32_t size = r.hi - r.lo;
    const uint16_t a = (uint16_t)(r.lo + (size / 4) * (uint32_t)i + 0x55u), other = (uint16_t)(a ^ 0x2Au);
    uint8_t bad = 0;
    for (int k = 0; k < 16; k++) {
      const uint8_t v = (uint8_t)(k < 8 ? 1u << k : ~(1u << (k - 8)));
      b.w(a, v);
      b.w(other, (uint8_t)~v);
      const uint8_t got = b.rd(a);
      f.check(a, v, got);
      bad |= (uint8_t)((got ^ v) & f.mask);
    }
    all &= bad;
  }
  f.dataLines |= all;
}

// Address lines: base and base ^ each power of two must be separate cells. Judged on the data bits that work.
template <class Bus> void ramTestAddressLines(Bus& b, RamFault& f, const RamRange* rg, int n) {
  const uint8_t good = (uint8_t)(f.mask & ~f.dataLines);
  if (!good) return;
  const uint16_t base = (uint16_t)rg[0].lo;
  uint16_t at[16];
  uint8_t line[16];
  int m = 0;
  for (int k = 0; k < 16; k++) {
    const uint16_t a = (uint16_t)(base ^ (1u << k));
    if (ramInRanges(a, rg, n)) { at[m] = a; line[m++] = (uint8_t)k; }
  }
  const uint8_t bg = 0x55, mark = 0xAA;
  auto isMark = [&](uint8_t v) { return ((v ^ mark) & good) == 0; };
  // One cell marked at a time, all the others background: a mark seen anywhere else is the same cell.
  for (int t = -1; t < m; t++) {
    b.w(base, bg);
    for (int i = 0; i < m; i++) b.w(at[i], bg);
    b.w(t < 0 ? base : at[t], mark);
    if (t >= 0 && isMark(b.rd(base))) f.addrLines |= (uint16_t)(1u << line[t]);
    for (int i = 0; i < m; i++) {
      if (i == t || !isMark(b.rd(at[i]))) continue;
      f.addrLines |= (uint16_t)(1u << line[i]);
      if (t >= 0) f.addrLines |= (uint16_t)(1u << line[t]);
    }
  }
}

// March C- on one background: up (w0) up (r0,w1) up (r1,w0) down (r0,w1) down (r1,w0) (r0). Finds stuck cells, cells
// that don't change, address decoder faults and one cell disturbing another.
template <class Bus> bool ramMarch(Bus& b, RamFault&, const RamRange* rg, int n, uint8_t v0) {
  const uint8_t v1 = (uint8_t)~v0;
  for (int e = 0; e < 6; e++) {
    const bool down = e == 3 || e == 4;
    const uint8_t want = (e == 1 || e == 3 || e == 5) ? v0 : v1;
    for (int i = 0; i < n; i++) {
      const RamRange& r = rg[down ? n - 1 - i : i];
      const uint32_t size = r.hi - r.lo;
      for (uint32_t k = 0; k < size; k++) {
        const uint16_t a = (uint16_t)(down ? r.hi - 1 - k : r.lo + k);
        if (e == 0) {
          b.w(a, v0);
        } else {
          b.r(a, want);
          if (e != 5) b.w(a, (uint8_t)~want);
        }
        if ((k & 255u) == 255u && b.stop()) { b.flush(); return false; }
      }
    }
  }
  b.flush();
  return true;
}

// Bits of one byte disturbing each other need every pair of bits to differ in some background.
static const uint8_t RAM_BACKGROUNDS[4] = { 0x00, 0x55, 0x33, 0x0F };

// Everything. False: stopped part way.
template <class Bus> bool ramTestAll(Bus& b, RamFault& f, const RamRange* rg, int n) {
  ramTestDataLines(b, f, rg, n);
  ramTestAddressLines(b, f, rg, n);
  for (int i = 0; i < 4; i++) if (!ramMarch(b, f, rg, n, RAM_BACKGROUNDS[i])) return false;
  return true;
}
