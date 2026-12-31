// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's RAM tests (diagRam.h) against simulated faults. On the computer: tools/run_host_tests.sh, or
//   c++ -std=c++17 -O2 -o /tmp/t src/tests/test_diagram.cpp && /tmp/t
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include "../diagRam.h"

enum Kind { GOOD, STUCK_BIT, STUCK_CELL, NO_RISE, NO_FALL, COUPLED_CELLS, COUPLED_BITS, ADDR_LOW, ADDR_HIGH, ADDR_AND,
            ADDR_OR, NO_RAM, DATA_SHORT };

struct Sim {
  RamFault* f;
  Kind kind; int p = 0, q = 0; uint16_t cell = 0, cell2 = 0; bool one = false;
  uint8_t mem[65536]; uint8_t bus = 0;
  uint64_t ops = 0;
  Sim(RamFault* fault, Kind k) : f(fault), kind(k) { for (auto& m : mem) m = (uint8_t)rand(); }
  uint16_t map(uint16_t a) {
    const bool x = a >> p & 1, y = a >> q & 1;
    switch (kind) {
      case ADDR_LOW:  return (uint16_t)(a & ~(1u << p));
      case ADDR_HIGH: return (uint16_t)(a | 1u << p);
      case ADDR_AND: case ADDR_OR: {
        const bool v = kind == ADDR_AND ? (x && y) : (x || y);
        a = (uint16_t)(a & ~(1u << p | 1u << q));
        return (uint16_t)(v ? a | 1u << p | 1u << q : a);
      }
      default: return a;
    }
  }
  uint8_t shorted(uint8_t d) {
    if (kind != DATA_SHORT) return d;
    const bool v = (d >> p & 1) && (d >> q & 1);
    d = (uint8_t)(d & ~(1u << p | 1u << q));
    return (uint8_t)(v ? d | 1u << p | 1u << q : d);
  }
  void w(uint16_t a0, uint8_t d) {
    ops++;
    bus = d;
    if (kind == NO_RAM) return;
    d = shorted(d);
    const uint16_t a = map(a0);
    const uint8_t was = mem[a], bit = (uint8_t)(1u << p);
    if (a == cell && kind == NO_RISE && !(was & bit)) d &= (uint8_t)~bit;
    if (a == cell && kind == NO_FALL && (was & bit)) d |= bit;
    if (a == cell && kind == COUPLED_BITS && ((was ^ d) & bit) && ((d & bit) != 0) == one)
      d = (uint8_t)(one ? d | 1u << q : d & ~(1u << q));       // bit p changing drags bit q along
    mem[a] = d;
    if (a == cell && kind == COUPLED_CELLS && ((was ^ d) & bit) && ((d & bit) != 0) == one) mem[cell2] ^= (uint8_t)(1u << q);
  }
  uint8_t rd(uint16_t a0) {
    ops++;
    if (kind == NO_RAM) return bus;                            // the bus's capacitance
    const uint16_t a = map(a0);
    uint8_t d = mem[a];
    const uint8_t bit = (uint8_t)(1u << p);
    if (kind == STUCK_BIT || (kind == STUCK_CELL && a == cell)) d = one ? d | bit : (uint8_t)(d & ~bit);
    return bus = shorted(d);
  }
  void r(uint16_t a, uint8_t want) { f->check(a, want, rd(a)); }
  void flush() {}
  bool stop() { return false; }
};

static int fails = 0, cases = 0;
static void expect(bool ok, const char* what, const Sim& s, const RamFault& f) {
  cases++;
  if (ok) return;
  fails++;
  printf("FAIL %s: kind %d p %d q %d cell %04X/%04X one %d -> count %u bits %02X data %02X addr %04X\n", what, s.kind,
         s.p, s.q, s.cell, s.cell2, s.one, f.count, f.bits, f.dataLines, f.addrLines);
}

int main() {
  static const RamRange visible[2] = { { 0x0000, 0xA000 }, { 0xC000, 0xD000 } }, all[1] = { { 0, 0x10000 } },
                        colour[1] = { { 0xD800, 0xDC00 } };
  struct Set { const RamRange* r; int n; uint8_t mask; int aLines; } sets[3] = { { visible, 2, 0xFF, 16 }, { all, 1, 0xFF, 16 },
                                                                             { colour, 1, 0x0F, 10 } };
  srand(64);
  for (const Set& st : sets) {
    const int nb = st.mask == 0xFF ? 8 : 4;
    auto run = [&](Sim& s, RamFault& f) { f.mask = st.mask; ramTestAll(s, f, st.r, st.n); };
    auto anyCell = [&]() { uint32_t a; do a = (uint32_t)rand() & 0xFFFF; while (!ramInRanges(a, st.r, st.n)); return (uint16_t)a; };
    { RamFault f; Sim s(&f, GOOD); run(s, f); expect(f.ok(), "good RAM passes", s, f);
      printf("  %u ranges from $%04X: %.2f million accesses\n", st.n, st.r[0].lo, s.ops / 1e6); }
    { RamFault f; Sim s(&f, NO_RAM); run(s, f); expect(f.dataLines == st.mask, "no RAM: all data lines", s, f); }
    for (int p = 0; p < nb; p++) for (int one = 0; one < 2; one++) {
      RamFault f; Sim s(&f, STUCK_BIT); s.p = p; s.one = one; run(s, f);
      expect(f.dataLines == 1 << p && f.bits == 1 << p && !f.addrLines, "stuck data bit named", s, f);
    }
    for (int p = 0; p < nb; p++) for (int q = p + 1; q < nb; q++) {
      RamFault f; Sim s(&f, DATA_SHORT); s.p = p; s.q = q; run(s, f);
      expect(f.dataLines == (1 << p | 1 << q) && !f.addrLines, "shorted data lines named", s, f);
    }
    for (int p = 0; p < st.aLines; p++) for (Kind k : { ADDR_LOW, ADDR_HIGH }) {
      RamFault f; Sim s(&f, k); s.p = p; run(s, f);
      expect(f.addrLines == 1 << p && !f.dataLines, "stuck address line named", s, f);
    }
    for (int p = 0; p < st.aLines; p++) for (int q = p + 1; q < st.aLines; q++) for (Kind k : { ADDR_AND, ADDR_OR }) {
      RamFault f; Sim s(&f, k); s.p = p; s.q = q; run(s, f);
      expect(f.addrLines == (1 << p | 1 << q) && !f.dataLines, "shorted address lines named", s, f);
    }
    for (int i = 0; i < 60; i++) {
      for (Kind k : { STUCK_CELL, NO_RISE, NO_FALL, COUPLED_CELLS, COUPLED_BITS }) {
        RamFault f; Sim s(&f, k);
        s.p = rand() % nb; do s.q = rand() % nb; while (s.q == s.p);
        s.one = rand() & 1; s.cell = anyCell(); do s.cell2 = anyCell(); while (s.cell2 == s.cell);
        run(s, f);
        const uint8_t bit = (uint8_t)(1 << (k == COUPLED_CELLS || k == COUPLED_BITS ? s.q : s.p));
        const uint16_t where = k == COUPLED_CELLS ? s.cell2 : s.cell;
        expect(f.count && f.bits == bit && f.firstAddr == where && !f.addrLines && !f.dataLines, "one bad cell found", s, f);
      }
    }
  }
  printf("compared %d simulated faults, %d failed\n", cases, fails);
  return fails != 0;
}
