// SPDX-License-Identifier: GPL-3.0-or-later
// The C64 diagnostic: tests a C64 that may not work at all. In place of the emulator, from the first moment of the
// boot (boot.cpp, __wrap_stdio_init_all()): before anything that waits for the C64.
//
//   Core 0  the tests: every wait for the C64 has a time limit.
//   Core 1  the USB (and UART) session: it answers whatever core 0 or the C64 is doing.
//
// The screen is the board's: the VIC-II's characters and font come from vicFeed.cpp's 4KB table (its $3000-$3FFF,
// ROMH in Ultimax mode), so it needs a clock, the VIC-II and the PLA's ROMH, but none of the C64's RAM. Only the
// colours come from the C64 (the colour RAM).
//
// Runs from flash (ld/section_copy_to_ram_rodata.incl), built with -mlong-calls. No variables of its own in .data or
// .bss (the frozen SRAM layout): all in ram[], which only the emulator uses.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <initializer_list>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/irq.h"
#include "hardware/structs/powman.h"
#include "hardware/structs/timer.h"
#include "hardware/structs/io_bank0.h"
#include "hardware/sync.h"
#include "tusb.h"
#include "interface/busAccess.h"
#include "resources.h"
#include "romConfig.h"
#include "remote.h"
#include "vicFeed.h"
#include "diag.h"
#include "diag6510.h"
#include "diagRam.h"
#include "diagCia.h"
#include "diagVicSid.h"
#include "diagPage.h"
#include "diagRoms.h"
#include "font5x8.h"
#pragma GCC optimize("no-tree-vectorize")

extern uint8_t romKernal[], romBASIC[];
extern int bmPioOffsetSM0;

// ---- state ----
enum Status : uint8_t { NOT_RUN, RUNNING, PASS, FAIL, NOT_TESTED };
enum { T_CLOCK, T_BUS, T_ROMS, T_RAM, T_COLOUR, T_HIDDEN, T_RETENTION, T_CIA1, T_CIA2, T_VIC,
       T_SID, T_KEYS, T_JOYS, TESTS };   // (a request for one: '1' + it)
static const char* const NAMES[TESTS] = { "RESET AND CLOCK", "BUS TAKE-OVER", "KERNAL AND BASIC", "MAIN RAM",
                                          "COLOUR RAM", "CHAR ROM, HIDDEN RAM", "RAM RETENTION",
                                          "CIA 1", "CIA 2", "VIC-II", "SID", "KEYBOARD", "JOYSTICKS" };
static const char* const STATUS[] = { "-", "TESTING", "PASS", "FAIL", "NOT TESTED" };

static const char LEFT_ARROW = 1, POUND = 2;          // the font's own two

struct TestResult {
  volatile Status status;
  uint32_t passes, fails;      // since the session began (the loop)
  char detail[80];             // the screen's (the first 38 characters) and the report's line
  char more[1200];             // the report's further lines
};
struct PendingRead { uint16_t addr; uint8_t want; bool check; };
struct DiagState {
  TestResult t[TESTS];
  char status[80];
  // core 1 asks, core 0 does: req is a command letter or '0' + a test's number (0: none)
  volatile char req;
  volatile bool stop, busy, looping;
  volatile uint32_t arg1, arg2;
  char line[64];
  uint32_t lineLen;
  bool connected;
  uint32_t rebootAskedUs;
  uint32_t buttonUs;           // the freeze button went down (0: it is up)
  bool buttonSeen;             // it has been up since the start
  // the bus (core 0)
  bool busReady, busDead;      // dead: an access never finished
  uint32_t pendHead, pendTail;
  PendingRead pend[16];
  uint8_t lastGot;
  RamFault* fault;
  uint32_t clockHz;
  uint8_t* table;              // the VIC's 4KB (null: no screen)
  bool screenOn;
  uint8_t ink, paper;
  uint8_t map;                 // the 6510's $01, set by our program (0: it is in reset, the power on map)
  Diag6510 cpu;
  // the keyboard and joysticks (keysLive())
  bool portsWork, live;        // CIA 1 can read them; watching them
  uint16_t keysDone, joysDone; // KEYS[], JOYS[]: a bit each, seen
  uint64_t keysDown;           // the matrix as last seen, PA * 8 + PB
  uint8_t joyDown[2];
  uint64_t fullDone;           // the full keyboard test: PA * 8 + PB, every key seen
  bool fullRestore, fullView;  // RESTORE seen; its page is showing
  uint8_t stops;               // RUN/STOPs in a row there: the third leaves it
  uint32_t watchUs;            // keys or joysticks in use: the page is at their tests (0: it isn't)
  uint32_t keyUs, hintUs;      // when a key was last down; when the bottom line goes back to the hint (0: it has)
  // the page and the borders' colours (barsIrq())
  DiagPage page;
  volatile bool barsOn;
  uint8_t barMisses;
  int barLine;                         // the first badline's line in this frame
  volatile uint32_t barSync, barNext;  // us: when its BA fell; when the next event is
  uint32_t barFrames, barLost; // (for checking: frames in step, syncs missed)
  uint8_t romAgain[8192];
};
static const uint32_t STACK_SIZE = 16 * 1024;
#define S (*(DiagState*)(ram + STACK_SIZE))
// The rest of ram[]: the character ROM as read, the code that answers the 6510
#define CHAR_ROM (ram + 48 * 1024)
#define CODE_6510 (ram + 56 * 1024)
static_assert(sizeof(DiagState) < 32 * 1024, "ram[] holds core 1's stack, this, CHAR_ROM and CODE_6510");

// ---- text ----
static void format(char* to, size_t size, const char* f, ...) __attribute__((format(printf, 3, 4)));
static void format(char* to, size_t size, const char* f, ...) {
  va_list a;
  va_start(a, f);
  vsnprintf(to, size, f, a);
  va_end(a);
}
static void addMore(TestResult& t, const char* f, ...) __attribute__((format(printf, 2, 3)));
static void addMore(TestResult& t, const char* f, ...) {
  const size_t n = strlen(t.more);
  va_list a;
  va_start(a, f);
  vsnprintf(t.more + n, sizeof t.more - n, f, a);
  va_end(a);
}

// ---- the screen: characters at table + 0 ($3000), font at table + $800 ($3800) ----
// A document of two screens (diagPage.h) that scrolls by itself, over two lines that stay: the status, the buttons. A
// third screen after them is the full keyboard test's. barsIrq() scrolls and shows it; without it (barsStop()) it is
// at a whole row and what is written shows at once.
static const int PAGE2 = 22, PAGE_KEYS = 44;         // their first rows
static void put(int x, int y, const char* s, int width = 0, bool reverse = false) {
  uint8_t* const to = S.page.doc + y * 40;
  for (int n = 0; x + n < 40 && (*s || n < width); n++) {
    char c = *s ? *s++ : ' ';
    if (c > 126 || (c < 32 && c != LEFT_ARROW && c != POUND)) c = ' ';
    to[x + n] = (uint8_t)DiagPage::text(c, reverse);
  }
  if (S.table && !S.barsOn) S.page.show(S.table);
}
static void fixedLine(int i, const char* s, bool reverse = false) {
  uint8_t l[40];
  for (int n = 0; n < 40; n++) l[n] = (uint8_t)DiagPage::text(*s ? *s++ : ' ', reverse);
  memcpy(S.page.fixed[i], l, 40);
  if (S.table && !S.barsOn) S.page.show(S.table);
}
static const char* const BUTTONS = "FREEZE BUTTON: TAP=TEST AGAIN HOLD=BASIC";

static uint8_t barColour(int i) {                    // beside a test: green passed, orange not tested, red failed
  switch (S.t[i].status) {
    case PASS: return 5;
    case FAIL: return 2;
    case NOT_TESTED: return 8;
    default: return DiagPage::PAPER;
  }
}
// Each test's first row, of three: its name, the result, what was done (or more about what is wrong).
static const uint8_t ROW[TESTS] = { 3, 6, 9, 12, 15, 18, 23, 26, 29, 32, 35, 38, 41 };
static const char* const DONE[TESTS] = {
  "RESET LET GO, PHI2 COUNTED", "THE BOARD HAS THE ADDRESS AND DATA BUS", "EVERY BYTE, AGAINST THE KNOWN VERSIONS",
  "EVERY BIT, EVERY ADDRESS LINE", "EVERY BIT, EVERY ADDRESS LINE", "THE 6510 SWITCHES THE MEMORY MAP",
  "KEPT BY THE VIC-II'S REFRESH", "TIME OF DAY, SHIFT REGISTER", "TIME OF DAY, SHIFT REGISTER",
  "REGISTERS, RASTER, BANKS, CHAR ROM", "WAVES AND ENVELOPE OF VOICE 3", "", "" };
static void drawTest(int i) {
  const TestResult& t = S.t[i];
  const int y = ROW[i];
  char l[80];
  format(l, sizeof l, "%d %s", i + 1, NAMES[i]);
  put(0, y, l, 27);
  put(27, y, STATUS[t.status], 13, t.status == FAIL);
  put(0, y + 1, "", 2);
  put(2, y + 1, t.detail, 38);
  if (i != T_KEYS && i != T_JOYS) {
    // More about a fault: the next line of the report that says something new
    const char* m = t.status == PASS ? DONE[i] : t.status == FAIL ? t.more : "";
    if (t.status == FAIL) {
      while (*m == ' ') m++;
      int same = 0;                                  // (not strncmp: it would go into the SRAM)
      while (t.detail[same] && m[same] == t.detail[same]) same++;
      if (!t.detail[same]) { m = strchr(m, '\n'); m = m ? m + 1 : ""; while (*m == ' ') m++; }
    }
    int n = 0;
    while (m[n] && m[n] != '\n' && n < 38) { l[n] = m[n]; n++; }
    if (m[n] && m[n] != '\n') {                       // too long: up to a whole word
      while (n && l[n - 1] != ' ') n--;
      while (n && (l[n - 1] == ' ' || l[n - 1] == ':' || l[n - 1] == ',')) n--;
    }
    l[n] = 0;
    put(0, y + 2, "", 2);
    put(2, y + 2, l, 38);
  }
  for (int k = 0; k < 3; k++) S.page.colours[y + k] = barColour(i);
}
static void drawOutcome(const char* s) {             // on both screens
  put(0, 1, s, 40);
  put(0, PAGE2, s, 40);
}

static void say(const char* f, ...) __attribute__((format(printf, 1, 2)));
static void say(const char* f, ...) {      // the status line
  va_list a;
  va_start(a, f);
  vsnprintf(S.status, sizeof S.status, f, a);
  va_end(a);
  fixedLine(0, S.status);
}

static void drawAll() {
  put(0, 0, " CHIMERA-64 DIAGNOSTIC", 40, true);
  for (int i = 0; i < TESTS; i++) drawTest(i);
  fixedLine(0, S.status);
  fixedLine(1, BUTTONS);
}

