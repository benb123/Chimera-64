// SPDX-License-Identifier: GPL-3.0-or-later
// A 6526 good enough for the diagnostic's tests (test_diagcia.cpp), with faults by name. CYCLES: PHI2.
#pragma once
#include <stdint.h>
#include <string.h>

struct SimCia {
  int which; const char* f;
  uint64_t cycles = 0;
  uint8_t pr[2] = { 0, 0 }, ddr[2] = { 0, 0 }, cr[2] = { 0, 0 }, flags = 0, mask = 0;
  uint32_t latch[2] = { 0xFFFF, 0xFFFF }, cnt[2] = { 0xFFFF, 0xFFFF };
  int shift = 0;                    // timer A underflows to the end of the byte
  uint8_t tod[4] = { 0, 0, 0, 1 };  // tenths, s, m, h
  bool todRun = false; uint64_t todNext = 0;
  SimCia(int w, const char* fault) : which(w), f(fault) {}
  bool is(const char* n) const { return !strcmp(f, n); }
  bool line() const { if (is("intstuck")) return true; return (flags & mask & 0x1F) && !is("nointline"); }
  void flag(uint8_t b) { if (!is("noflag")) flags |= b; }
  static uint8_t bcd(uint8_t v) { v++; if ((v & 15) > 9) v = (uint8_t)((v & 0xF0) + 16); return v; }
  void tenth() {
    if (++tod[0] < 10) return;
    tod[0] = 0;
    if ((tod[1] = bcd(tod[1])) < 0x60) return;
    tod[1] = 0;
    if (is("todcarry")) return;
    if ((tod[2] = bcd(tod[2])) < 0x60) return;
    tod[2] = 0;
    uint8_t h = tod[3] & 0x1F, pm = tod[3] & 0x80;
    if (h == 0x12) h = 1; else { h = bcd(h); if (h == 0x12) pm ^= 0x80; }
    tod[3] = h | pm;
  }
  uint32_t run(int t, uint64_t n) {       // N counts: how many underflows
    if (!(cr[t] & 1)) return 0;
    uint32_t under = 0;
    while (n) {
      if (n <= cnt[t]) { cnt[t] -= (uint32_t)n; break; }
      n -= cnt[t] + 1;
      cnt[t] = latch[t];
      under++;
      if (cr[t] & 8) { if (!is("oneshot")) cr[t] &= ~1; break; }
    }
    return under;
  }
  void advance(uint64_t n) {
    cycles += n;
    const uint32_t a = run(0, is("tafast") ? n * 2 : n);
    if (a) flag(1);
    if (shift && a) { shift -= (int)a; if (shift <= 0) { shift = 0; if (!is("nosdr")) flag(8); } }
    const uint32_t b = is("tbdead") ? 0 : run(1, (cr[1] & 0x60) == 0x40 ? (is("nocascade") ? 0 : a) : n);
    if (b) flag(2);
    while (todRun && !is("notod") && cycles >= todNext) { tenth(); todNext += is("60hz") ? 82104 : 98525; }
  }
  // The pins: outputs drive, inputs are pulled up, what is on them outside pulls LOW.
  uint8_t pins(int p) const {
    uint8_t v[2];
    for (int k = 0; k < 2; k++) v[k] = (uint8_t)(pr[k] | ~ddr[k]);
    if (is("pa2dead")) v[0] |= 4;
    if (which == 1) {
      if (is("pb1low")) v[1] &= ~2;
      if (is("pb34short") && (v[1] & 0x18) != 0x18) v[1] &= ~0x18;
      if (is("keyheld") && (!(v[0] & 2) || !(v[1] & 0x80))) { v[0] &= ~2; v[1] &= ~0x80; }
    } else {
      if (is("pa1stuck")) v[0] |= 2;
      v[0] = (uint8_t)((v[0] & 0x3F) | (v[0] & 0x10 && !is("clkdead") ? 0 : 0x40) | (v[0] & 0x20 || is("datalow") ? 0 : 0x80));
    }
    return v[p];
  }
  void write(uint8_t r, uint8_t d) {
    if (is("absent")) return;
    switch (r & 15) {
      case 0: case 1: pr[r] = d; break;
      case 2: ddr[0] = d; break;
      case 3: ddr[1] = is("ddrb5") ? d & ~0x20 : d; break;
      case 4: latch[0] = (latch[0] & 0xFF00) | (is("talo3") ? d & ~8 : d); break;
      case 5: latch[0] = (latch[0] & 0xFF) | d << 8; if (!(cr[0] & 1)) cnt[0] = latch[0]; break;
      case 6: latch[1] = (latch[1] & 0xFF00) | d; break;
      case 7: latch[1] = (latch[1] & 0xFF) | d << 8; if (!(cr[1] & 1)) cnt[1] = latch[1]; break;
      case 8: tod[0] = d & 15; todRun = true; todNext = cycles + 50000; break;
      case 9: case 10: tod[r - 8] = d; break;
      case 11: tod[3] = d; todRun = false; break;
      case 12: if (cr[0] & 0x40) shift = 16; break;
      case 13: if (d & 0x80) mask |= d & 0x1F; else mask &= ~d; break;
      case 14: case 15: cr[r - 14] = d & ~0x10; if (d & 0x10) cnt[r - 14] = latch[r - 14]; break;
    }
  }
  uint8_t read(uint8_t r) {
    if (is("absent")) return 0xFF;
    switch (r & 15) {
      case 0: case 1: return pins(r);
      case 2: case 3: return ddr[r - 2];
      case 4: case 6: return (uint8_t)cnt[(r - 4) / 2];
      case 5: case 7: return (uint8_t)(cnt[(r - 5) / 2] >> 8);
      case 8: case 9: case 10: case 11: return tod[r - 8];
      case 13: { const uint8_t v = (uint8_t)(flags | (flags & mask ? 0x80 : 0)); flags = 0; return v; }
      case 14: case 15: return cr[r - 14];
    }
    return 0;
  }
};
