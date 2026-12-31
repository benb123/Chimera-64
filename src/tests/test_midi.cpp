// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the MIDI interfaces' model (midi/midi_model.h) with a simulated clock, UART and alarms.
//   tools/run_host_tests.sh, or: c++ -std=c++17 -O2 -o test_midi src/tests/test_midi.cpp && ./test_midi
//
// Part 1: each interface as a program uses it. Part 2: the two cores: at every barrier, clock and line access of one
// side the other may do a whole operation of its own (random); no byte may be lost, doubled or left waiting, and the
// interrupt lines must end up right.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <vector>

#ifndef ITERS
#define ITERS 1000000
#endif

static uint32_t simNow = 0xFFFF0000u;      // (soon wraps)
static bool txHold = false, txShift = false;
static uint8_t txHoldByte, txShiftByte;
static uint32_t txDoneAt;
static std::vector<uint8_t> midiOut;
static uint8_t lines;
static int irqEdges, nmiEdges;
static bool alarmSet[4];
static uint32_t alarmAt[4];
static void otherSide();                   // part 2

static void hwLines(uint8_t m) {
  if ((m & 1) && !(lines & 1)) irqEdges++;
  if ((m & 2) && !(lines & 2)) nmiEdges++;
  lines = m;
}
static void hwTx(uint8_t b) {
  if (!txShift) { txShift = true; txShiftByte = b; txDoneAt = simNow + 320; } else { txHold = true; txHoldByte = b; }
}
static void hwAlarm(int n, uint32_t at) {
  alarmSet[n] = true;
  alarmAt[n] = (int32_t)(at - simNow) < 3 ? simNow + 3 : at;
}
#define MIDI_HW_TXFULL()    (txHold)
#define MIDI_HW_TX(b)       hwTx(b)
#define MIDI_HW_LINES(m)    (otherSide(), hwLines(m))
#define MIDI_HW_NOW()       (simNow)
#define MIDI_HW_ALARM(n, t) hwAlarm((n), (t))
#define MIDI_HW_BARRIER()   otherSide()
#define MIDI_FUNC           static
#include "../midi/midi_model.h"

static MidiState S;
static int fails = 0;
static const char* what = "";
#define CHECK(c) do { if (!(c)) { fails++; if (fails < 30) printf("FAIL %s: line %d: %s\n", what, __LINE__, #c); } } while (0)

static void setup(uint8_t page, uint8_t rc, uint8_t rs, uint8_t rt, uint8_t rr, uint8_t ints, uint8_t chips) {
  memset(&S, 0, sizeof S);
  S.page = page; S.rCtrl = rc; S.rStat = rs; S.rTx = rt; S.rRx = rr; S.ints = ints; S.chips = chips;
  txHold = txShift = false;
  midiOut.clear();
  memset(alarmSet, 0, sizeof alarmSet);
  lines = 0;
  irqEdges = nmiEdges = 0;
  midiModelReset(&S);
}
static uint8_t rd(uint16_t a) { return midiIORead(&S, a); }
static void wr(uint16_t a, uint8_t v) { midiIOWrite(&S, a, v); }

static void step() {                       // 1us
  simNow++;
  if (txShift && simNow == txDoneAt) {
    midiOut.push_back(txShiftByte);
    txShift = false;
    if (txHold) { txHold = false; hwTx(txHoldByte); midiSent(&S); }
  }
  for (int n = 0; n < 4; n++) if (alarmSet[n] && alarmAt[n] == simNow) { alarmSet[n] = false; midiAlarm(&S, n); }
}
static void run(uint32_t us) { while (us--) step(); }

// ---- part 1 ----
struct If { const char* name; uint8_t page, c, s, t, r, ints, chips, on; };
static const If IFS[] = {                  // as midi.cpp's table; ON: the control value its programs use
  { "sequential", 0xDE, 0, 2, 1, 3, MIDI_INT_IRQ, 0, 0x95 },
  { "passport", 0xDE, 8, 8, 9, 9, MIDI_INT_IRQ, MIDI_CHIP_6840, 0x95 },
  { "datel", 0xDE, 4, 6, 5, 7, MIDI_INT_IRQ, 0, 0x96 },
  { "namesoft", 0xDE, 0, 2, 1, 3, MIDI_INT_NMI, 0, 0x95 },
  { "maplin", 0xDF, 0, 0, 1, 1, MIDI_INT_IRQ, 0, 0x96 },
  { "moog", 0xDE, 0, 0, 1, 1, MIDI_INT_IRQ, MIDI_CHIP_MOOG, 0x95 },
  { "kerberos", 0xDE, 0, 2, 1, 3, MIDI_INT_IRQ, MIDI_CHIP_KERBEROS, 0x95 },
};

