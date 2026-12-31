// SPDX-License-Identifier: GPL-3.0-or-later
// The SID Analyser's capture queue and its console command. See sidCapture.h.
// This file's code runs from flash, apart from the hook and the drain: in both CPUs' overlays (SRAM).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "hardware/structs/timer.h"
#include "sidCapture.h"
#include "midi/midi.h"
#include "vicFeed.h"
#include "settings.h"

__attribute__((section(".late_bss.sidOn"))) volatile uint32_t sidOn;
__attribute__((section(".sid_noload"))) SidCapture sidCap;

#define FNV_BASIS 0x811C9DC5u
#define FNV_PRIME 0x01000193u

// Core 0, from writeToC64(): no waiting, no calls.
static inline __attribute__((always_inline)) void hookBody(uint16_t addr, uint8_t val) {
  const uint32_t reg = addr & 0x1Fu;
  if (reg > 0x18u) return;                          // no register to write there ($D7FF: the test programs' result)
  const uint32_t h = sidCap.head;
  if (h - sidCap.tail >= SID_RING) { sidCap.lost = sidCap.lost + 1u; return; }
  sidCap.ring[h % SID_RING] = timer_hw->timerawl << 13 | reg << 8 | val;
  __dmb();
  sidCap.head = h + 1u;
}

void sidPage816(uint16_t a, uint8_t v);

// Core 1: up to 4 a call. (The bus takes at most one write a cycle and this runs once a cycle, so it catches up.)
// Streaming: only when the UART's FIFO is empty, then up to the 8 events that fill it: it never waits.
static inline __attribute__((always_inline)) void drainBody(void (*page)(uint16_t, uint8_t)) {
  uint32_t t = sidCap.tail;
  if (__builtin_expect(!d6Write, 0)) d6Write = page;   // (the 80 columns switched off: vicFeed.cpp clHooks())
  const uint32_t depth = sidCap.head - t;
  if (!depth) return;
  __dmb();
  if (depth > sidCap.maxDepth) sidCap.maxDepth = depth;
  uint32_t n = 4u;
  if (sidCap.stream) { if (!(uart0_hw->fr & UART_UARTFR_TXFE_BITS)) return; n = 8u; }
  const uint32_t now = timer_hw->timerawl;
  for (n = depth < n ? depth : n; n; n--) {
    const uint32_t e = sidCap.ring[t % SID_RING];
    const uint32_t late = (now - (e >> 13)) & 0x7FFFFu;
    if (late > sidCap.maxLateUs) sidCap.maxLateUs = late;
    sidCap.hash = ((sidCap.hash ^ (e >> 8 & 0x1Fu)) * FNV_PRIME ^ (e & 0xFFu)) * FNV_PRIME;
    if (sidCap.stream) {
      const uint32_t w = (e >> 5 & 0xFFE000u) | (e & 0x1FFFu);
      uart0_hw->dr = 0xC0u | w >> 18;
      uart0_hw->dr = 0x80u | (w >> 12 & 0x3Fu);
      uart0_hw->dr = 0x80u | (w >> 6 & 0x3Fu);
      uart0_hw->dr = 0x80u | (w & 0x3Fu);
    }
    if (!t) sidCap.firstUs = now - late;
    sidCap.lastUs = now - late;
    t++;
    if (t == sidCap.mark) { sidCap.markHash = sidCap.hash; sidCap.markUs = now - late; }
  }
  __dmb();
  sidCap.tail = t;
}

// emulator.cpp's I/O writes to $D4xx-$D7xx (through vicFeed.cpp's d6Write). With the 80 columns on (ioWriteOr[6]
// set: $D6xx is their VDC's) nothing is captured; else $D6xx is the SID's mirror (and the copper's $D6DC-$D6DF, no SID registers).
static inline __attribute__((always_inline)) void pageBody(uint16_t addr, uint8_t val) {
  const bool d6 = (addr >> 8) == 0xD6;
  if (sidOn && !ioWriteOr[6]) hookBody(addr, val);
  if (d6) d6WriteAll(addr, val);
}
// Each CPU's overlay has its copy, both at one address (section_copy_to_ram_text.incl): the names below are the booted CPU's.
__attribute__((section(".ovl6510_sid.drain"), noinline))        void sidDrainRam() { drainBody(sidPage); }
__attribute__((section(".ovl65816_sid.drain"), noinline, used)) void sidDrain816() { drainBody(sidPage816); }
__attribute__((section(".ovl6510_sid.page"), noinline))         void sidPage(uint16_t a, uint8_t v) { pageBody(a, v); }
__attribute__((section(".ovl65816_sid.page"), noinline, used))  void sidPage816(uint16_t a, uint8_t v) { pageBody(a, v); }

// Core 1 (the console), so not at the same time as the drain; the hook is off meanwhile. It may be in the middle of one
// call: a few us is plenty for it to end.
static void setHook(bool on) {
  if (on) d6Write = sidPage;           // (left when it's turned off: it then does nothing, or the VDC's)
  sidOn = on;
  __dmb();
}
static void clear(uint32_t mark) {
  setHook(false);
  busy_wait_us(10);
  memset(&sidCap, 0, sizeof sidCap);
  sidCap.hash = FNV_BASIS;
  sidCap.mark = mark;
}

