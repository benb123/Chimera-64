// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the SwiftLink's 6551 (midi/acia6551.h) with a simulated clock, alarms and other end.
//   tools/run_host_tests.sh, or: c++ -std=c++17 -O2 -o test_swiftlink src/tests/test_swiftlink.cpp && ./test_swiftlink
//
// Part 1: as programs use it. Part 2: the two cores, as in test_midi.cpp: at every barrier and line access of one side
// the other may do a whole operation of its own (random). No byte may be lost, doubled or out of order, and a program
// that only acts on NMI edges must never be left waiting.

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <deque>
#include <vector>
#ifndef ITERS
#define ITERS 1000000
#endif

static uint32_t simNow = 0xFFFF0000u;      // (soon wraps)
static std::vector<uint8_t> out;
static bool room = true;
static uint8_t lines;
static int edges;
static bool alarmSet[4];
static uint32_t alarmAt[4];
static void otherSide();

static void hwLines(uint8_t m) { if ((m & 2) && !(lines & 2)) edges++; lines = m; }
static void hwAlarm(int n, uint32_t at) { alarmSet[n] = true; alarmAt[n] = (int32_t)(at - simNow) < 3 ? simNow + 3 : at; }
#define MIDI_HW_TXFULL()       (0)
#define MIDI_HW_TX(b)          ((void)(b))
#define MIDI_HW_LINES(m)       (otherSide(), hwLines(m))
#define MIDI_HW_NOW()          (simNow)
#define MIDI_HW_ALARM(n, t)    hwAlarm((n), (t))
#define MIDI_HW_BARRIER()      otherSide()
#define MIDI_HW_SERIAL_ROOM()  (room)
#define MIDI_HW_SERIAL_SEND(b) out.push_back(b)
#define MIDI_FUNC              static
#include "../midi/midi_model.h"
#define SL_FUNC                static
#include "../midi/acia6551.h"

static MidiState S;
static int fails = 0;
static const char* what = "";
#define CHECK(c) do { if (!(c)) { fails++; if (fails < 30) printf("FAIL %s: line %d: %s\n", what, __LINE__, #c); } } while (0)

static void setup() {
  memset(&S, 0, sizeof S);
  S.page = 0xDE; S.ints = MIDI_INT_NMI; S.chips = MIDI_CHIP_6551; S.sl.up = 1;
  out.clear(); room = true; lines = 0; edges = 0;
  memset(alarmSet, 0, sizeof alarmSet);
  slReset(&S);
}
static uint8_t rd(uint16_t a) { return slRead(&S, a); }
static void wr(uint16_t a, uint8_t v) { slWrite(&S, a, v); }
static void step() {
  simNow++;
  for (int n = 0; n < 4; n++) if (alarmSet[n] && alarmAt[n] == simNow) { alarmSet[n] = false; slAlarm(&S, n); }
}
static void run(uint32_t us) { while (us--) step(); }