static void testAcia(const If& f) {
  what = f.name;
  const uint16_t b = (uint16_t)(f.page << 8), C = b + f.c, ST = b + f.s, T = b + f.t, R = b + f.r;
  setup(f.page, f.c, f.s, f.t, f.r, f.ints, f.chips);
  CHECK(rd(ST) == 0);                      // in reset
  midiReceived(&S, 0x11);                  // nobody listens
  wr(T, 0x22);
  wr(C, 0x03);
  wr(C, f.on);
  CHECK(lines == 0 && rd(ST) == ACIA_TDRE && midiOut.empty() && !txShift);
  CHECK(rd((uint16_t)((f.page ^ 1) << 8 | f.s)) == 0xFF && rd(b + 0x80) == 0xFF);

  // Out: one byte in the shifter, one waiting, then full.
  wr(T, 0x90);
  CHECK(rd(ST) & ACIA_TDRE);
  wr(T, 0x3C);
  CHECK(!(rd(ST) & ACIA_TDRE));
  run(321);
  CHECK(rd(ST) & ACIA_TDRE);
  wr(T, 0x7F);
  run(1000);
  CHECK((midiOut == std::vector<uint8_t>{ 0x90, 0x3C, 0x7F }));
  CHECK(lines == 0);

  // In: the interrupt, its status, the read that ends it.
  midiReceived(&S, 0x91);
  CHECK(lines == f.ints);
  CHECK(rd(ST) == (ACIA_IRQ | ACIA_TDRE | ACIA_RDRF) && rd(ST) == (ACIA_IRQ | ACIA_TDRE | ACIA_RDRF));
  CHECK(rd(R) == 0x91);
  CHECK(lines == 0 && rd(ST) == ACIA_TDRE);
  CHECK(rd(R) == 0x91);                    // (the register keeps its value)

  // Three waiting: one edge each, the next only after the gap.
  run(400);
  irqEdges = nmiEdges = 0;
  for (int i = 0; i < 3; i++) { midiReceived(&S, (uint8_t)(0x40 + i)); run(320); }
  for (int i = 0; i < 3; i++) {
    CHECK(lines == f.ints && rd(R) == 0x40 + i && lines == 0);
    run(MIDI_RX_GAP_US - 2);
    CHECK(lines == 0);
    run(4);
  }
  CHECK((f.ints == MIDI_INT_NMI ? nmiEdges : irqEdges) == 3 && irqEdges + nmiEdges == 3 && lines == 0);

  // Polled: no interrupt enabled, the status shows it.
  wr(C, f.on & 0x7F);
  run(400);
  midiReceived(&S, 0x55);
  CHECK(lines == 0 && rd(ST) == (ACIA_TDRE | ACIA_RDRF));
  wr(C, f.on);                             // enabled with a byte waiting: at once
  CHECK(lines == f.ints);
  CHECK(rd(R) == 0x55 && lines == 0);

  // The transmit interrupt.
  wr(C, (f.on & 0x1F) | ACIA_TX_IRQ);
  CHECK(lines == f.ints && (rd(ST) & ACIA_IRQ));
  wr(T, 1); wr(T, 2);
  CHECK(lines == 0);
  run(321);
  CHECK(lines == f.ints);
  wr(C, f.on & 0x1F);
  CHECK(lines == 0);

  // A master reset drops what waited; so does the C64's reset.
  run(1000);
  wr(C, f.on);
  for (int i = 0; i < 5; i++) midiReceived(&S, (uint8_t)i);
  wr(C, 0x03);
  CHECK(lines == 0 && rd(ST) == 0);
  wr(C, f.on);
  run(1000);
  CHECK(rd(ST) == ACIA_TDRE && lines == 0);
  midiReceived(&S, 0x77);
  CHECK(rd(R) == 0x77);
  run(400);
  midiReceived(&S, 0x78);
  midiModelReset(&S);
  CHECK(lines == 0 && rd(ST) == 0);

  // Too many: the overrun bit, and the ones that fitted in order.
  wr(C, f.on);
  run(400);
  for (int i = 0; i < 300; i++) midiReceived(&S, (uint8_t)i);
  CHECK((rd(ST) & ACIA_OVRN) && S.overruns == 300 - 256);
  for (int i = 0; i < 256; i++) { CHECK(rd(R) == (uint8_t)i); run(140); }
  CHECK(!(rd(ST) & (ACIA_OVRN | ACIA_RDRF)));
}

