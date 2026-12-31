// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's CIA tests (diagCia.h) against a simulated CIA with one fault at a time: the good one must pass, each
// fault must be found, and named.
//   c++ -std=c++17 -O2 -o test_diagcia test_diagcia.cpp && ./test_diagcia
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <initializer_list>
#include <string>
#include "../diagCia.h"
#include "simcia.h"

struct Env {
  SimCia& c; std::string text;
  void w(uint8_t r, uint8_t d) { c.advance(1); c.write(r, d); }
  uint8_t r(uint8_t r) { c.advance(1); return c.read(r); }
  bool intLow() { return c.line(); }
  uint32_t us() { c.advance(1); return (uint32_t)(c.cycles * 1000000ull / 985248u); }
  void wait(uint32_t u) { c.advance((uint64_t)u * 985248u / 1000000u); }
  bool stop() { return false; }
  void fault(const char* f, ...) { char l[100]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); text += l; text += "; "; }
};

int main() {
  struct { int cia; const char* fault; const char* want; } cases[] = {
    { 1, "", "" }, { 2, "", "" }, { 1, "60hz", "" }, { 1, "keyheld", "" },
    { 1, "talo3", "TIMER A: BITS $0008" }, { 2, "tbdead", "TIMER B DOESN'T COUNT" }, { 1, "tafast", "TIMER A COUNTS" },
    { 1, "oneshot", "ONE SHOT" }, { 1, "noflag", "FLAGS $00" }, { 1, "nointline", "/IRQ STAYS HIGH" },
    { 2, "intstuck", "/NMI" }, { 2, "nocascade", "OF TIMER A" }, { 1, "nosdr", "SHIFT" }, { 1, "notod", "9V AC" },
    { 2, "todcarry", "TIME OF DAY 11" }, { 1, "ddrb5", "PORT B: DIRECTION BITS 5" }, { 1, "pa2dead", "PA2 DOESN'T GO LOW" },
    { 1, "pb34short", "PB3 4 SHORTED" }, { 1, "pb1low", "PB1 LOW" }, { 2, "pa1stuck", "PA1 STUCK" },
    { 2, "clkdead", "CLK DOESN'T GO LOW" }, { 2, "datalow", "SERIAL DATA LOW" }, { 1, "absent", "DIRECTION" },
  };
  int bad = 0;
  for (auto& k : cases) {
    SimCia c(k.cia, k.fault);
    Env e{ c, "" };
    CiaResult r;
    const char* line = k.cia == 1 ? "/IRQ" : "/NMI";
    if (k.cia == 1) ciaKeyboardPorts(e, r); else ciaSerialPorts(e, r);
    if (r.portsWork) { ciaTimers(e, r, 985248, line); ciaShift(e, r); ciaTod(e, r, true); }
    bool ok = *k.want ? r.faults && e.text.find(k.want) != std::string::npos : !r.faults;
    if (!strcmp(k.fault, "60hz")) ok = ok && r.mainsHz == 60;
    else if (!*k.fault) ok = ok && r.mainsHz == 50 && !r.held;
    if (!strcmp(k.fault, "keyheld")) ok = ok && r.held == 1ull << (1 * 8 + 7);
    printf("%s CIA %d %-10s %s\n", ok ? "PASS" : "FAIL", k.cia, k.fault, e.text.c_str());
    bad += !ok;
  }
  printf("compared %d simulated CIAs, %d failed\n", (int)(sizeof cases / sizeof *cases), bad);
  return bad != 0;
}