static void setResult(int i, Status s) {
  TestResult& t = S.t[i];
  t.status = s;
  if (s == PASS) t.passes++;
  if (s == FAIL) t.fails++;
  drawTest(i);
  if (s == RUNNING) { LOG("%d %s...\n", i + 1, NAMES[i]); return; }
  LOG("%d %-21s %-10s %s\n", i + 1, NAMES[i], STATUS[s], t.detail);
  for (const char* p = t.more; *p; ) {              // (LOG cuts at 255 characters: a line at a time)
    const char* e = strchr(p, '\n');
    const int n = e ? (int)(e - p) + 1 : (int)strlen(p);
    LOG("%.*s", n, p);
    p += n;
  }
}
static void begin(int i) {
  S.page.follow = ROW[i] < PAGE2 ? 0 : PAGE2 * 8;
  S.t[i].detail[0] = S.t[i].more[0] = 0;
  setResult(i, RUNNING);
}

// The whole report (core 1).
static void printReport() {
  printf("\nCHIMERA-64 DIAGNOSTIC\n");
  for (int i = 0; i < TESTS; i++) {
    const TestResult& t = S.t[i];
    printf("%d %-21s %-10s %s\n%s", i + 1, NAMES[i], STATUS[t.status], t.detail, t.more);
    if (t.passes + t.fails > 1) printf("    %lu passed, %lu failed\n", (unsigned long)t.passes, (unsigned long)t.fails);
  }
  printf("%s\n", S.status);
}
static void printHelp() {
  printf("a: all tests   1-13: one test   l: loop   s: stop   p: the report   q: reboot normally\n"
         "r addr [count]: read   w addr value: write   t addr: read it over and over (s: stop)   (hex)\n> ");
}

// ---- the bus ----
// As readByte() and writeByte() (interface/busAccess.h), but nothing waits for ever: after BUS_TIMEOUT_US without an
// answer busDead is set, and every access after it returns straight away. (The longest honest wait is a badline.)
static const int32_t BUS_TIMEOUT_US = 20000;
// For start times where 0 means none: | 1 may be 1us from now, so the time since is signed (unsigned, -1 was a time
// out straight away).
static uint32_t startUs() { return time_us_32() | 1; }
static int32_t sinceUs(uint32_t t0) { return (int32_t)(time_us_32() - t0); }

static void busCollect() {
  const uint8_t got = (uint8_t)(pio_sm_get(emulatorPIO, sm) >> BUS_SAMPLE_DATA_SHIFT);
  const PendingRead p = S.pend[S.pendTail++ & 15];
  S.lastGot = got;
  if (p.check && S.fault) S.fault->check(p.addr, p.want, got);
}
// (Each look at a FIFO and what follows from it with interrupts off: barsIrq() uses both FIFOs too.)
static bool busTryCollect() {
  const uint32_t irqs = save_and_disable_interrupts();
  const bool any = !pio_sm_is_rx_fifo_empty(emulatorPIO, sm);
  if (any) busCollect();
  restore_interrupts(irqs);
  return any;
}
static bool busTryPut(uint32_t op) {
  const uint32_t irqs = save_and_disable_interrupts();
  const bool room = !pio_sm_is_tx_fifo_full(emulatorPIO, sm);
  if (room) pio_sm_put(emulatorPIO, sm, op);
  restore_interrupts(irqs);
  return room;
}
static void busOp(uint32_t op) {
  if (S.busDead) return;
  uint32_t t0 = 0;
  while (!busTryPut(op)) {
    if (busTryCollect()) continue;      // (a full RX FIFO holds the PIO up)
    if (!t0) t0 = startUs();
    else if (sinceUs(t0) > BUS_TIMEOUT_US) { S.busDead = true; return; }
  }
}
static void busFlush() {
  uint32_t t0 = time_us_32();
  while (S.pendTail != S.pendHead && !S.busDead) {
    if (busTryCollect()) t0 = time_us_32();
    else if (sinceUs(t0) > BUS_TIMEOUT_US) S.busDead = true;
  }
}
static void busReadOp(uint16_t a, bool io, uint8_t want, bool check) {
  // No more than the RX FIFO holds: full, the PIO's IN waits for room and only then samples the pins, long after the
  // cycle (reads of $FF while barsIrq() waited for BA).
  while (S.pendHead - S.pendTail >= 4 && !S.busDead) {
    if (!busTryCollect()) busFlush();
  }
  if (S.busDead) return;
  S.pend[S.pendHead++ & 15] = { a, want, check };
  busOp(MK_ADDRESS(a, io));
}
static uint8_t busRead(uint16_t a, bool io) {
  busFlush();
  busReadOp(a, io, 0, false);
  busFlush();
  return S.busDead ? 0xFF : S.lastGot;
}
static void busWrite(uint16_t a, uint8_t d, bool io) { busOp(MK_ADDRESS(a, io) | MK_DATA_WRITE(d)); }

static bool wantStop() { return S.stop || S.busDead || remoteReboot != REMOTE_REBOOT_NONE; }

struct DiagBus {               // diagRam.h's
  bool io;
  void w(uint16_t a, uint8_t d) { busWrite(a, d, io); }
  void r(uint16_t a, uint8_t want) { busReadOp(a, io, want, true); }
  void flush() { busFlush(); }
  uint8_t rd(uint16_t a) { return busRead(a, io); }
  bool stop() { return wantStop(); }
};

// ---- the display ----
static void vicColours() {
  busWrite(0xD020, S.paper, true);
  busWrite(0xD021, S.paper, true);
  for (uint16_t i = 0; i < 1000; i++) busWrite((uint16_t)(0xD800 + i), S.ink, true);
  busRead(0xD020, true);       // (all written)
}

// Ink and paper the colour RAM can show: with a bit stuck, what comes back for the ink must still not be the paper.
static void chooseColours() {
  static const uint8_t inks[] = { 1, 7, 13, 3, 15, 14, 5 }, papers[] = { 0, 6, 11, 2, 1 };
  S.ink = 1; S.paper = 0;
  for (uint8_t p : papers) for (uint8_t k : inks) {
    bool fine = true;
    for (int i = 0; i < 64 && fine; i++) {
      const uint16_t a = (uint16_t)(0xD800 + i * 15);
      busWrite(a, k, true);
      busWrite((uint16_t)(a ^ 1), (uint8_t)~k, true);
      fine = (busRead(a, true) & 0x0F) == k;
    }
    if (fine) { S.ink = k; S.paper = p; return; }
  }
  // No ink reads back right: whatever does come back (for white), on a paper that isn't it.
  uint16_t seen = 0;
  for (int i = 0; i < 1000; i++) { busWrite((uint16_t)(0xD800 + i), 1, true); seen |= (uint16_t)(1u << (busRead((uint16_t)(0xD800 + i), true) & 0x0F)); }
  for (uint8_t p : papers) if (!(seen >> p & 1)) { S.paper = p; return; }
}

// ---- the page's scrolling, and the borders beside each test ----
// $D020 changes in the horizontal blank, ~12 cycles wide: each write waits for its cycle. $D011 changes behind the 40
// columns: only its line has to be right (diagPage.h).
// The place in the frame comes from BA: with the display on, the first badline is its first fall after the border's 100
// lines. No bus access is needed for that: a C64 whose data lines are bad shows its red too. A timer interrupt on core
// 0 (which waits up to ~60us for BA once a frame), so the tests run on under it.
static const uint BARS_ALARM = 1;                    // timer 0's (the SDK's own is 3)
static const uint32_t BARS_SYNC_EARLY_US = 30;
static const uint32_t BARS_COLOUR_EARLY_US = 14;     // the interrupt's: then it waits for the cycle, the bus's queue empty
static uint32_t lineNs() { return S.clockHz > 1004000 ? 63556 : 63943; }          // NTSC 65 cycles, PAL 63
static int frameLines() { return S.clockHz > 1004000 ? 263 : 312; }

static void barsTimes() {                            // barNext, for the page's next event
  const DiagPage::Event& e = S.page.now();
  if (e.kind == DiagPage::SYNC) S.barNext = S.barSync + (uint32_t)(frameLines() + S.page.syncLine() - S.barLine) * lineNs() / 1000 - BARS_SYNC_EARLY_US;
  else S.barNext = S.barSync + (uint32_t)((e.line - S.barLine) * (int32_t)lineNs() / 1000 + e.us) - (e.kind == DiagPage::COLOUR ? BARS_COLOUR_EARLY_US : 0);
}
static void barsWrite(uint16_t a, uint8_t d) {       // (in the interrupt: gives up rather than wait long)
  for (int i = 0; i < 400; i++) {
    if (busTryPut(MK_ADDRESS(a, true) | MK_DATA_WRITE(d))) return;
    busTryCollect();
  }
}
static void barsUntil(uint32_t us) { while (sinceUs(us) < 0) busTryCollect(); }
static void barsIrq() {
  timer_hw->intr = 1u << BARS_ALARM;
  while (S.barsOn) {
    if (S.busDead) { S.barsOn = false; return; }
    if (sinceUs(S.barNext) < -6) {
      timer_hw->alarm[BARS_ALARM] = S.barNext;
      if (sinceUs(S.barNext) < -2) return;           // (else it may have passed while it was set)
    }
    barsUntil(S.barNext);
    DiagPage& p = S.page;
    const DiagPage::Event e = p.now();
    switch (e.kind) {
      case DiagPage::COLOUR:
        barsUntil(S.barNext + BARS_COLOUR_EARLY_US);
        barsWrite(0xD020, e.colour == DiagPage::PAPER ? S.paper : e.colour);
        break;
      case DiagPage::SPLIT_REGS:
        if (p.fine()) barsWrite(0xD011, DiagPage::D011 | 7);
        break;
      case DiagPage::SPLIT_TEXT: memcpy(S.table + DiagPage::SHOWN * 40, p.fixed[0], 40); break;
      case DiagPage::NEXT:
        p.move();
        p.show(S.table);
        if (p.fine()) barsWrite(0xD011, p.d011());   // (else it is: SPLIT_REGS)
        break;
      case DiagPage::SYNC: {
        const uint32_t expected = S.barNext + BARS_SYNC_EARLY_US;
        bool seen = false;
        if (p.firstColour() != DiagPage::PAPER) { barsUntil(expected - DiagPage::FIRST_EARLY); barsWrite(0xD020, p.firstColour()); }
        if (gpio_get(BA)) while (!seen && sinceUs(expected) < (int32_t)BARS_SYNC_EARLY_US) seen = !gpio_get(BA);
        S.barSync = seen ? time_us_32() : expected;
        S.barLine = p.syncLine();
        S.barMisses = seen ? 0 : (uint8_t)(S.barMisses + 1);
        if (seen) S.barFrames++; else S.barLost++;
        if (S.barMisses > 5) {                       // no display: a still page
          S.barsOn = false;
          p.pos &= ~7;
          p.show(S.table);
          barsWrite(0xD011, DiagPage::D011 | 7);
          barsWrite(0xD020, S.paper);
          return;
        }
        p.plan();
        barsTimes();
        continue;
      }
    }
    p.at++;
    barsTimes();
  }
}
static void barsStop() {                             // (before the display goes off: no badlines, all border)
  if (!S.barsOn) return;
  S.page.settle = true;                              // at a whole row: up to 8 frames
  const uint32_t t0 = time_us_32();
  while (S.barsOn && !S.page.still && time_us_32() - t0 < 300000) { }
  irq_set_enabled(TIMER0_IRQ_1, false);
  timer_hw->inte &= ~(1u << BARS_ALARM);
  S.barsOn = false;
  S.page.pos &= ~7;
  S.page.settle = S.page.still = false;
  S.page.show(S.table);
  busWrite(0xD011, DiagPage::D011 | 7, true);
  busWrite(0xD020, S.paper, true);
}
static void barsStart() {                            // ($D011 is DiagPage's, YSCROLL 7)
  barsStop();
  busRead(0xD011, true);
  if (S.busDead) return;
  const uint32_t t0 = time_us_32();
  uint32_t low = t0;
  bool found = false;
  while (!found && time_us_32() - t0 < 60000) {
    if (gpio_get(BA)) continue;
    found = time_us_32() - low > 3000 && low != t0;
    low = time_us_32();
  }
  if (!found) return;                                // (a plain border)
  S.barSync = low;
  S.barLine = S.page.syncLine();
  S.barMisses = 0;
  S.page.holdFrames = (uint16_t)(3000000u / (frameLines() * lineNs() / 1000));     // 3 seconds at each end
  S.page.settle = S.page.still = false;
  S.page.plan();
  S.barsOn = true;
  barsTimes();
  irq_set_exclusive_handler(TIMER0_IRQ_1, barsIrq);
  irq_set_enabled(TIMER0_IRQ_1, true);
  timer_hw->intr = 1u << BARS_ALARM;
  timer_hw->inte |= 1u << BARS_ALARM;
  const uint32_t irqs = save_and_disable_interrupts();
  barsIrq();                                         // sets the alarm
  restore_interrupts(irqs);
}