static double periodSum(uint8_t cr3, int timer, uint16_t latch, int count) {   // measured us for COUNT time outs
  const uint16_t lat = (uint16_t)(0xDE02 + timer * 2);
  setup(0xDE, 8, 8, 9, 9, MIDI_INT_IRQ, MIDI_CHIP_6840);
  wr(0xDE01, 1);                           // timer 2's bit 0: $DE00 is timer 1's control
  wr(0xDE00, 1);                           // hold
  wr(lat, latch >> 8); wr(lat + 1, latch & 0xFF);
  if (timer == 2) { wr(0xDE01, 0); wr(0xDE00, cr3); wr(0xDE01, 1); wr(0xDE00, 0); }
  else if (timer == 1) { wr(0xDE01, cr3 | 1); wr(0xDE00, 0); }
  else wr(0xDE00, cr3 & 0xFE);
  const uint32_t t0 = simNow;
  uint32_t last = 0;
  for (int i = 0; i < count; i++) {
    uint32_t guard = 0;
    while (!lines && guard++ < 2000000) step();
    last = simNow;
    CHECK(lines == MIDI_INT_IRQ);
    run(20 + i % 50);                      // the handler is a bit late, never the same
    CHECK((rd(0xDE01) & (0x80 | 1 << timer)) == (0x80 | 1 << timer));   // (the other two run as well)
    (void)rd(lat);                         // status, then the counter: acknowledged
    CHECK(lines == 0 && !(rd(0xDE01) & (0x80 | 1 << timer)));
  }
  return last - t0;
}

static void testPtm() {
  what = "6840";
  const double us = 1e6 / 985248;
  struct { uint8_t cr; int timer; uint16_t latch; double cycles; int n; } t[] = {
    { 0x42, 0, 9999, 10000, 400 }, { 0x42, 1, 20000, 20001, 200 }, { 0x42, 2, 999, 1000, 2000 },
    { 0x43, 2, 999, 8000, 300 }, { 0x46, 0, 0x0963, 10 * 100, 1000 }, { 0x62, 1, 5000, 5001, 300 },
    { 0x52, 0, 7777, 7778, 300 },
  };
  for (auto& c : t) {
    const double got = periodSum(c.cr, c.timer, c.latch, c.n), want = c.cycles * us * c.n;
    if (got < want - 1 || got > want + 4) { fails++; printf("FAIL 6840 cr %02X timer %d: %.1f us, want %.1f\n", c.cr, c.timer + 1, got, want); }
  }

  // The counter counts down from its latch, and the low byte is latched with the high one.
  setup(0xDE, 8, 8, 9, 9, MIDI_INT_IRQ, MIDI_CHIP_6840);
  wr(0xDE02, 0x40); wr(0xDE03, 0x00);
  auto counter = [] { const int h = rd(0xDE02); run(50); return h << 8 | rd(0xDE03); };
  CHECK(counter() == 0x4000);              // held
  wr(0xDE01, 1); wr(0xDE00, 0x02);
  run(1000);
  int c = counter();
  CHECK(c <= 0x4000 - 984 && c >= 0x4000 - 987);
  CHECK(lines == 0);

  // Nobody looks for 5 seconds: still in step afterwards, and flagged without an interrupt.
  const uint32_t t0 = simNow - 1050;
  run(5000000);
  CHECK((rd(0xDE01) & 0x81) == 0x01 && lines == 0);
  c = rd(0xDE02) << 8; c |= rd(0xDE03);
  const double phase = (simNow - t0) / us;
  const int left = 0x4000 - (int)(phase - (double)(long)(phase / 0x4001) * 0x4001);
  CHECK(abs(c - left) <= 4);
  // The shortest period, unserved: no storm of alarms.
  wr(0xDE02, 0); wr(0xDE03, 0);
  run(50);
  CHECK(!alarmSet[1]);
  // The internal reset clears it all; the ACIA beside it isn't touched.
  wr(0xDE08, 0x95);
  midiReceived(&S, 9);
  wr(0xDE01, 1); wr(0xDE00, 0x41);
  CHECK(rd(0xDE01) == 0 && lines == MIDI_INT_IRQ && rd(0xDE09) == 9 && lines == 0);
}