static void part1() {
  what = "registers";
  setup();
  CHECK(rd(0xDE02) == 0x02 && rd(0xDE03) == 0 && rd(0xDE01) == SL_TDRE && rd(0xDF01) == 0xFF && rd(0xDE04) == 0xFF);
  for (int v : { 0x1E, 0x15 }) { wr(0xDE03, (uint8_t)v); CHECK(rd(0xDE03) == v); }     // how TERM80 looks for it
  for (int v : { 0x03, 0x0B, 0x09 }) { wr(0xDE02, (uint8_t)v); CHECK(rd(0xDE02) == v); }
  wr(0xDE02, 0xE9); wr(0xDE01, 0);
  CHECK(rd(0xDE02) == 0xE2 && lines == 0);
  S.sl.up = 0;
  CHECK(rd(0xDE01) == (SL_TDRE | SL_NO_DCD | SL_NO_DSR));

  what = "out";
  setup();
  wr(0xDE03, 0x1E); wr(0xDE02, 0x09);      // 19200: 520us a byte
  wr(0xDE00, 'a');
  CHECK(rd(0xDE01) & SL_TDRE);
  wr(0xDE00, 'b');
  CHECK(!(rd(0xDE01) & SL_TDRE));
  run(519);
  CHECK(!(rd(0xDE01) & SL_TDRE));
  run(2);
  CHECK(rd(0xDE01) & SL_TDRE);
  wr(0xDE00, 'c');
  CHECK(!(rd(0xDE01) & SL_TDRE) && (out == std::vector<uint8_t>{ 'a', 'b', 'c' }));
  run(2000);
  room = false;                            // the other end doesn't read
  CHECK(!(rd(0xDE01) & SL_TDRE));
  room = true;
  CHECK((rd(0xDE01) & SL_TDRE) && edges == 0);

  what = "out, by interrupt";
  setup();
  wr(0xDE03, 0x1F);
  wr(0xDE02, 0x05);
  run(10);
  for (int i = 0; i < 20; i++) {
    CHECK(lines == MIDI_INT_NMI && edges == i + 1);
    CHECK((rd(0xDE01) & (SL_IRQ | SL_TDRE)) == (SL_IRQ | SL_TDRE) && lines == 0);
    wr(0xDE00, (uint8_t)i);
    run(300);
  }
  rd(0xDE01);
  run(1000);
  CHECK(lines == 0 && out.size() == 20);   // nothing written: no more of them

  what = "in, by interrupt";
  setup();
  wr(0xDE03, 0x1E); wr(0xDE02, 0x09);
  run(10);
  for (int i = 0; i < 10; i++) slReceived(&S, (uint8_t)(i + 1));
  for (int i = 0; i < 10; i++) {
    CHECK(edges == i + 1 && lines == MIDI_INT_NMI);
    CHECK((rd(0xDE01) & (SL_IRQ | SL_RDRF)) == (SL_IRQ | SL_RDRF) && lines == 0 && !(rd(0xDE01) & SL_IRQ));
    CHECK(rd(0xDE00) == i + 1 && !(rd(0xDE01) & SL_RDRF));
    run(515);
    if (i < 9) CHECK(edges == i + 1);      // at the line's speed, not faster
    run(5);
  }
  CHECK(edges == 10 && rd(0xDE00) == 10);

  what = "in, polled";
  setup();
  wr(0xDE03, 0x1E); wr(0xDE02, 0x0B);
  for (int i = 0; i < 200; i++) slReceived(&S, (uint8_t)i);
  int got = 0;
  for (int t = 0; t < 230; t++) {          // TERM80: every 512us
    if (rd(0xDE01) & SL_RDRF) CHECK(rd(0xDE00) == got++);
    run(512);
  }
  CHECK(got == 200 && edges == 0 && S.overruns == 0);

  what = "the program is late";
  setup();
  wr(0xDE03, 0x1F); wr(0xDE02, 0x09);
  for (int i = 0; i < 5; i++) slReceived(&S, (uint8_t)i);
  run(20000);
  for (int i = 0; i < 5; i++) {
    CHECK(lines == MIDI_INT_NMI);
    rd(0xDE01);
    CHECK(rd(0xDE00) == i);
    run(265);
  }
  CHECK(lines == 0);

  what = "RTS";
  setup();
  wr(0xDE03, 0x1E); wr(0xDE02, 0x09);
  slReceived(&S, 1);
  run(600);
  rd(0xDE01); CHECK(rd(0xDE00) == 1);
  wr(0xDE02, 0x01);                        // RTS off, DTR on
  slReceived(&S, 2);
  run(5000);
  CHECK(!(rd(0xDE01) & SL_RDRF) && lines == 0);
  wr(0xDE02, 0x09);
  run(600);
  CHECK(lines == MIDI_INT_NMI && (rd(0xDE01) & SL_RDRF) && rd(0xDE00) == 2);

  what = "interrupts off and on";          // around disk access
  setup();
  wr(0xDE03, 0x1E); wr(0xDE02, 0x0B);
  slReceived(&S, 7);
  run(1000);
  CHECK(lines == 0);
  wr(0xDE02, 0x09);
  run(10);
  CHECK(lines == MIDI_INT_NMI && (rd(0xDE01) & SL_IRQ) && rd(0xDE00) == 7);

  what = "DTR off";
  setup();
  wr(0xDE02, 0x09);
  slReceived(&S, 1); slReceived(&S, 2);
  wr(0xDE02, 0x02);
  slReceived(&S, 3);
  CHECK(lines == 0);
  wr(0xDE02, 0x09);
  run(2000);
  CHECK(!(rd(0xDE01) & SL_RDRF) && lines == 0);

  what = "idle for hours";                 // the clock wraps
  setup();
  wr(0xDE03, 0x1E); wr(0xDE02, 0x09);
  wr(0xDE00, 1); wr(0xDE00, 2);
  run(2000);
  CHECK(rd(0xDE01) & SL_TDRE);
  simNow += 0x90000000u;
  CHECK(rd(0xDE01) & SL_TDRE);
  wr(0xDE00, 3);
  CHECK(rd(0xDE01) & SL_TDRE);
}