static const int SPRITE_DATA = 0x400;                // in the table, free there
static void screenStart() {
  if (!S.table) S.table = vicFeedDiagTable();
  if (!S.table) { LOG("No screen: the VIC feed didn't load\n"); return; }
  if (!S.screenOn) {
    memset(S.table, 0, 4096);
    for (int c = 32; c < 127; c++) for (int r = 0; r < 8; r++) {
      const uint8_t b = (uint8_t)(FONT5[c - 32][r] << 2);
      S.table[0x800 + c * 8 + r] = b;
      S.table[0x800 + (c | 0x80) * 8 + r] = (uint8_t)~b;
    }
    static const uint8_t own[2][8] = { { 0, 0x20, 0x40, 0xFC, 0x40, 0x20, 0, 0 }, { 0x38, 0x44, 0x40, 0xF0, 0x40, 0x40, 0xFC, 0 } };
    for (int k = 0; k < 2; k++) for (int r = 0; r < 8; r++) {        // LEFT_ARROW, POUND
      S.table[0x800 + (k + 1) * 8 + r] = own[k][r];
      S.table[0x800 + (0x80 | (k + 1)) * 8 + r] = (uint8_t)~own[k][r];
    }
    for (int i = 0; i < 64; i++) S.table[SPRITE_DATA + i] = 0xFF;      // testVic()'s sprites, all solid
    for (int i = 0; i < 8; i++) S.table[0x3F8 + i] = (uint8_t)((0x3000 + SPRITE_DATA) / 64);
    drawAll();
    chooseColours();
    vicFeedDiagStart();
    S.screenOn = true;
  }
  busWrite(0xD015, 0, true);
  busWrite(0xD016, 0xC8, true);
  busWrite(0xD018, 0xCF, true);   // characters at $3000, font at $3800: both the table
  barsStop();
  vicColours();
  busWrite(0xD011, DiagPage::D011 | 7, true);
  barsStart();
}

// ---- while the page is off: a line of text in sprites, so nobody thinks it has crashed ----
// Sprites 1-4 (not 0: writeAfterRead()), 3 characters each, doubled: 12 characters in the middle of the screen.
static const uint8_t BANNER = 0x1E;
static int bannerAt(int sprite) { return 0x440 + (sprite - 1) * 0x100; }     // in the table: free there
static void bannerDraw(const char* s, uint8_t* to, int sprite) {
  memset(to, 0, 64);
  for (int k = 0; k < 3; k++) {
    char c = ' ';
    for (int i = 0; i <= (sprite - 1) * 3 + k; i++) { c = s[i]; if (!c) return; }
    for (int y = 0; y < 8; y++) to[y * 3 + k] = S.table[0x800 + c * 8 + y];
  }
}
static void bannerRegs() {
  for (int i = 1; i <= 4; i++) {
    busWrite((uint16_t)(0xD000 + i * 2), (uint8_t)(88 + (i - 1) * 48), true);
    busWrite((uint16_t)(0xD001 + i * 2), 140, true);
    busWrite((uint16_t)(0xD027 + i), S.ink, true);
  }
  for (uint16_t a : { 0xD010, 0xD01B, 0xD01C }) busWrite(a, 0, true);
  for (uint16_t a : { 0xD017, 0xD01D }) busWrite(a, BANNER, true);
}
static void bannerOff() {
  for (uint16_t a : { 0xD015, 0xD017, 0xD01D }) busWrite(a, 0, true);
  for (int i = 1; i <= 4; i++) S.table[0x3F8 + i] = (uint8_t)((0x3000 + SPRITE_DATA) / 64);
}
// Wait with no display but the text. $D011's bit 4 is off in line 48 (no badlines in the frame: the VIC-II fetches no
// characters, which would do the refresh's work) and on in line 55 (the border opens, for the sprites). The sprites'
// own fetches are all at $xx40-$xx7F and $33F9-$33FC: at most a quarter of the RAM's rows, once a frame.
static int rasterNow() {
  const uint8_t h = busRead(0xD011, true), l = busRead(0xD012, true);
  return (busRead(0xD011, true) ^ h) & 0x80 ? -1 : (h & 0x80) << 1 | l;
}
static void bannerWait(const char* s, uint32_t ms) {
  const uint32_t t0 = time_us_32();
  if (S.screenOn) {
    for (int i = 1; i <= 4; i++) {
      bannerDraw(s, S.table + bannerAt(i), i);
      S.table[0x3F8 + i] = (uint8_t)((0x3000 + bannerAt(i)) / 64);
    }
    busy_wait_ms(21);                                // (off from the next frame)
    bannerRegs();
    bool on = false;
    uint32_t frameUs = time_us_32();
    while (time_us_32() - t0 < ms * 1000 && !wantStop()) {
      const int line = rasterNow();
      if (line >= 30 && line < 44 && time_us_32() - frameUs > 5000) {
        frameUs = time_us_32();
        busWrite(0xD011, 0x07, true);
        if (!on) { busWrite(0xD015, BANNER, true); on = true; }
        for (int l = line; time_us_32() - frameUs < 3000 && (l < 50 || l > 53); ) l = rasterNow();
        busWrite(0xD011, DiagPage::D011 | 7, true);
      }
    }
    busWrite(0xD011, 0, true);
    bannerOff();
    busFlush();
  }
  while (time_us_32() - t0 < ms * 1000 && !wantStop()) sleep_ms(1);
}

// ---- the tests ----
static uint32_t clockTicks() {        // clk_sys's cycles (the M33's DWT counter)
#ifdef __arm__
  *(volatile uint32_t*)0xE000EDFC |= 1u << 24;     // DEMCR.TRCENA
  *(volatile uint32_t*)0xE0001000 |= 1u;           // DWT_CTRL.CYCCNTENA
  return *(volatile uint32_t*)0xE0001004;
#else
  return time_us_32() * CLK_MHZ;
#endif
}
static bool testClock() {
  TestResult& t = S.t[T_CLOCK];
  begin(T_CLOCK);
  if (!S.busReady) gpio_set_dir(_RST, false);   // ours let go (main() holds it if the C64 was running)
  if (!S.busReady) {
    const uint32_t t0 = time_us_32();
    while (!gpio_get(_RST) && time_us_32() - t0 < 3000000) { }
    if (!gpio_get(_RST)) {
      gpio_set_dir(_DMA, false);        // no power (USB's only runs the board): don't drive the C64's lines
      format(t.detail, sizeof t.detail, "NO POWER, OR RESET STUCK LOW");
      setResult(T_CLOCK, FAIL);
      return false;
    }
  }
  // PHI2's rising edges in 3ms, timed from the first to the last. Not under barsIrq() (edges missed: 984 KHz, not
  // 985): in the part of each frame where it needs nothing, from line 252 to the sync (NTSC: 3.7ms).
  // The best of three: an edge can be missed (this code comes from flash), and that only ever makes it slower.
  uint32_t edges = 0, high = 0, looks = 0, hz = 0;
  for (int pass = 0; pass < 3; pass++) {
    const uint32_t w0 = time_us_32();
    while (S.barsOn && !(S.page.now().kind == DiagPage::SYNC && sinceUs(S.barNext) < -3300) && time_us_32() - w0 < 50000) { }
    const uint32_t irqs = save_and_disable_interrupts();
    const uint32_t CLOCK_FROM = 200;         // (the first edges are seen late: this code coming from flash)
    uint32_t first = 0, last = 0;
    edges = 0;
    const uint32_t t0 = time_us_32();
    bool was = gpio_get(PHI2);
    while (time_us_32() - t0 < 3000) {
      const bool is = gpio_get(PHI2);
      if (is && !was) {
        // (PHI2 falls slowly, with some ringing: a rise within 600ns of the last isn't a new cycle)
        const uint32_t now = clockTicks();
        if (!edges || now - last > (uint32_t)(CLK_MHZ * 0.6f)) { last = now; if (++edges == CLOCK_FROM) first = now; }
      }
      high += is;
      looks++;
      was = is;
    }
    restore_interrupts(irqs);
    const uint32_t got = edges <= CLOCK_FROM || last == first ? edges * 1000000u / 3000 : (uint32_t)((uint64_t)(edges - CLOCK_FROM) * (CLK_MHZ * 1000000ull) / (last - first));
    if (got > hz) hz = got;
    if (!edges) break;
  }
  S.clockHz = hz;
  const uint32_t khz = (S.clockHz + 500) / 1000;
  const bool pal = khz >= 975 && khz <= 996, ntsc = khz >= 1012 && khz <= 1033;
  if (!edges) format(t.detail, sizeof t.detail, "NO CLOCK: PHI2 STUCK %s", high * 2 > looks ? "HIGH" : "LOW");
  else format(t.detail, sizeof t.detail, "PHI2 %lu.%02lu KHZ%s", (unsigned long)(S.clockHz / 1000),
              (unsigned long)(S.clockHz % 1000 / 10), pal ? " (PAL)" : ntsc ? " (NTSC)" : ": WRONG SPEED");
  if (!edges) addMore(t, "    The clock comes from the VIC-II (pin 17) through the 6510: check the crystal and clock circuit, the\n"
                         "    VIC-II and the 6510.\n");
  const bool ok = pal || ntsc;
  setResult(T_CLOCK, ok ? PASS : FAIL);
  return ok;
}

