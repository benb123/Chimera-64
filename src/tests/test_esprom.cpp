// SPDX-License-Identifier: GPL-3.0-or-later
// The ESP-01 installer's protocol (esp/espRom.h) against a simulated ESP8266 boot ROM and its flash. On the host:
//   c++ -std=c++17 -O2 -o test_esprom src/tests/test_esprom.cpp && ./test_esprom      (or tools/run_host_tests.sh)
#include <stdio.h>
#include <stdlib.h>
#include <deque>
#include <string>
#include <vector>
#include "../esp/espRom.h"

struct Chip {                       // the module: what is put() goes in, what it answers comes out
  std::vector<uint8_t> flash = std::vector<uint8_t>(1 << 20, 0xFF), in;
  std::deque<uint8_t> out;
  bool present = true, install = false, synced = false, attached = false, escape = false, open = false;
  uint32_t addr = 0, w[8] = {}, chip = 0xFFF0C101u;
  uint32_t loseAfter = 0, damageBlock = 0, blocks = 0, restarts = 0, erased = 0;   // faults; counts
  uint32_t wrongSum = 0;

  void restart(bool i) {
    restarts++; install = i; synced = attached = open = false; in.clear(); out.clear();
    if (present) for (const char* s = "\xC0\x12rst cause:2, boot mode:(1,7)\xDB\xC0"; *s; s++) out.push_back((uint8_t)*s);   // the noise of its start
  }
  // Its own firmware: what ATI says, at its speed
  std::string says; uint32_t baud = 19200, line = 115200; std::string typed; uint32_t asked = 0;
  void speed(uint32_t b) { line = b; }
  void wait(uint32_t) {}
  void drain() { out.clear(); }
  int get(uint32_t) { if (out.empty()) return -1; const int c = out.front(); out.pop_front(); return c; }
  void put(uint8_t b) {
    if (!present) return;
    if (!install) {
      if (line != baud) { typed += '?'; return; }
      if (b != '\r') { typed += (char)b; return; }
      if (typed == "ATI") { asked++; for (char c : says) out.push_back((uint8_t)c); }
      typed.clear();
      return;
    }
    if (b == 0xC0) { if (open && in.size()) { command(); in.clear(); open = false; } else open = true; escape = false; return; }
    if (!open) return;
    if (escape) { in.push_back(b == 0xDC ? 0xC0 : 0xDB); escape = false; }
    else if (b == 0xDB) escape = true;
    else in.push_back(b);
  }
  uint32_t word(uint32_t at) const { return in[at] | in[at + 1] << 8 | in[at + 2] << 16 | (uint32_t)in[at + 3] << 24; }
  void reply(uint8_t op, uint32_t v, uint8_t status = 0) {
    const uint8_t p[10] = { 1, op, 2, 0, (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24), status, 0 };
    out.push_back(0xC0);
    for (uint8_t b : p) {
      if (b == 0xC0) { out.push_back(0xDB); out.push_back(0xDC); } else if (b == 0xDB) { out.push_back(0xDB); out.push_back(0xDD); } else out.push_back(b);
    }
    out.push_back(0xC0);
  }
  void command() {
    if (in.size() < 8 || in[0] != 0 || in.size() != 8u + (in[2] | in[3] << 8)) { wrongSum++; return; }
    const uint8_t op = in[1];
    if (op == 8) { if (in.size() == 44 && in[8] == 7 && in[43] == 0x55) { synced = true; for (int i = 0; i < 8; i++) reply(8, 0); } return; }
    if (!synced) return;
    if (op == 10) {
      const uint32_t a = word(8);
      reply(10, a == 0x40001000u ? chip : a >= 0x60000240u && a < 0x60000260u ? w[(a - 0x60000240u) / 4] : 0);
    } else if (op == 9) {
      const uint32_t a = word(8), v = word(12);
      if (a == 0x60000204u) addr = v;
      if (a == 0x60000200u && v >> 31) {
        if (!attached || addr >> 24 != 32) { reply(9, 0, 1); return; }
        memcpy(w, &flash[addr & 0xFFFFFFu], 32);
      }
      reply(9, 0);
    } else if (op == 2) {
      attached = true;
      const uint32_t erase = word(8);
      if (erase) {                                     // the ROM's fault: it erases the first block's sectors twice over
        const uint32_t sectors = erase / 4096, head = 16, all = sectors > head ? sectors + head : sectors * 2;
        erased = all * 4096;
        for (uint32_t i = 0; i < erased && i < flash.size(); i++) flash[i] = 0xFF;
      }
      reply(2, 0);
    } else if (op == 3) {
      const uint32_t n = word(8), seq = word(12);
      uint8_t sum = 0xEF;
      for (uint32_t i = 0; i < n; i++) sum ^= in[24 + i];
      if (sum != word(4) || n != 1024 || seq != blocks) { wrongSum++; reply(3, 0, 1); return; }
      blocks++;
      if (loseAfter && blocks > loseAfter) return;
      for (uint32_t i = 0; i < n; i++) flash[seq * 1024 + i] &= in[24 + i];
      if (damageBlock && seq == damageBlock) for (uint32_t i = 0; i < n; i++) flash[seq * 1024 + i] = 0;
      reply(3, 0);
    }
  }
};