static void testOthers() {
  what = "moog X-Z";
  setup(0xDE, 0, 0, 1, 1, MIDI_INT_IRQ, MIDI_CHIP_MOOG);
  for (uint16_t a = 0xDE02; a < 0xDE08; a += 2) {
    CHECK(rd(a) == 0);
    wr(a, 0x15);
    CHECK(rd(a) == ACIA_TDRE && lines == 0);
    wr(a + 1, 0x99);
    wr(a, 0x35);
    CHECK(rd(a) == (ACIA_TDRE | ACIA_IRQ) && lines == MIDI_INT_IRQ);
    wr(a, 0x03);
    CHECK(rd(a) == 0 && lines == 0);
  }
  run(1000);
  CHECK(midiOut.empty());

  what = "kerberos set up";
  setup(0xDE, 0, 2, 1, 3, MIDI_INT_IRQ, MIDI_CHIP_KERBEROS);
  wr(0xDE3A, 0);                           // off
  CHECK(rd(0xDE02) == 0xFF);
  wr(0xDE39, 0x46); wr(0xDE3A, 0x22);      // Datel's addresses, NMI
  wr(0xDE04, 0x03); wr(0xDE04, 0x95);
  CHECK(rd(0xDE06) == ACIA_TDRE && rd(0xDE02) == 0xFF);
  midiReceived(&S, 5);
  CHECK(lines == MIDI_INT_NMI);
  wr(0xDE3A, 0x21);
  CHECK(lines == MIDI_INT_IRQ && rd(0xDE07) == 5 && lines == 0);
  wr(0xDE39, 0xEE);                        // any address
  CHECK(rd(0xDE0E) == ACIA_TDRE);
  wr(0xDE0B, 0x42);
  run(400);
  CHECK((midiOut == std::vector<uint8_t>{ 0x42 }));
}

// ---- part 2 ----
static bool mix = false;
static int side = -1;                      // 0: core 0 is in the model, 1: core 1, -1: none
static uint32_t rng = 12345;
static uint32_t rnd() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static std::deque<uint8_t> expected;
static uint8_t nextByte = 0;
static long taken = 0;
static bool nested = false;

static void core1Op() {
  bool due = false;
  for (int n = 0; n < 4; n++) if (alarmSet[n] && (int32_t)(simNow - alarmAt[n]) >= 0) {
    alarmSet[n] = false;
    due = true;
    midiAlarm(&S, n);
    break;
  }
  if (!due && rnd() % 3 == 0 && expected.size() < 200) { expected.push_back(nextByte); midiReceived(&S, nextByte++); }
}
static void core0Op() {
  switch (rnd() % 8) {
    case 0: (void)rd(0xDE08); break;
    case 1: (void)rd(0xDE01); break;
    case 2: (void)rd(0xDE02 + (rnd() % 3) * 2); break;
    case 3: wr(0xDE02, 0); wr((uint16_t)(0xDE03 + (rnd() % 3) * 2), (uint8_t)rnd()); break;
    default:
      if (S.rdrFull) {
        const uint8_t b = rd(0xDE09);
        taken++;
        if (expected.empty() || expected.front() != b) { CHECK(!"byte lost, doubled or out of order"); expected.clear(); }
        else expected.pop_front();
      }
  }
}
static void otherSide() {
  if (!mix || nested || side < 0 || rnd() % 4) return;
  nested = true;
  const int was = side;
  side = 1 - was;
  if (was == 0) core1Op(); else core0Op();
  side = was;
  nested = false;
}

static void testCores() {
  what = "two cores";
  setup(0xDE, 8, 8, 9, 9, MIDI_INT_IRQ, MIDI_CHIP_6840);
  wr(0xDE08, 0x95);
  for (int i = 0; i < 3; i++) { wr(0xDE02, 1); wr((uint16_t)(0xDE03 + i * 2), 0); }
  wr(0xDE01, 0x40); wr(0xDE00, 0x40); wr(0xDE01, 0x41); wr(0xDE00, 0x40);
  mix = true;
  for (long i = 0; i < ITERS; i++) {
    side = (int)(rnd() & 1);
    if (side) core1Op(); else core0Op();
    side = -1;
    simNow += rnd() % 40;
    if ((i & 15) == 0) {                   // at rest: the lines, and nothing waits without an alarm for it
      CHECK(lines == midiWantedLines(&S));
      CHECK(S.head == S.tail || S.rdrFull || alarmSet[0]);
      for (int n = 0; n < 3; n++) CHECK(!S.ptm[n].running || ptmFlag(&S.ptm[n]) || alarmSet[1 + n]);
    }
    if (fails > 30) break;
  }
  mix = false;
}

int main() {
  for (const If& f : IFS) testAcia(f);
  testPtm();
  testOthers();
  testCores();
  printf("compared %d interfaces, the 6840, %ld operations of two cores (%ld bytes taken): %d failure(s)\n",
         (int)(sizeof IFS / sizeof IFS[0]), (long)ITERS, taken, fails);
  return fails ? 1 : 0;
}