static bool testBus() {
  TestResult& t = S.t[T_BUS];
  begin(T_BUS);
  if (!S.busReady) {
    gpio_set_dir(_DMA, true);
    initActivePIO();
    ownBuses();
    S.busReady = true;
    // The VIC-II has no reset: whatever a program left on, off (as main() does). Then the C64 is held in reset: the
    // 6510's port pins are inputs (pulled up: BASIC, the KERNAL and the I/O area in the map), the CIAs quiet.
    for (int pass = 0; pass < 2; pass++) {
      for (uint16_t a : { 0xD011, 0xD015, 0xD01A }) busWrite(a, 0, true);
      busWrite(0xD019, 0xFF, true);
      sleep_ms(20);
    }
    assertResetLine(true);
    sleep_ms(10);
  }
  uint32_t baHigh = 0, irqLow = 0, nmiLow = 0;
  for (int i = 0; i < 2000; i++) {
    baHigh += gpio_get(BA);
    irqLow += !gpio_get(_IRQ);
    nmiLow += !gpio_get(_NMI);
    busy_wait_us(10);
  }
  busRead(0x0400, false);
  const char* why = nullptr;
  if (gpio_get(_DMA)) why = "/DMA WON'T GO LOW";
  else if (!baHigh) why = "BA STUCK LOW: THE VIC HOLDS THE BUS";
  else if (S.busDead) why = "BUS ACCESSES NEVER FINISH";
  else if (irqLow == 2000) why = "/IRQ STUCK LOW";
  else if (nmiLow == 2000) why = "/NMI STUCK LOW";
  format(t.detail, sizeof t.detail, "%s", why ? why : "6510 HALTED, BA, /IRQ, /NMI FREE");
  if (irqLow == 2000) addMore(t, "    /IRQ: CIA 1, the VIC-II or a cartridge holds it (the C64 is in reset).\n");
  if (nmiLow == 2000) addMore(t, "    /NMI: CIA 2, the RESTORE key's circuit or a cartridge holds it (the C64 is in reset).\n");
  setResult(T_BUS, why ? FAIL : PASS);
  return !S.busDead && baHigh && !gpio_get(_DMA);
}

// A ROM against the known versions: the nearest, and the sections that differ from it. Returns true if it is one of
// them, or one of the board's own library.
static bool identifyRom(TestResult& t, const char* what, const uint8_t* rom, uint32_t size, const DiagRomSection* sec,
                        int sections, const DiagRomVersion* ver, int versions, char* name, size_t nameSize) {
  const uint32_t whole = romCrc32(rom, size);
  for (int v = 0; v < versions; v++) {
    if (ver[v].crc == whole) { format(name, nameSize, "%s", ver[v].name); return true; }
  }
  bool blank = true;
  for (uint32_t i = 1; i < size && blank; i++) blank = rom[i] == rom[0];
  if (blank) {
    format(name, nameSize, "ALL $%02X", rom[0]);
    addMore(t, "    %s: every byte reads $%02X: the ROM or its select line (the PLA)\n", what, rom[0]);
    return false;
  }
  bool known = false;
  uint8_t slots[128];
  const int n = romLibraryList([](uint8_t) { return true; }, slots, 128);
  for (int i = 0; i < n && !known; i++) {
    char lib[33];
    uint8_t type;
    uint32_t crc;
    if (!romLibraryInfo(slots[i], lib, &type, &crc) || crc != whole) continue;
    lib[32] = 0;
    format(name, nameSize, "%s", lib);
    known = true;
  }
  const uint32_t base = sec[0].at;
  int best = 0, bestSame = -1;
  for (int v = 0; v < versions; v++) {
    int same = 0;
    for (int i = 0; i < sections; i++) same += romCrc32(rom + (sec[i].at - base), sec[i].size) == ver[v].sections[i];
    if (same > bestSame) { bestSame = same; best = v; }
  }
  if (!known) format(name, nameSize, bestSame * 4 >= sections ? "PATCHED" : "UNKNOWN");
  addMore(t, "    %s (CRC %08lX) differs from %s in %d of %d sections:\n", what, (unsigned long)whole, ver[best].name,
          sections - bestSame, sections);
  for (int i = 0; i < sections && bestSame * 4 >= sections; i++) {
    if (romCrc32(rom + (sec[i].at - base), sec[i].size) == ver[best].sections[i]) continue;
    addMore(t, "      $%04X-$%04X %s\n", sec[i].at, sec[i].at + sec[i].size - 1, sec[i].name);
  }
  return known;
}
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void readRom(uint16_t from, uint8_t* to, uint32_t size) {
  for (uint32_t i = 0; i < size && !wantStop(); i++) to[i] = busRead((uint16_t)(from + i), false);
}
// Read 8 times: a ROM on its way out may only misread now and then.
static uint32_t readRomStable(TestResult& t, const char* what, uint16_t from, uint8_t* to, uint32_t size) {
  readRom(from, to, size);
  uint32_t unstable = 0;
  uint8_t bits = 0, ones = 0, zeros = 0;
  for (int pass = 1; pass < 8 && !wantStop(); pass++) {
    readRom(from, S.romAgain, size);
    if (wantStop()) break;
    for (uint32_t i = 0; i < size; i++) if (to[i] != S.romAgain[i]) { unstable++; bits |= to[i] ^ S.romAgain[i]; }
  }
  if (S.busDead) return 0;
  if (unstable) addMore(t, "    %s: %lu bytes changed in 7 more readings (bits $%02X)\n", what, (unsigned long)unstable, bits);
  for (uint32_t i = 0; i < size; i++) { ones |= to[i]; zeros |= (uint8_t)~to[i]; }
  for (int i = 0; i < 8 && ones && zeros; i++) {        // (no bit ever changing: identifyRom() says so)
    if ((ones & zeros) == 0) break;
    if (!(ones >> i & 1) || !(zeros >> i & 1)) addMore(t, "    %s: data bit D%d always reads %s\n", what, i, ones >> i & 1 ? "HIGH" : "LOW");
  }
  return unstable;
}

static void testRoms() {
  TestResult& t = S.t[T_ROMS];
  begin(T_ROMS);
  say("READING THE ROMS");
  uint32_t unstable = readRomStable(t, "KERNAL", 0xE000, romKernal, 8192);
  unstable += readRomStable(t, "BASIC", 0xA000, romBASIC, 8192);
  if (S.busDead) { format(t.detail, sizeof t.detail, "THE BUS STOPPED ANSWERING"); setResult(T_ROMS, FAIL); return; }
  if (wantStop()) { format(t.detail, sizeof t.detail, "STOPPED"); setResult(T_ROMS, NOT_TESTED); return; }
  char k[34], b[34];
  const bool kOk = identifyRom(t, "KERNAL", romKernal, 8192, DIAG_KERNAL_SECTIONS, COUNT(DIAG_KERNAL_SECTIONS),
                               DIAG_KERNAL_VERSIONS, COUNT(DIAG_KERNAL_VERSIONS), k, sizeof k);
  const bool bOk = identifyRom(t, "BASIC", romBASIC, 8192, DIAG_BASIC_SECTIONS, COUNT(DIAG_BASIC_SECTIONS),
                               DIAG_BASIC_VERSIONS, COUNT(DIAG_BASIC_VERSIONS), b, sizeof b);
  if (unstable) format(t.detail, sizeof t.detail, "UNSTABLE: %lu WRONG READS", (unsigned long)unstable);
  else format(t.detail, sizeof t.detail, "K %.14s, B %.14s", k, b);
  setResult(T_ROMS, kOk && bOk && !unstable ? PASS : FAIL);
}

static void appendLines(char* s, size_t size, const char* prefix, uint32_t mask) {
  for (int i = 0; i < 16; i++) {
    if (!(mask >> i & 1)) continue;
    const size_t n = strlen(s);
    format(s + n, size - n, " %s%d", prefix, i);
  }
}

static void describeRam(TestResult& t, const RamFault& f, bool colour) {
  if (f.ok()) return;
  char l[80] = "";
  if (f.dataLines == f.mask) {
    format(t.detail, sizeof t.detail, "NO DATA BIT WORKS");
    addMore(t, colour ? "    The colour RAM chip, its select (the PLA, I/O decoder) or its data switch (4066).\n"
                      : "    /RAS, /CAS, the PLA or the RAM's power: all the chips at once.\n");
  } else if (f.addrLines) {
    appendLines(l, sizeof l, "A", f.addrLines);
    format(t.detail, sizeof t.detail, "ADDRESS LINE%s", l);
    addMore(t, "    Address line%s stuck or shorted%s.\n", l, colour ? "" : ": the RAM's address multiplexers (74LS257) or the bus");
  } else {
    appendLines(l, sizeof l, "D", f.bits);
    format(t.detail, sizeof t.detail, "%s%s", f.dataLines ? "DATA BIT" : "BAD CELLS, BIT", l);
  }
  if (f.count) addMore(t, "    %lu wrong reads, the first at $%04X: wrote $%02X, read $%02X\n", (unsigned long)f.count, f.firstAddr,
                       f.firstWant, f.firstGot);
  if (!colour && f.bits && f.dataLines != f.mask && !f.addrLines) {
    // The 8 chip boards' 4164s, by bit; the later board's two chips hold 4 bits each.
    static const uint8_t chip[8] = { 21, 9, 22, 10, 23, 11, 24, 12 };
    l[0] = 0;
    for (int i = 0; i < 8; i++) if (f.bits >> i & 1) { const size_t n = strlen(l); format(l + n, sizeof l - n, " U%d", chip[i]); }
    addMore(t, "    On a board with 8 RAM chips:%s\n", l);
    // The same bit wrong in the ROMs too would be the bus.
    if (S.t[T_ROMS].status == PASS) addMore(t, "    The ROMs read correctly, so the data bus itself is fine.\n");
    else if (S.t[T_ROMS].status == FAIL) addMore(t, "    The ROMs failed too: it may be the data bus, not the RAM.\n");
  }
}

static void ramResult(int i, RamFault& f, bool finished, bool colour, const char* good) {
  TestResult& t = S.t[i];
  S.fault = nullptr;
  if (S.busDead) { format(t.detail, sizeof t.detail, "THE BUS STOPPED ANSWERING"); setResult(i, FAIL); return; }
  describeRam(t, f, colour);
  if (f.ok()) format(t.detail, sizeof t.detail, "%s", finished ? good : "STOPPED");
  setResult(i, !f.ok() ? FAIL : finished ? PASS : NOT_TESTED);
}

static void testColour() {
  begin(T_COLOUR);
  say("TESTING THE COLOUR RAM");
  static const RamRange r[1] = { { 0xD800, 0xDC00 } };
  RamFault f;
  f.mask = 0x0F;
  S.fault = &f;
  DiagBus b = { true };
  if (S.screenOn) {                                  // the text would flash in every colour
    barsStop();
    busWrite(0xD011, 0, true);
    busFlush();
    busy_wait_ms(21);                                // (off from the next frame)
  }
  const bool done = ramTestAll(b, f, r, 1);
  busFlush();
  ramResult(T_COLOUR, f, done, true, "$D800-$DBFF, 4 BITS");
  if (S.screenOn && !S.busDead) { chooseColours(); screenStart(); }
}

static void testRam() {
  begin(T_RAM);
  say("TESTING RAM (ABOUT 2 SECONDS)");
  static const RamRange r[2] = { { 0x0000, 0xA000 }, { 0xC000, 0xD000 } };
  RamFault f;
  S.fault = &f;
  DiagBus b = { false };
  const bool done = ramTestAll(b, f, r, 2);
  busFlush();
  ramResult(T_RAM, f, done, false, "$0000-$9FFF, $C000-$CFFF");
}