static int checks, bad;
static void check(bool ok, const char* what) { checks++; if (!ok) { bad++; printf("FAIL %s\n", what); } }

int main() {
  const uint32_t size = 493888;
  EspImage* m = (EspImage*)malloc(sizeof(EspImage) + size);
  m->magic = EspImage::MAGIC; m->size = size; strcpy(m->version, "1.8");
  srand(1);
  for (uint32_t i = 0; i < size; i++) m->data[i] = (uint8_t)(rand() >> 7);       // (with C0 and DB in it)
  m->data[0] = 0xE9;
  check(m->ok(), "the image");
  typedef EspRom<Chip> Rom;
  auto quiet = [](uint32_t, uint32_t) {};
  {
    Chip c; Rom r(c);
    c.flash[0xFC000] = 0x42;                                                    // its settings: kept
    check(r.enter(), "found");
    check(r.compare(*m, 5) == Rom::OTHER, "an empty one is another");
    uint32_t last = 0, calls = 0;
    check(r.write(*m, [&](uint32_t d, uint32_t of) { calls++; last = d; check(d <= of, "progress"); }), "written");
    check(last == 483 && calls == 484, "every block reported");
    check(!memcmp(&c.flash[0], m->data, size), "the flash is the image");
    check(r.compare(*m, 32) == Rom::SAME, "and compares the same");
    check(c.erased >= size && c.erased <= 0xF0000u, "erased enough, not its settings");
    check(c.flash[0xFC000] == 0x42, "its settings are there");
    check(!c.wrongSum, "no bad packet");
    c.flash[2] ^= 1; c.flash[3] ^= 0x10;                                       // the flash's mode and size
    check(r.enter() && r.compare(*m, 5) == Rom::SAME, "the same with another flash size in its header");
  }
  { Chip c; c.present = false; Rom r(c); check(!r.enter(), "nothing there"); check(c.restarts == 2, "tried twice"); }
  { Chip c; c.chip = 0x00F01D83u; Rom r(c); check(!r.enter(), "an ESP32 is refused"); }
  { Chip c; c.loseAfter = 100; Rom r(c); check(r.enter() && !r.write(*m, quiet), "a wire comes off: reported"); }
  { Chip c; c.damageBlock = 233; Rom r(c); check(r.enter() && r.write(*m, quiet) && r.compare(*m, 32) == Rom::OTHER, "a bad block under a sample: seen"); }
  check(m->number() == 108, "1.8 is 108");
  {
    struct { const char* says; uint32_t baud; int want; } T[] = {
      { "ATI\r\nESP-HushWiFi 1.8\r\nWiFi: home\r\nOK\r\n", 19200, 108 }, { "\r\nESP-HushWiFi 1.7\r\nOK", 115200, 107 },
      { "\r\nESP-HushWiFi 1.10\r\n", 9600, 110 }, { "\r\nESP-HushWiFi 2.0\r\n", 1200, 200 }, { "ESP-HushWiFi 1.9", 19200, 109 },
      { "AT version:1.7.4.0\r\nOK\r\n", 115200, -1 }, { "", 19200, -1 }, { "ESP-HushWiFi. AT? for help\r\nOK", 19200, -1 },
      { "HushHushWiFi 1.9\r\n", 19200, 109 }, { "ESP-HushWiFi x.y\r\n", 19200, -1 } };
    for (auto& t : T) {
      Chip c; c.says = t.says; c.baud = t.baud; Rom r(c);
      check(r.installed() == t.want, t.says);
      check(c.line == 115200, "the line back at 115200");
    }
    check(108 < 110 && 107 < m->number(), "1.10 is newer than 1.8, 1.7 older");
    Chip c; c.present = false; Rom r(c); check(r.installed() == -1, "nobody to ask");
    Chip d; d.says = "ESP-HushWiFi 1.7\r\n"; Rom q(d);
    check(q.installed() == 107 && q.enter() && q.write(*m, quiet) && q.compare(*m, 32) == Rom::SAME, "asked, then installed");
  }
  printf("compared %d checks, %d wrong\n", checks, bad);
  return bad != 0;
}