// The C64's RAM as the CPU sees it (emulator.cpp's copy). A window is chosen by its hash (1 in 32), wherever it is.
extern uint8_t ram[];
static void scan(uint32_t from) {
  constexpr uint32_t WINDOW = 32u;
  uint32_t out = 1u;
  for (uint32_t i = 0; i < WINDOW; i++) out *= FNV_PRIME;
  uint32_t h = 0, n = 0, end = from + 0x2000u + WINDOW - 1u;
  if (end > 0x10000u) end = 0x10000u;
  uint8_t w[WINDOW];                                // (the program may write to it meanwhile: the bytes hashed, kept)
  for (uint32_t i = from; i < end; i++) {
    const uint32_t k = i - from;
    const uint8_t c = ram[i];
    h = h * FNV_PRIME + c + 1u;
    if (k >= WINDOW) h -= (w[k % WINDOW] + 1u) * out;
    w[k % WINDOW] = c;
    if (k < WINDOW - 1u || (h * 0x9E3779B1u >> 16 & 31u)) continue;
    uint32_t seen[8] = {}, different = 0;
    for (uint32_t j = 0; j < WINDOW; j++) {
      uint32_t& s = seen[w[j] >> 5];
      const uint32_t b = 1u << (w[j] & 31u);
      if (!(s & b)) { s |= b; different++; }
    }
    if (different < 8u) continue;
    printf(n % 12u ? "%08lX" : n ? "\nH %08lX" : "H %08lX", (unsigned long)h);
    n++;
  }
  printf("%sOK sid scan %04lX %lu\n", n ? "\n" : "", (unsigned long)from, (unsigned long)n);
}

void sidCaptureStart() { clear(0); setHook(true); }

bool sidCommand(const char* cmd, const char* arg) {
  if (strcasecmp(cmd, "sid")) return false;
  if (settings.bootMode != BOOT_VIRTUAL_6510 && settings.bootMode != BOOT_VIRTUAL_65816) {
    printf("ERR sid: the 6510 and 65816 modes only\n");   // (the queue's place is another overlay's or unused)
    return true;
  }
  if (settings.col80 || ioWriteOr[6]) {
    setHook(false);
    printf("ERR sid: not with the 80 column mode (!w80 boot off, !save)\n");
    return true;
  }
  if (!strncasecmp(arg, "scan ", 5)) { scan(strtoul(arg + 5, nullptr, 16) & 0xFFFFu); return true; }
  const bool on = !strncasecmp(arg, "on", 2);
  if (on || !strncasecmp(arg, "clear", 5)) {
    clear(strtoul(arg + (on ? 2 : 5), nullptr, 10));
    setHook(true);
    printf("OK sid on, cleared\n");
    return true;
  }
  if (!strncasecmp(arg, "stream", 6)) {
    if (midiOnSerial()) { printf("ERR sid stream: the serial port is the MIDI's (!midi off, !save)\n"); return true; }
    const uint32_t baud = strtoul(arg + 6, nullptr, 10);
    clear(0);
    if (baud >= 9600u && baud <= 3000000u) {
      printf("OK sid stream, %lu baud\n", (unsigned long)baud);
      uart_tx_wait_blocking(uart0);
      uart_set_baudrate(uart0, baud);
    } else printf("OK sid stream\n");
    sidCap.stream = baud ? baud : 1u;
    setHook(true);
    return true;
  }
  if (!strcasecmp(arg, "off")) {
    if (sidOn && sidCap.stream > 1u) { uart_tx_wait_blocking(uart0); uart_set_baudrate(uart0, PICO_DEFAULT_UART_BAUD_RATE); }
    sidCap.stream = 0;
    if (midiCurrent() != MIDI_SID_DRUMS) setHook(false);   // (the SID drums need it)
    printf("OK sid off\n");
    return true;
  }
  if (!sidOn) { printf("OK sid off\n"); return true; }
  if (!strncasecmp(arg, "ring", 4)) {
    // The last N events, oldest first: +us since the one before, register, value.
    uint32_t n = strtoul(arg + 4, nullptr, 10);
    const uint32_t head = sidCap.head;
    if (!n || n > SID_RING) n = SID_RING;
    if (n > head) n = head;
    uint32_t last = n ? sidCap.ring[(head - n) % SID_RING] >> 13 : 0;
    for (uint32_t i = head - n; i != head; i++) {
      const uint32_t e = sidCap.ring[i % SID_RING];
      printf("+%lu %02lX=%02lX\n", (unsigned long)(((e >> 13) - last) & 0x7FFFFu), (unsigned long)(e >> 8 & 0x1Fu),
             (unsigned long)(e & 0xFFu));
      last = e >> 13;
    }
    printf("OK sid ring %lu\n", (unsigned long)n);
    return true;
  }
  printf("OK sid on writes %lu lost %lu hash %08lX us %lu mark %lu hash %08lX us %lu depth %lu late %lu\n",
         (unsigned long)sidCap.tail, (unsigned long)sidCap.lost, (unsigned long)sidCap.hash,
         (unsigned long)(sidCap.lastUs - sidCap.firstUs), (unsigned long)sidCap.mark, (unsigned long)sidCap.markHash,
         (unsigned long)(sidCap.mark && sidCap.tail >= sidCap.mark ? sidCap.markUs - sidCap.firstUs : 0),
         (unsigned long)sidCap.maxDepth, (unsigned long)sidCap.maxLateUs);
  return true;
}