// ---- the memory map: the 6510's own port ----
static void mapNormal() {      // in reset its port's pins are inputs, pulled up
  if (!S.map) return;
  gpio_set_dir(_RST, true);
  sleep_ms(10);
  S.map = 0;
}
// The 6510 runs our program: $01 = PORT. The screen is off for ~50ms. False: it didn't (S.cpu says how far it got).
static bool mapTo(uint8_t port) {
  barsStop();
  busWrite(0xD011, 0, true);
  sleep_ms(25);                                // (a frame: no badline, and its last write is done)
  busRead(0xD011, true);
  if (S.busDead) return false;
  vicFeedDiagStop();
  gpio_set_dir(_RST, true);
  sleep_ms(10);
  diagRun6510(port, S.cpu, CODE_6510);
  if (S.cpu.result == DIAG6510_NO_CLOCK) { S.busDead = true; return false; }
  S.map = S.cpu.result == DIAG6510_OK ? port : 0;
  vicFeedDiagResume();
  if (S.screenOn) screenStart();
  return S.map != 0;
}
// Out of reset, still halted (/DMA): the CIAs answer. The map is the power on one.
static const uint8_t MAP_CHIPS = 0x37;
static bool chipsOn() {
  if (S.map == MAP_CHIPS) return true;
  mapNormal();
  gpio_set_dir(_RST, false);
  const uint32_t t0 = time_us_32();
  while (!gpio_get(_RST) && time_us_32() - t0 < 500000) { }
  sleep_ms(5);
  S.map = MAP_CHIPS;
  return gpio_get(_RST);
}
static const char* why6510(TestResult& t) {
  const Diag6510& c = S.cpu;
  addMore(t, "    %lu cycles after reset: read the reset vector %lu times, our program %lu times, the last read $%04X\n",
          (unsigned long)c.cycles, (unsigned long)c.vectors, (unsigned long)c.program, c.last);
  if (!c.vectors) return "6510 DOESN'T START";
  return c.program ? "6510 DOESN'T RUN A PROGRAM" : "6510 MISREADS ITS RESET VECTOR";
}

// The character ROM ($01 = $33: at $D000), and the RAM under the ROMs and the I/O area ($01 = $34).
static void testHidden() {
  TestResult& t = S.t[T_HIDDEN];
  begin(T_HIDDEN);
  say("THE 6510 SETS THE MEMORY MAP");
  if (!mapTo(0x33)) {
    if (S.busDead) { format(t.detail, sizeof t.detail, "THE BUS STOPPED ANSWERING"); setResult(T_HIDDEN, FAIL); return; }
    format(t.detail, sizeof t.detail, "%s", why6510(t));
    setResult(T_HIDDEN, NOT_TESTED);
    return;
  }
  const uint32_t unstable = readRomStable(t, "CHARACTER ROM", 0xD000, CHAR_ROM, 4096);
  char name[34];
  const bool charOk = !S.busDead && identifyRom(t, "CHARACTER ROM", CHAR_ROM, 4096, DIAG_CHAR_SECTIONS,
                        COUNT(DIAG_CHAR_SECTIONS), DIAG_CHAR_VERSIONS, COUNT(DIAG_CHAR_VERSIONS), name, sizeof name) && !unstable;
  if (!S.busDead && !wantStop() && !mapTo(0x34) && !S.busDead) {
    format(t.detail, sizeof t.detail, "%s", why6510(t));
    setResult(T_HIDDEN, FAIL);                 // (it ran the first time)
    return;
  }
  // Still the KERNAL there: the program ran, but its port doesn't reach the PLA.
  int same = 0;
  for (int i = 0; i < 256 && !wantStop(); i++) {
    busWrite((uint16_t)(0xE000 + i), (uint8_t)~romKernal[i], false);
    same += busRead((uint16_t)(0xE000 + i), false) == romKernal[i];
  }
  if (same == 256) {
    format(t.detail, sizeof t.detail, "6510 PORT DOESN'T SWITCH THE MAP");
    addMore(t, "    It ran our program, but with $01 = $34 the KERNAL is still at $E000: the 6510's port (P0-P2) or the PLA.\n");
    setResult(T_HIDDEN, FAIL);
    return;
  }
  say("TESTING THE RAM UNDER THE ROMS");
  static const RamRange r[2] = { { 0xA000, 0xC000 }, { 0xD000, 0x10000 } };
  RamFault f;
  S.fault = &f;
  DiagBus b = { false };
  const bool done = !wantStop() && ramTestAll(b, f, r, 2);
  busFlush();
  char good[64];
  if (charOk) format(good, sizeof good, "%.10s; RAM A000-BFFF, D000-FFFF", name);
  else format(good, sizeof good, "CHARACTER ROM %.20s", unstable ? "UNSTABLE" : name);
  if (f.ok() && done && !charOk && !S.busDead) {
    S.fault = nullptr;
    format(t.detail, sizeof t.detail, "%s", good);
    setResult(T_HIDDEN, FAIL);
    return;
  }
  ramResult(T_HIDDEN, f, done, false, good);
}

// Does the RAM hold what it is given with only the VIC-II's refresh (5 rows a line)? The display off: its fetches
// refresh rows too. A cell leaks towards one value: a pattern, then its complement.
static void testRetention() {
  TestResult& t = S.t[T_RETENTION];
  begin(T_RETENTION);
  if (S.t[T_RAM].status == FAIL) {
    format(t.detail, sizeof t.detail, "THE MAIN RAM FAILED ALREADY");
    setResult(T_RETENTION, NOT_TESTED);
    return;
  }
  // (Test 6 failed: its RAM's faults would be found again here.)
  const bool all = S.t[T_HIDDEN].status != FAIL && S.t[T_HIDDEN].status != NOT_TESTED && (S.map == 0x34 || mapTo(0x34));
  static const RamRange every[1] = { { 0x0000, 0x10000 } }, visible[2] = { { 0x0000, 0xA000 }, { 0xC000, 0xD000 } };
  const RamRange* const r = all ? every : visible;
  const int n = all ? 1 : 2;
  say("TESTING RAM WITHOUT THE PAGE: 4 SECONDS");
  sleep_ms(700);
  RamFault f;
  S.fault = &f;
  barsStop();
  for (int inv = 0; inv < 2 && !wantStop(); inv++) {
    auto pattern = [inv](uint32_t a) { return (uint8_t)((a * 0x9Du ^ a >> 7) ^ (inv ? 0xFFu : 0u)); };
    for (int i = 0; i < n; i++) for (uint32_t a = r[i].lo; a < r[i].hi && !S.busDead; a++) busWrite((uint16_t)a, pattern(a), false);
    busWrite(0xD011, 0, true);
    bannerWait("TESTING RAM", 2000);
    for (int i = 0; i < n; i++) for (uint32_t a = r[i].lo; a < r[i].hi && !wantStop(); a++) busReadOp((uint16_t)a, false, pattern(a), true);
    busFlush();
  }
  const bool done = !wantStop();
  if (S.screenOn) { busWrite(0xD011, DiagPage::D011 | 7, true); barsStart(); }
  S.fault = nullptr;
  if (S.busDead) format(t.detail, sizeof t.detail, "THE BUS STOPPED ANSWERING");
  else if (f.count) {
    format(t.detail, sizeof t.detail, "%lu BYTE%s LOST IN 2 SECONDS", (unsigned long)f.count, f.count == 1 ? "" : "S");
    addMore(t, "    Bits $%02X, the first at $%04X: wrote $%02X, read $%02X. Many bytes: the refresh (the VIC-II, the RAM's address\n"
               "    multiplexers); a few: the RAM chip.\n", f.bits, f.firstAddr, f.firstWant, f.firstGot);
  } else format(t.detail, sizeof t.detail, "%s", !done ? "STOPPED" : all ? "64KB HELD FOR 2 SECONDS" : "VISIBLE RAM HELD FOR 2 SECONDS");
  setResult(T_RETENTION, S.busDead || f.count ? FAIL : done ? PASS : NOT_TESTED);
}

// ---- the CIAs ----
struct CiaEnv {
  TestResult& t;
  uint16_t base;
  uint line;
  int faults;
  void w(uint8_t reg, uint8_t d) { busWrite((uint16_t)(base + reg), d, true); }
  uint8_t r(uint8_t reg) { return busRead((uint16_t)(base + reg), true); }
  bool intLow() { return !gpio_get(line); }
  uint32_t us() { return time_us_32(); }
  void wait(uint32_t us) { busFlush(); busy_wait_us(us); }
  bool stop() { return wantStop(); }
  void fault(const char* f, ...) __attribute__((format(printf, 2, 3))) {
    char l[80];
    va_list a;
    va_start(a, f);
    vsnprintf(l, sizeof l, f, a);
    va_end(a);
    if (!faults++) format(t.detail, sizeof t.detail, "%s", l);     // the first on the screen, all in the report
    addMore(t, "    %s\n", l);
  }
};

static const char* const KEY_NAMES[64] = {                 // PA * 8 + PB
  "DEL", "RETURN", "CRSR RIGHT", "F7", "F1", "F3", "F5", "CRSR DOWN", "3", "W", "A", "4", "Z", "S", "E", "LEFT SHIFT",
  "5", "R", "D", "6", "C", "F", "T", "X", "7", "Y", "G", "8", "B", "H", "U", "V", "9", "I", "J", "0", "M", "K", "O", "N",
  "+", "P", "L", "-", ".", ":", "@", ",", "POUND", "*", ";", "HOME", "RIGHT SHIFT", "=", "UP ARROW", "/",
  "1", "LEFT ARROW", "CTRL", "2", "SPACE", "C=", "Q", "RUN/STOP" };

static void testCia(int i) {
  TestResult& t = S.t[i];
  begin(i);
  const bool one = i == T_CIA1;
  say("TESTING %s", NAMES[i]);
  if (one) S.portsWork = false;
  if (!chipsOn()) {
    format(t.detail, sizeof t.detail, "/RESET STAYS LOW");
    setResult(i, FAIL);
    return;
  }
  CiaEnv e = { t, (uint16_t)(one ? 0xDC00 : 0xDD00), (uint)(one ? _IRQ : _NMI), 0 };
  CiaResult res;
  if (one) ciaKeyboardPorts(e, res); else ciaSerialPorts(e, res);
  if (res.portsWork && !wantStop()) {
    ciaTimers(e, res, S.clockHz, one ? "/IRQ" : "/NMI");
    if (!wantStop()) ciaShift(e, res);
    if (!wantStop()) ciaTod(e, res, S.clockHz < 1004000);
  }
  if (one) S.portsWork = res.portsWork && !S.busDead;
  if (S.busDead) { format(t.detail, sizeof t.detail, "THE BUS STOPPED ANSWERING"); setResult(i, FAIL); return; }
  if (wantStop()) { format(t.detail, sizeof t.detail, "STOPPED"); setResult(i, NOT_TESTED); return; }
  if (!res.portsWork) addMore(t, "    %s doesn't answer: the chip (U%d), its select or the bus. The rest wasn't tested.\n", NAMES[i], one ? 1 : 2);
  int held = 0;
  for (int k = 0; k < 64; k++) if (res.held >> k & 1) {
    if (!res.faults && !held) format(t.detail, sizeof t.detail, "HELD OR SHORTED: %s", KEY_NAMES[k]);
    if (held++ < 8) addMore(t, "    Key held down (SHIFT LOCK?), or shorted: %s (PA%d-PB%d)\n", KEY_NAMES[k], k >> 3, k & 7);
  }
  if (!res.faults && !held) format(t.detail, sizeof t.detail, "%s, TIMERS, %s, MAINS %d HZ", one ? "PORTS" : "SERIAL",
                                   one ? "/IRQ" : "/NMI", res.mainsHz);
  setResult(i, res.faults ? FAIL : held ? NOT_TESTED : PASS);
}