// ---- part 2 ----
static bool mix = false, nested = false;
static int side = -1;
static uint32_t rng = 777;
static uint32_t rnd() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static std::deque<uint8_t> expected;
static uint8_t nextByte = 0;
static long taken = 0, served = 0;
static uint32_t lastTaken;

static void core1Op() {
  for (int n = 0; n < 4; n++) if (alarmSet[n] && (int32_t)(simNow - alarmAt[n]) >= 0) {
    alarmSet[n] = false;
    slAlarm(&S, n);
    return;
  }
  if (rnd() % 6 == 0 && expected.size() < 200) { expected.push_back(nextByte); slReceived(&S, nextByte++); }
}
static void handler() {                    // the NMI's
  const uint8_t st = rd(0xDE01);
  if (!(st & SL_RDRF)) return;
  const uint8_t b = rd(0xDE00);
  taken++;
  lastTaken = simNow;
  if (expected.empty() || expected.front() != b) { CHECK(!"byte lost, doubled or out of order"); expected.clear(); }
  else expected.pop_front();
}
static void core0Op() {
  if (edges) { edges = 0; served++; handler(); return; }
  switch (rnd() % 12) {
    case 0: case 1: case 2: (void)rd(0xDE01); break;        // the program looks at TDRE: it may take an interrupt away
    case 3: wr(0xDE00, (uint8_t)rnd()); out.clear(); break;
    case 4: wr(0xDE02, 0x01); wr(0xDE02, 0x09); break;      // RTS
    case 5: wr(0xDE02, 0x0B); wr(0xDE02, 0x09); break;      // its interrupts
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
static void part2() {
  what = "two cores";
  setup();
  wr(0xDE03, 0x1E); wr(0xDE02, 0x09);
  lastTaken = simNow;
  mix = true;
  for (long i = 0; i < ITERS && fails < 30; i++) {
    side = (int)(rnd() & 1);
    if (side) core1Op(); else core0Op();
    side = -1;
    simNow += rnd() % 40;
    if (expected.empty()) lastTaken = simNow;
    if (simNow - lastTaken > 20000u) { CHECK(!"bytes waiting, and no interrupt for them"); lastTaken = simNow; }
    if ((i & 15) == 0) CHECK(lines == (slIrq(&S) ? MIDI_INT_NMI : 0));
  }
  mix = false;
}

int main() {
  part1();
  part2();
  printf("compared the registers, both directions, %ld operations of two cores (%ld bytes by %ld NMIs): %d failure(s)\n",
         (long)ITERS, taken, served, fails);
  return fails ? 1 : 0;
}
