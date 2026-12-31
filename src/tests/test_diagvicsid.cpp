// SPDX-License-Identifier: GPL-3.0-or-later
// The diagnostic's VIC-II and SID tests (diagVicSid.h) against simulated chips with one fault at a time: the good ones
// must pass, each fault must be found, and named.
//   c++ -std=c++17 -O2 -o test_diagvicsid test_diagvicsid.cpp && ./test_diagvicsid
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <initializer_list>
#include <string>
#include "../diagVicSid.h"
#include "simvicsid.h"

static uint8_t ram[65536], chargen[4096];
template <class Chip> struct Env {
  Chip& c; uint32_t hz; std::string text;
  void w(uint8_t r, uint8_t d) { c.advance(1); c.write(r, d); }
  uint8_t r(uint8_t r) { c.advance(1); return c.read(r); }
  uint32_t us() { return (uint32_t)(c.cycles * 1000000ull / hz); }
  void wait(uint32_t u) { for (uint64_t n = (uint64_t)u * hz / 1000000u; n; n -= n > 50 ? 50 : n) c.advance(n > 50 ? 50 : n); }
  bool stop() { return false; }
  void fault(const char* f, ...) { char l[100]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); text += l; text += "; "; }
  bool intLow() { c.advance(1); return c.irq(); }
  void pen(bool low) { c.pen(low); }
  void ram(uint16_t a, uint8_t d) { c.advance(1); ::ram[a] = d; }
  uint8_t paper() { return 0; }
  uint8_t banner() { return 0; }
  void bank(int b) { c.bank = b; }
};

int main() {
  for (int i = 0; i < 8; i++) chargen[0xA0 * 8 + i] = 0xFF;
  struct Case { const char* fault; const char* want; };
  static const Case vics[] = {
    { "", "" }, { "ntsc", "" }, { "reg0d", "$D00D: BITS $10" }, { "rasterdead", "RASTER DOESN'T" }, { "slowline", "OF 64 CYCLES" },
    { "noirqline", "/IRQ STAYS HIGH" }, { "cmp8", "NOT 258" }, { "sprite5", "SPRITES 5 DON'T" }, { "msb2", "SPRITES 2 DON'T TOUCH THE TEXT" },
    { "nopen", "LIGHT PEN" }, { "bank2", "BANK 2" }, { "nochargen", "CHARACTER ROM" } };
  static const Case sids[] = {
    { "", "" }, { "absent", "DOESN'T RUN" }, { "oscdead", "DOESN'T RUN" }, { "freq9", "BITS $0200" }, { "notri", "TRIANGLE" }, { "pw", "PULSE" },
    { "nonoise", "NOISE" }, { "envdead", "STUCK AT $00" }, { "slowattack", "AFTER 50 MS" } };
  int bad = 0, n = 0;
  auto judge = [&](const char* chip, const Case& k, int faults, const std::string& text) {
    const bool ok = *k.want ? faults && text.find(k.want) != std::string::npos : !faults;
    printf("%s %s %-10s %s\n", ok ? "PASS" : "FAIL", chip, k.fault, text.c_str());
    bad += !ok; n++;
  };
  for (const Case& k : vics) {
    SimVic c(k.fault);
    c.ram = ram; c.chargen = chargen;
    c.reg[0x11] = 0x1B; c.reg[0x18] = 0xCF;
    Env<SimVic> e{ c, strcmp(k.fault, "ntsc") ? 985248u : 1022727u, "" };
    VicResult r;
    vicRaster(e, r, e.hz); vicRegisters(e, r);
    if (r.lines) { vicInterrupt(e, r); vicSprites(e, r); vicPen(e, r); c.feed = false; vicMemory(e, r); }
    judge("VIC", k, r.faults, e.text);
  }
  for (const Case& k : sids) {
    SimSid c(k.fault);
    struct SidEnv { SimSid& c; std::string text;
      void w(uint8_t r, uint8_t d) { c.advance(1); c.write(r, d); }
      uint8_t r(uint8_t r) { c.advance(1); return c.read(r); }
      uint32_t us() { return (uint32_t)(c.cycles * 1000000ull / 985248u); }
      void wait(uint32_t u) { for (uint64_t n = (uint64_t)u * 985248u / 1000000u; n; n--) c.advance(1); }
      bool stop() { return false; }
      void fault(const char* f, ...) { char l[100]; va_list a; va_start(a, f); vsnprintf(l, sizeof l, f, a); va_end(a); text += l; text += "; "; }
    } e{ c, "" };
    SidResult r;
    sidQuiet(e); sidOscillator(e, r, 985248);
    if (strcmp(k.fault, "absent")) sidEnvelope(e, r);
    sidPots(e, r); sidSounds(e);
    judge("SID", k, r.faults, e.text);
  }
  printf("compared %d simulated chips, %d failed\n", n, bad);
  return bad != 0;
}