// ---- the VIC-II and the SID ----
// For vicMemory(): the banner in the C64's own memory, the same in all four banks (screen at $0C00).
static uint8_t bannerInRam(const char* s) {
  uint8_t d[64];
  for (int i = 1; i <= 4; i++) {
    bannerDraw(s, d, i);
    for (int bank = 0; bank < 4; bank++) {
      const uint16_t at = (uint16_t)(bank * 0x4000 + 0x0A00 + i * 0x40);
      for (int k = 0; k < 64; k++) busWrite((uint16_t)(at + k), d[k], false);
      busWrite((uint16_t)(bank * 0x4000 + 0x0FF8 + i), (uint8_t)(0x28 + i), false);
    }
  }
  bannerRegs();
  return BANNER;
}
static uint8_t paperNow() { return S.paper; }       // (ChipEnv has a ram() of its own: S isn't usable in it)
// Writes while sprite 0 is on. On the first line of its DMA BA only falls during PHI2 of cycle 55, so ba_monitor counts
// its 3 cycles of notice from the next one, and a write in the third (cycle 58) is lost: the VIC-II has the bus. (Once
// a frame; measured: 20 of 125,000 runs of 3-6 writes, only with sprite 0.) A 6510 never writes there: that takes 4
// writes in a row. A read waits for BA, and the write queued behind it follows straight away.
static void writeAfterRead(uint16_t a, uint8_t d, bool io) {
  busFlush();
  busReadOp(0xD012, true, 0, false);
  busWrite(a, d, io);
}

struct ChipEnv : CiaEnv {
  void pen(bool low) {                               // the light pen is port 1's fire button, CIA 1's PB4
    if (low) { busWrite(0xDC01, 0xEF, true); busWrite(0xDC03, 0x10, true); }
    else { busWrite(0xDC03, 0, true); busWrite(0xDC01, 0xFF, true); }
  }
  void w(uint8_t reg, uint8_t d) { writeAfterRead((uint16_t)(base + reg), d, true); }
  void ram(uint16_t a, uint8_t d) { writeAfterRead(a, d, false); }
  uint8_t paper() { return paperNow(); }
  uint8_t banner() { return bannerInRam("TESTING VIC"); }
  void bank(int b) { busWrite(0xDD00, (uint8_t)(0x04 | (3 - b)), true); }
};

static void testVic() {
  TestResult& t = S.t[T_VIC];
  begin(T_VIC);
  say("TESTING THE VIC-II");
  chipsOn();
  barsStop();
  busWrite(0xDD00, 0x07, true); busWrite(0xDD02, 0x3F, true);
  ChipEnv e = { { t, 0xD000, (uint)_IRQ, 0 } };
  VicResult res;
  vicRaster(e, res, S.clockHz);
  if (!wantStop()) vicRegisters(e, res);
  const bool seen = S.screenOn, runs = res.lines && !wantStop();
  const bool ramOk = S.t[T_RAM].status != FAIL;
  if (runs) {
    vicInterrupt(e, res);
    if (seen) {
      for (int x = 34; x < 37; x++) {
        busWrite((uint16_t)(0xD800 + 23 * 40 + x), S.paper, true);     // for them to touch, unseen
        S.table[23 * 40 + x] = 0xA0;
      }
      vicSprites(e, res);
      S.page.show(S.table);
    }
    vicPen(e, res);
  }
  if (runs && ramOk && !wantStop()) {
    // The VIC on the C64's own memory, ~0.5s: all of it in the paper's colour, a plain page and nothing flashing.
    for (uint16_t i = 0; i < 1000; i++) busWrite((uint16_t)(0xD800 + i), S.paper, true);
    busRead(0xD020, true);
    vicFeedDiagStop();
    vicMemory(e, res);
    bannerOff();
    busWrite(0xDD00, 0x07, true);
    busWrite(0xD018, 0xCF, true);
    busRead(0xD018, true);
    vicFeedDiagResume();
  }
  busWrite(0xD01A, 0, true);
  busWrite(0xD019, 0xFF, true);
  if (seen) screenStart();
  if (S.busDead) { format(t.detail, sizeof t.detail, "THE BUS STOPPED ANSWERING"); setResult(T_VIC, FAIL); return; }
  if (wantStop() && !res.faults) { format(t.detail, sizeof t.detail, "STOPPED"); setResult(T_VIC, NOT_TESTED); return; }
  if (!res.faults) format(t.detail, sizeof t.detail, "%dX%d, SPRITES, /IRQ, PEN%s", res.lines, res.cycles, ramOk ? ", MEMORY" : "");
  if (!ramOk) addMore(t, "    What it sees of the C64's memory wasn't tested: the main RAM failed.\n");
  setResult(T_VIC, res.faults ? FAIL : PASS);
}

static void testSid() {
  TestResult& t = S.t[T_SID];
  begin(T_SID);
  say("TESTING THE SID");
  chipsOn();
  ChipEnv e = { { t, 0xD400, (uint)_IRQ, 0 } };
  SidResult res;
  sidQuiet(e);
  sidOscillator(e, res, S.clockHz);
  if (!wantStop()) sidEnvelope(e, res);
  if (!wantStop()) sidPots(e, res);
  if (!wantStop()) {
    say("LISTEN: 3 NOTES AND A SWEEP, 3 TIMES");
    sidSounds(e);
  }
  sidQuiet(e);
  if (S.busDead) { format(t.detail, sizeof t.detail, "THE BUS STOPPED ANSWERING"); setResult(T_SID, FAIL); return; }
  if (wantStop() && !res.faults) { format(t.detail, sizeof t.detail, "STOPPED"); setResult(T_SID, NOT_TESTED); return; }
  if (!res.faults) format(t.detail, sizeof t.detail, "%s. NOTES AND SWEEP HEARD 3 TIMES?", res.combined >= 0x80 ? "8580" : "6581");
  addMore(t, "    Only voice 3 can be read back: listen for the others, the volume and the filter. Paddle inputs $%02X $%02X;\n"
             "    saw + triangle peaks at $%02X (from $80: an 8580)\n", res.potX, res.potY, res.combined);
  setResult(T_SID, res.faults ? FAIL : PASS);
}

// ---- the keyboard and the joysticks: watched whenever nothing else runs ----
// These eight keys take every line of the keyboard once (PA0-7, PB0-7); RESTORE has its own circuit to /NMI.
struct Prompt { const char* name; uint8_t at; };
static const Prompt KEYS[] = { { "DEL", 0 }, { "W", 9 }, { "D", 18 }, { "8", 27 }, { "M", 36 }, { ":", 45 }, { "^", 54 },
                               { "STOP", 63 }, { "RESTORE", 64 } };
static const char* const JOYS[5] = { "UP", "DOWN", "LEFT", "RIGHT", "FIRE" };
static const uint16_t KEYS_ALL = 0x1FF, JOYS_ALL = 0x3FF;

// The whole keyboard, as it looks. (SHIFT LOCK is the left SHIFT's contact.)
struct Cap { uint8_t x, row; const char* label; uint8_t at; };
#define LA "\1"
#define PD "\2"
static const Cap CAPS[] = {
  { 2, 0, LA, 57 }, { 4, 0, "1", 56 }, { 6, 0, "2", 59 }, { 8, 0, "3", 8 }, { 10, 0, "4", 11 }, { 12, 0, "5", 16 },
  { 14, 0, "6", 19 }, { 16, 0, "7", 24 }, { 18, 0, "8", 27 }, { 20, 0, "9", 32 }, { 22, 0, "0", 35 }, { 24, 0, "+", 40 },
  { 26, 0, "-", 43 }, { 28, 0, PD, 48 }, { 30, 0, "HOM", 51 }, { 34, 0, "DEL", 0 }, { 38, 0, "F1", 4 },
  { 1, 1, "CTL", 58 }, { 5, 1, "Q", 62 }, { 7, 1, "W", 9 }, { 9, 1, "E", 14 }, { 11, 1, "R", 17 }, { 13, 1, "T", 22 },
  { 15, 1, "Y", 25 }, { 17, 1, "U", 30 }, { 19, 1, "I", 33 }, { 21, 1, "O", 38 }, { 23, 1, "P", 41 }, { 25, 1, "@", 46 },
  { 27, 1, "*", 49 }, { 29, 1, "^", 54 }, { 31, 1, "RESTR", 64 }, { 38, 1, "F3", 5 },
  { 0, 2, "RS", 63 }, { 3, 2, "SL", 15 }, { 6, 2, "A", 10 }, { 8, 2, "S", 13 }, { 10, 2, "D", 18 }, { 12, 2, "F", 21 },
  { 14, 2, "G", 26 }, { 16, 2, "H", 29 }, { 18, 2, "J", 34 }, { 20, 2, "K", 37 }, { 22, 2, "L", 42 }, { 24, 2, ":", 45 },
  { 26, 2, ";", 50 }, { 28, 2, "=", 53 }, { 30, 2, "RETURN", 1 }, { 38, 2, "F5", 6 },
  { 0, 3, "C=", 61 }, { 3, 3, "SHF", 15 }, { 7, 3, "Z", 12 }, { 9, 3, "X", 23 }, { 11, 3, "C", 20 }, { 13, 3, "V", 31 },
  { 15, 3, "B", 28 }, { 17, 3, "N", 39 }, { 19, 3, "M", 36 }, { 21, 3, ",", 47 }, { 23, 3, ".", 44 }, { 25, 3, "/", 55 },
  { 27, 3, "SHF", 52 }, { 31, 3, "DN", 7 }, { 34, 3, "RT", 2 }, { 38, 3, "F7", 3 },
  { 9, 4, "     SPACE     ", 60 } };
static const uint8_t K_SPACE = 60, K_LSHIFT = 15, K_STOP = 63;
static int fullCount() {                             // (not popcount: libgcc's goes into the SRAM)
  int n = S.fullRestore;
  for (int i = 0; i < 64; i++) n += S.fullDone >> i & 1;
  return n;
}

