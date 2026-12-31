// SPDX-License-Identifier: GPL-3.0-or-later
// A VIC-II and a SID good enough for the diagnostic's tests (test_diagvicsid.cpp), with faults by name.
#pragma once
#include <stdint.h>
#include <string.h>

struct SimVic {
  const char* f; int lines = 312, perLine = 63;
  uint64_t cycles = 0;
  uint8_t reg[64] = { 0 }, flags = 0, ss = 0, sb = 0, lpx = 0, lpy = 0;
  bool feed = true, penLow = false;              // feed: the board's screen (the block at row 23), else ram[]
  int bank = 0;
  const uint8_t* ram = nullptr; const uint8_t* chargen = nullptr;
  uint64_t lastLine = 0;
  explicit SimVic(const char* fault) : f(fault) { if (is("ntsc")) { lines = 263; perLine = 65; } if (is("slowline")) perLine = 64; }
  bool is(const char* n) const { return !strcmp(f, n); }
  int line() const { return is("rasterdead") ? 0 : (int)(cycles / perLine % lines); }
  bool irq() const { return (flags & reg[0x1A] & 0x0F) && !is("noirqline"); }
  void collide() {                               // once a frame
    uint8_t on = reg[0x15];
    if (is("sprite5")) on &= ~0x20;
    int x[8], y[8];
    for (int i = 0; i < 8; i++) { x[i] = reg[i * 2] | (reg[0x10] >> i & 1) << 8; y[i] = reg[i * 2 + 1]; if (is("msb2") && i == 2) x[i] &= 255; }
    for (int i = 0; i < 8; i++) for (int j = 0; j < i; j++) if ((on >> i & 1) && (on >> j & 1) && abs(x[i] - x[j]) < 24 && abs(y[i] - y[j]) < 21) {
      if (!ss) flags |= 4;
      ss |= (uint8_t)(1 << i | 1 << j);
    }
    for (int i = 0; i < 8; i++) {
      if (!(on >> i & 1)) continue;
      bool t;
      if (feed) t = x[i] < 320 && x[i] + 24 > 296 && y[i] < 243 && y[i] + 21 > 234;
      else {
        const int b = is("bank2") && bank == 2 ? 0 : bank;
        const uint8_t* m = ram + b * 0x4000;
        const int scr = (reg[0x18] >> 4) * 1024, chr = (reg[0x18] >> 1 & 7) * 2048;
        const uint8_t code = m[scr + 240];
        const uint8_t g = chr == 0x1000 && !(b & 1) && !is("nochargen") ? chargen[code * 8 + 3] : m[chr + code * 8 + 3];
        t = g && m[m[scr + 0x3F8] * 64];
      }
      if (t) { if (!sb) flags |= 2; sb |= (uint8_t)(1 << i); }
    }
  }
  void advance(uint64_t n) {
    cycles += n;
    const uint64_t now = cycles / perLine;
    while (lastLine < now) {
      lastLine++;
      const int l = is("rasterdead") ? 0 : (int)(lastLine % lines);
      if (l == (reg[0x12] | (is("cmp8") ? 0 : (reg[0x11] & 0x80) << 1)) && !is("rasterdead")) flags |= 1;
      if (l == 290 % lines) collide();
    }
  }
  void pen(bool low) { if (low && !penLow && !is("nopen")) { lpy = (uint8_t)line(); flags |= 8; } penLow = low; }
  void write(uint8_t r, uint8_t d) { r &= 63; if (r == 0x19) { flags &= ~d; return; } reg[r] = is("reg0d") && r == 0x0D ? d & ~0x10 : d; }
  uint8_t read(uint8_t r) {
    r &= 63;
    switch (r) {
      case 0x11: return (uint8_t)((reg[r] & 0x7F) | (line() >> 1 & 0x80));
      case 0x12: return (uint8_t)line();
      case 0x13: return lpx;
      case 0x14: return lpy;
      case 0x16: return reg[r] | 0xC0;
      case 0x18: return reg[r] | 1;
      case 0x19: return (uint8_t)(flags | 0x70 | (flags & reg[0x1A] & 15 ? 0x80 : 0));
      case 0x1A: return reg[r] | 0xF0;
      case 0x1E: { const uint8_t v = ss; ss = 0; return v; }
      case 0x1F: { const uint8_t v = sb; sb = 0; return v; }
    }
    return r >= 0x2F ? 0xFF : r >= 0x20 ? reg[r] | 0xF0 : reg[r];
  }
};

struct SimSid {
  const char* f;
  uint64_t cycles = 0;
  uint8_t reg[32] = { 0 };
  uint32_t phase = 0, noise = 0x7FFFF8;
  double env = 0; int state = 2;                 // 0 attack, 1 decay, 2 release
  explicit SimSid(const char* fault) : f(fault) {}
  bool is(const char* n) const { return !strcmp(f, n); }
  void advance(uint64_t n) {
    cycles += n;
    static const int attackMs[16] = { 2, 8, 16, 24, 38, 56, 68, 80, 100, 250, 500, 800, 1000, 3000, 5000, 8000 };
    uint32_t fr = reg[14] | reg[15] << 8;
    if (is("freq9")) fr &= ~0x200;
    if (is("oscdead")) fr = 0;
    if (reg[18] & 8) phase = 0;
    else {
      const uint64_t to = phase + (uint64_t)fr * n;
      for (uint64_t k = (to >> 19) - (phase >> 19); k && !is("nonoise"); k = k > 40 ? 40 : k - 1) noise = (noise << 1 | ((noise >> 22 ^ noise >> 17) & 1)) & 0x7FFFFF;
      phase = (uint32_t)(to & 0xFFFFFF);
    }
    const double c = (double)n;
    if (is("envdead")) return;
    if (state == 0) { env += 255 * c / (attackMs[reg[19] >> 4] * 985.0 * (is("slowattack") ? 2 : 1)); if (env >= 255) { env = 255; state = 1; } }
    else if (state == 1) { const double s = (reg[20] >> 4) * 17; env -= 255 * c / (6 * 985.0); if (env < s) env = s; }
    else { env -= 255 * c / (24 * 985.0); if (env < 0) env = 0; }
  }
  void write(uint8_t r, uint8_t d) {
    r &= 31;
    if (r == 18 && (d & 1) != (reg[18] & 1)) state = d & 1 ? 0 : 2;
    reg[r] = d;
  }
  uint8_t read(uint8_t r) {
    r &= 31;
    if (is("absent")) return 0;
    if (r == 0x19 || r == 0x1A) return 0xFF;
    if (r == 0x1C) return (uint8_t)env;
    if (r != 0x1B) return 0;
    const uint8_t saw = (uint8_t)(phase >> 16), tri = is("notri") ? saw : (uint8_t)((phase & 0x800000 ? ~phase : phase) >> 15);
    switch (reg[18] >> 4) {
      case 1: return tri;
      case 2: return saw;
      case 3: return saw & tri;
      case 4: return (phase >> 12) >= (uint32_t)((reg[16] | (is("pw") ? 0 : reg[17]) << 8) & 0xFFF) ? 0xFF : 0;
      case 8: return (uint8_t)((noise >> 15 & 0x80) | (noise >> 14 & 0x40) | (noise >> 11 & 0x20) | (noise >> 9 & 0x10) | (noise >> 8 & 8) | (noise >> 5 & 4) | (noise >> 3 & 2) | (noise >> 2 & 1));
    }
    return 0;
  }
};