static void livePrompts() {                          // on the screen: what has been seen, reversed
  char l[41] = "";
  put(2, ROW[T_KEYS] + 1, "", 38);
  for (int i = 0, x = 2; i < COUNT(KEYS); x += (int)strlen(KEYS[i].name) + 1, i++)
    put(x, ROW[T_KEYS] + 1, KEYS[i].name, 0, S.keysDone >> i & 1);
  const int n = fullCount();
  if (n == 65) format(l, sizeof l, "FULL KEYBOARD TEST: ALL 65 KEYS");
  else format(l, sizeof l, "ANY OTHER KEY: FULL TEST (%d OF 65)", n);
  put(2, ROW[T_KEYS] + 2, l, 38);
  for (int p = 0; p < 2; p++) {
    const int y = ROW[T_JOYS] + 1 + p;
    put(2, y, p ? "PORT 2:" : "PORT 1:", 38);
    for (int k = 0, x = 10; k < 5; x += (int)strlen(JOYS[k]) + 1, k++) put(x, y, JOYS[k], 0, S.joysDone >> (p * 5 + k) & 1);
  }
  put(0, PAGE_KEYS, " FULL KEYBOARD TEST", 40, true);
  put(0, PAGE_KEYS + 2, "PRESS EVERY KEY, ONE AT A TIME:", 40);
  for (const Cap& c : CAPS) put(c.x, PAGE_KEYS + 5 + c.row * 2, c.label, 0, c.at == 64 ? S.fullRestore : S.fullDone >> c.at & 1);
  format(l, sizeof l, "%d OF 65 KEYS WORK", n);
  put(0, PAGE_KEYS + 16, n == 65 ? "ALL 65 KEYS WORK" : l, 40);
  put(0, PAGE_KEYS + 17, "SL (SHIFT LOCK) IS THE LEFT SHIFT", 40);
  put(0, PAGE_KEYS + 19, "TO LEAVE: RUN/STOP (RS) 3 TIMES IN A ROW", 40);
  put(0, PAGE_KEYS + 20, "OR NO KEY FOR 10 SECONDS", 40);
  for (int y = PAGE_KEYS; y < DiagPage::ROWS; y++) S.page.colours[y] = n == 65 ? 5 : 8;
}
static void liveHint() {
  S.hintUs = 0;
  fixedLine(0, S.page.paused ? "PAUSED: LET GO OF SPACE TO GO ON" : S.fullView ? "THE KEYS PRESSED ARE SHOWN REVERSED" : "HOLD SPACE TO PAUSE THE SCROLLING");
}
static void fullShow(bool on) {
  S.fullView = on;
  S.stops = 0;
  S.watchUs = 0;
  S.page.follow = on ? PAGE_KEYS * 8 : -1;
  S.page.jump = (on ? PAGE_KEYS : PAGE2) * 8;
}

// The result as it stands; the detail (the report's) says what is still to press.
static void liveResult(int i) {
  TestResult& t = S.t[i];
  const bool keys = i == T_KEYS;
  const bool done = keys ? S.keysDone == KEYS_ALL : S.joysDone == JOYS_ALL;
  t.more[0] = 0;
  if (!S.portsWork) format(t.detail, sizeof t.detail, "CIA 1 CAN'T READ IT");
  else if (done) format(t.detail, sizeof t.detail, "%s", keys ? "ALL 16 LINES AND RESTORE" : "BOTH PORTS");
  else {
    format(t.detail, sizeof t.detail, keys ? "PRESS" : "MOVE");
    for (int k = 0; k < (keys ? COUNT(KEYS) : 10); k++) {
      if ((keys ? S.keysDone : S.joysDone) >> k & 1) continue;
      const size_t n = strlen(t.detail);
      if (keys) format(t.detail + n, sizeof t.detail - n, " %s", KEYS[k].name);
      else format(t.detail + n, sizeof t.detail - n, " %d%c", k / 5 + 1, JOYS[k % 5][0]);
    }
  }
  setResult(i, S.portsWork && done ? PASS : NOT_TESTED);
}

static void liveStart() {
  chipsOn();
  for (uint16_t r : { 0xDC0D, 0xDD0D }) { busWrite(r, 0x7F, true); busRead(r, true); }     // no interrupts from the CIAs
  for (uint16_t r : { 0xDC02, 0xDC03 }) busWrite(r, 0, true);
  for (uint16_t r : { 0xDC00, 0xDC01 }) busWrite(r, 0xFF, true);
  busWrite(0xDD00, 0x07, true); busWrite(0xDD02, 0x3F, true);                              // the serial bus let go
  busRead(0xDD00, true);
  io_bank0_hw->intr[_NMI / 8] = 4u << (_NMI % 8 * 4);
  S.keysDown = 0;
  S.joyDown[0] = S.joyDown[1] = 0;
  S.fullView = S.page.paused = false;
  S.watchUs = 0;
  S.page.follow = -1;                                // to and fro by itself
  livePrompts();
  liveHint();
  S.live = true;
}

// One look at the keyboard and the joysticks (~100us), every 5ms: taken when two looks agree.
static void keysLive() {
  if (!S.busReady || S.busDead || !S.portsWork || wantStop()) return;
  if (!S.live) liveStart();
  uint8_t joy[2][2];
  uint64_t m[2] = { 0, 0 };
  for (int look = 0; look < 2; look++) {
    joy[look][0] = (uint8_t)(~busRead(0xDC01, true) & 0x1F);     // port 1 is on PB, port 2 on PA
    joy[look][1] = (uint8_t)(~busRead(0xDC00, true) & 0x1F);
    if (!(joy[look][0] | joy[look][1])) for (int c = 0; c < 8; c++) {
      busWrite(0xDC00, (uint8_t)~(1u << c), true);
      busWrite(0xDC02, (uint8_t)(1u << c), true);
      busRead(0xDC01, true);
      m[look] |= (uint64_t)(uint8_t)~busRead(0xDC01, true) << (c * 8);
      busWrite(0xDC02, 0, true);
    }
    busWrite(0xDC00, 0xFF, true);
    busFlush();
    busy_wait_us(look ? 0 : 2000);
  }
  if (S.busDead || m[0] != m[1] || joy[0][0] != joy[1][0] || joy[0][1] != joy[1][1]) return;
  const uint16_t keysWere = S.keysDone, joysWere = S.joysDone;
  bool news = false;
  const uint64_t down = m[0] & ~S.keysDown;
  S.keysDown = m[0];
  const uint64_t fullWas = S.fullDone;
  const bool restoreWas = S.fullRestore;
  for (int k = 0; k < 64; k++) if (down >> k & 1) {
    say("KEY: %s", KEY_NAMES[k]);
    S.keyUs = time_us_32();                          // (the left SHIFT too, when it goes down)
    LOG("%s (PA%d-PB%d)\n", S.status, k >> 3, k & 7);
    S.hintUs = startUs();
    const uint64_t others = m[0] & ~(1ull << k) & ~(1ull << K_LSHIFT);     // (SHIFT LOCK may be down)
    if (others) continue;                            // (more than one down: they can look like others)
    S.fullDone |= 1ull << k;
    bool lines = k == K_SPACE;                       // the full test starts with a key the short one doesn't use
    for (int i = 0; i < COUNT(KEYS); i++) if (KEYS[i].at == k) { S.keysDone |= (uint16_t)(1u << i); lines = true; }
    S.stops = k == K_STOP ? (uint8_t)(S.stops + 1) : 0;
    if (S.fullView && S.stops == 3) { LOG("RUN/STOP 3 times: the results\n"); fullShow(false); liveHint(); }
    if (!lines && !S.fullView) { LOG("The full keyboard test\n"); fullShow(true); }
  }
  if (m[0] & ~(1ull << K_LSHIFT)) S.keyUs = time_us_32();
  // RESTORE is a pulse of a few us: the pin's edge latch. (The CIA's interrupts are off.)
  const uint32_t nmi = 4u << (_NMI % 8 * 4);
  const bool restored = io_bank0_hw->intr[_NMI / 8] & nmi;
  if (restored) {
    io_bank0_hw->intr[_NMI / 8] = nmi;
    say("KEY: RESTORE");
    LOG("%s (/NMI)\n", S.status);
    S.keysDone |= 1u << 8;
    S.fullRestore = true;
    S.stops = 0;
    S.keyUs = time_us_32();
    S.hintUs = startUs();
  }
  for (int p = 0; p < 2; p++) {
    const uint8_t now = joy[0][p], fresh = (uint8_t)(now & ~S.joyDown[p]);
    S.joyDown[p] = now;
    for (int k = 0; k < 5; k++) if (fresh >> k & 1) {
      say("JOYSTICK %d: %s", p + 1, JOYS[k]);
      LOG("%s\n", S.status);
      S.hintUs = startUs();
      S.joysDone |= (uint16_t)(1u << (p * 5 + k));
    }
  }
  if (S.keysDone != keysWere) { news = true; if (S.keysDone == KEYS_ALL) liveResult(T_KEYS); }
  if (S.joysDone != joysWere) { news = true; if (S.joysDone == JOYS_ALL) liveResult(T_JOYS); }
  if (S.fullDone != fullWas || S.fullRestore != restoreWas) {
    news = true;
    if (fullCount() == 65) LOG("ALL 65 KEYS WORK\n");
  }
  if (news) livePrompts();
  if (S.fullView && sinceUs(S.keyUs) > 10000000) { fullShow(false); liveHint(); }
  // In use (SPACE only pauses): their part of the page, until 3 seconds after the last of it
  const bool joyUsed = S.joyDown[0] | S.joyDown[1], keyUsed = (m[0] & ~(1ull << K_LSHIFT) & ~(1ull << K_SPACE)) || restored;
  if (joyUsed && S.fullView) fullShow(false);
  if (!S.fullView && (joyUsed || keyUsed)) { S.watchUs = startUs(); S.page.follow = PAGE2 * 8; }
  else if (S.watchUs && sinceUs(S.watchUs) > 3000000) { S.watchUs = 0; S.page.follow = -1; }
  const bool pause = m[0] >> K_SPACE & 1 && !S.fullView;
  if (pause != S.page.paused) { S.page.paused = pause; liveHint(); }
  else if (S.hintUs && sinceUs(S.hintUs) > 2000000) liveHint();
}

static void runTest(int i) {
  if (i != T_CLOCK && i != T_BUS && S.busDead) {
    format(S.t[i].detail, sizeof S.t[i].detail, "THE BUS DOESN'T ANSWER");
    setResult(i, NOT_TESTED);
    return;
  }
  if (i < T_HIDDEN) mapNormal();
  switch (i) {
    case T_CLOCK: testClock(); break;
    case T_BUS: testBus(); break;
    case T_ROMS: testRoms(); break;
    case T_RAM: testRam(); break;
    case T_COLOUR: testColour(); break;
    case T_HIDDEN: testHidden(); break;
    case T_RETENTION: testRetention(); break;
    case T_CIA1: case T_CIA2: testCia(i); break;
    case T_VIC: testVic(); break;
    case T_SID: testSid(); break;
    case T_KEYS: S.keysDone = 0; S.fullDone = 0; S.fullRestore = false; liveResult(i); break;   // (asked for: from the start)
    case T_JOYS: S.joysDone = 0; liveResult(i); break;
  }
}

// False: nothing more can be tested (no clock, or no bus).
static bool runAll() {
  if (!testClock() || !testBus()) {
    for (int i = 0; i < TESTS; i++) if (S.t[i].status == NOT_RUN || S.t[i].status == RUNNING) setResult(i, NOT_TESTED);
    say("NOTHING MORE CAN BE TESTED");
    drawOutcome(S.status);
    return false;
  }
  drawOutcome("TESTING...");
  screenStart();
  // The colour RAM before the main RAM: the screen's colours depend on it.
  for (int i : { T_ROMS, T_COLOUR, T_RAM, T_HIDDEN, T_RETENTION, T_CIA1, T_CIA2, T_VIC, T_SID }) { if (wantStop()) break; runTest(i); }
  if (S.map != MAP_CHIPS) mapNormal();
  if (!wantStop()) { liveResult(T_KEYS); liveResult(T_JOYS); }     // what has been pressed since the start still counts
  int bad = 0;
  for (int i = 0; i < TESTS; i++) bad += S.t[i].status == FAIL;
  if (S.stop) say("STOPPED");
  else if (S.busDead) {
    for (int i = 0; i < TESTS; i++) if (S.t[i].status == NOT_RUN || S.t[i].status == RUNNING) setResult(i, NOT_TESTED);
    say("THE BUS STOPPED ANSWERING");
  } else if (bad) say("%d TEST%s FAILED%s", bad, bad == 1 ? "" : "S", S.portsWork && !S.looping ? ". NOW KEYS, JOYSTICKS" : "");
  else if (S.portsWork && !S.looping && (S.keysDone != KEYS_ALL || S.joysDone != JOYS_ALL)) say("NO FAULT FOUND. NOW KEYS AND JOYSTICKS");
  else say("NO FAULT FOUND IN WHAT WAS TESTED");
  LOG("%s\n", S.status);
  drawOutcome(S.status);
  if (!S.looping) S.page.follow = -1;                // the page goes to and fro
  return true;
}

// ---- core 1: the session ----
static bool parseHex(const char*& p, uint32_t& v) {
  while (*p == ' ' || *p == '$' || *p == ',') p++;
  char* end;
  const uint32_t got = (uint32_t)strtoul(p, &end, 16);
  if (end == p) return false;         // (V keeps its default)
  v = got;
  p = end;
  return true;
}

static void sessionLine(char* l) {
  const char c = l[0] >= 'A' && l[0] <= 'Z' ? (char)(l[0] + 32) : l[0];
  const char* p = l + (c ? 1 : 0);
  if (c == '!') {                       // the normal console's reboots, for c64term.py
    for (const char* w : { "reset", "save", "menu", "bootsel" }) {
      if (strcasecmp(p, w)) continue;
      for (const char* q = l; *q; q++) remoteConsoleChar(*q);
      remoteConsoleChar('\n');
      return;
    }
    printf("ERR the diagnostic is running (q: reboot normally)\n");
    return;
  }
  switch (c) {
    case 0: break;
    case 'p': printReport(); break;
    case 's': S.stop = true; break;
    case 'q': printf("Rebooting\n"); S.stop = true; remoteReboot = REMOTE_REBOOT_RESET; return;
    case 'r': case 'w': case 't': {
      uint32_t a = 0, v = c == 'r' ? 16 : 0;
      if (!parseHex(p, a) || a > 0xFFFF || (c == 'w' && (!parseHex(p, v) || v > 0xFF))) { printHelp(); return; }
      if (c == 'r') parseHex(p, v);
      if (S.busy || S.req) { printf("Busy (s: stop)\n"); break; }
      S.arg1 = a; S.arg2 = v; __dmb();
      S.req = c;
      return;
    }
    case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9': {
      const int n = atoi(l);
      if (n < 1 || n > TESTS) { printHelp(); return; }
      if (S.busy || S.req) { printf("Busy (s: stop)\n"); break; }
      S.req = (char)('0' + n);
      return;
    }
    case 'a': case 'l':
      if (S.busy || S.req) { printf("Busy (s: stop)\n"); break; }
      S.req = c;
      return;
    default: printHelp(); return;
  }
  printf("> ");
}

// The freeze button, whatever core 0 is doing: a tap runs the tests again (not while they run), held for a second it
// reboots to BASIC there and then: DIAG_SKIP, as it is still down. The press that started the diagnostic doesn't count.
static void freezeButton() {
  if (gpio_get(FREEZE_BUTTON)) {
    if (S.buttonUs && sinceUs(S.buttonUs) > 30000) {
      fixedLine(1, BUTTONS);
      if (S.buttonSeen && !S.busy && !S.req) S.req = 'a';
    }
    S.buttonUs = 0;
    S.buttonSeen = true;
    return;
  }
  if (!S.buttonSeen || remoteReboot != REMOTE_REBOOT_NONE) return;
  if (!S.buttonUs) S.buttonUs = startUs();
  const int32_t held = sinceUs(S.buttonUs);
  if (held > 1000000) {
    fixedLine(1, "REBOOTING TO BASIC", true);
    powman_hw->scratch[DIAG_SCRATCH] = DIAG_SKIP;
    remoteReboot = REMOTE_REBOOT_RESET;
  } else if (held > 250000) {
    fixedLine(1, "KEEP HOLDING TO GO TO BASIC", true);
  }
}

static void diagCore1() {
  irq_set_enabled(USBCTRL_IRQ, true);   // its events are taken by tud_task() here
  while (true) {
    tud_task();
    logDrainCore0();
    freezeButton();
    const bool on = tud_cdc_connected();
    if (on && !S.connected) { busy_wait_ms(50); tud_task(); printReport(); printHelp(); }
    S.connected = on;
    const int ch = getchar_timeout_us(0);
    if (ch == '\r' || ch == '\n') {
      if (S.lineLen || ch == '\r') printf("\n");
      S.line[S.lineLen] = 0;
      const bool any = S.lineLen || ch == '\r';
      S.lineLen = 0;
      if (any) sessionLine(S.line);
    } else if (ch == 8 || ch == 127) {
      if (S.lineLen) { S.lineLen--; printf("\b \b"); }
    } else if (ch >= 32 && ch < 127 && S.lineLen < sizeof S.line - 1) {
      S.line[S.lineLen++] = (char)ch;
      putchar(ch);
    }
    fflush(stdout);
    // Core 0 does the reboot; stuck (the clock stopped during an access), this core does.
    if (remoteReboot == REMOTE_REBOOT_NONE) S.rebootAskedUs = 0;
    else if (!S.rebootAskedUs) S.rebootAskedUs = startUs();
    else if (sinceUs(S.rebootAskedUs) > 2000000) { picoRebootFromCore1(remoteReboot); S.rebootAskedUs = startUs(); }
  }
}

// ---- core 0 ----
static void rebootNow() {
  LOG("Rebooting\n");
  barsStop();
  busy_wait_ms(50);
  gpio_set_dir(_RST, false);
  picoReboot(remoteReboot);
}

static void doRequest(char c) {
  S.busy = true;
  S.stop = false;
  S.req = 0;
  S.live = false;
  const uint16_t a = (uint16_t)S.arg1;
  if (S.busDead && (c == 'a' || c == 'l' || (c >= '1' && c < '1' + TESTS))) {
    // An access is still stuck in the PIO: start afresh, which runs everything.
    LOG("The bus had stopped: starting again\n");
    powman_hw->scratch[DIAG_SCRATCH] = DIAG_MAGIC;
    remoteReboot = REMOTE_REBOOT_RESET;
    return;
  }
  if (c == 'a') runAll();
  else if (c >= '1' && c < '1' + TESTS) {
    if (!S.busReady && c > '1') { if (testClock() && testBus()) screenStart(); }
    if (S.busReady || c == '1') runTest(c - '1');
    if (S.map != MAP_CHIPS) mapNormal();
    say("DONE");
  } else if (c == 'l') {
    S.looping = true;
    for (uint32_t n = 1; !wantStop(); n++) {
      if (!runAll()) break;
      LOG("Loop %lu done\n", (unsigned long)n);
    }
    S.looping = false;
    LOG("Loop stopped (p: the counts)\n");
  } else if (!S.busReady || S.busDead) {
    LOG("The bus isn't ours: run test 2 first\n");
  } else if (c == 'r') {
    // As the map is now: BASIC, the KERNAL; $D000-$DFFF is the I/O area.
    for (uint32_t n = 0; n < S.arg2 && n < 0x10000 && !wantStop(); n += 16) {
      char l[64];
      l[0] = 0;
      for (uint32_t k = 0; k < 16 && n + k < S.arg2; k++) {
        const uint16_t at = (uint16_t)(a + n + k);
        const size_t len = strlen(l);
        format(l + len, sizeof l - len, " %02X", busRead(at, (at >> 12) == 0xD));
      }
      LOG("%04X:%s\n", (uint16_t)(a + n), l);
      busy_wait_ms(2);                  // (core 1 prints them from a 4KB queue)
    }
  } else if (c == 'w') {
    busWrite(a, (uint8_t)S.arg2, (a >> 12) == 0xD);
    LOG("%04X: wrote %02X, reads %02X\n", a, (unsigned)S.arg2, busRead(a, (a >> 12) == 0xD));
  } else if (c == 't') {
    LOG("Reading %04X over and over: s stops\n", a);
    while (!wantStop()) { busReadOp(a, (a >> 12) == 0xD, 0, false); }
    busFlush();
    LOG("Stopped\n");
  }
  if (S.busDead) LOG("The bus stopped answering (q: reboot)\n");
  S.busy = false;
}

void diagRun() {
  powman_hw->scratch[DIAG_SCRATCH] = 0;
  memset(&S, 0, sizeof S);
  S.ink = 1;
  S.page.init(PAGE2 * 8);
  format(S.status, sizeof S.status, "STARTING");
  romFlashSafeTiming();
  // USB to core 1
  irq_set_enabled(USBCTRL_IRQ, false);
  logCore1OwnsUSB = true;
  multicore_reset_core1();
  multicore_launch_core1_with_stack(diagCore1, (uint32_t*)(((uintptr_t)ram + 7) & ~(uintptr_t)7), STACK_SIZE - 16);

  LOG("\nCHIMERA-64 DIAGNOSTIC\n");
  S.busy = true;
  runAll();
  S.busy = false;

  uint32_t lookUs = time_us_32(), keysUs = lookUs;
  while (true) {
    if (remoteReboot != REMOTE_REBOOT_NONE) rebootNow();
    const char c = S.req;
    if (c) { __dmb(); doRequest(c); }
    else if (time_us_32() - keysUs > 5000) { keysUs = time_us_32(); keysLive(); }
    // Waiting for power or a clock: look again every 2 seconds. Had one and it's gone (the C64 switched off): start
    // afresh, with the C64's lines let go.
    if (!S.req && time_us_32() - lookUs > (S.busReady ? 100000u : 2000000u)) {
      lookUs = time_us_32();
      const bool was = gpio_get(PHI2);
      bool clock = false;               // (one look decides: a second one could be a half cycle later, back at WAS)
      while (!clock && time_us_32() - lookUs < 1000) clock = gpio_get(PHI2) != was;
      if (!S.busReady && clock && gpio_get(_RST)) S.req = 'a';
      if (S.busReady && !clock) {
        LOG("The clock stopped: starting again\n");
        powman_hw->scratch[DIAG_SCRATCH] = DIAG_MAGIC;
        remoteReboot = REMOTE_REBOOT_RESET;
      }
    }
  }
}

bool diagCommand(const char* cmd, const char*) {
  if (strcasecmp(cmd, "diag")) return false;
  powman_hw->scratch[DIAG_SCRATCH] = DIAG_MAGIC;
  printf("OK rebooting into the diagnostic\n");
  remoteReboot = REMOTE_REBOOT_RESET;
  return true;
}
