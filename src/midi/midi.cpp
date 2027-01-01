// SPDX-License-Identifier: GPL-3.0-or-later
// The board's side of MIDI (midi.h): the serial port, the interrupts, boot and the console command.
//
// All of this file is in flash, but the code that runs with the C64's program (section .midihot) is copied to SRAM at
// boot, to the cart's memory (cartSram: free, as no bank switched cart can be attached with MIDI; the 80 columns only
// use its top 16KB, as with EasyFlash). So it takes no room in the full, frozen SRAM layout, and a bus cycle never
// waits for the flash. The copy works because that code calls nothing outside itself: tools/midicheck.py checks it.
//
//   cartSram 0x0000  the code (SID_DRUMS_OFFSET at most): .midihot, or with the SwiftLink .slhot
//            0x3620  SidDrums (sidDrums.h), SidLearn (sidLearn.h), with MIDI_SID_DRUMS
//            0xB000  MidiState
//            0xB220  MidiPortState (midiUsb.h): which UART, and USB's packets (the SwiftLink's bytes)
//            0xB6E0  DrumCheck (drumCheck.h), and when the music began (lastTune.h)
//            0xB6F0  SidMute (sidMute.h), with the SID drums
//            0xBD40  SidOut, the serial port's bytes
//            0xBD88  SidMemory (sidMemory.h); 0xBEC0 the code that writes the flash for it; 0xC000-0xF3FF the tunes it has put aside (the 80 columns', while they show)
//
// The UART's FIFOs are off: its one byte transmit buffer in front of the shifter is then just what the 6850 has.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "pico/stdlib.h"
#include "pico/stdio_uart.h"
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/irq.h"
#include "hardware/uart.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/timer.h"
#include "hardware/structs/xip_ctrl.h"
#include "pico/multicore.h"
#include "interface/PicoHardware.h"
#include "util/logging.h"
#include "cart.h"
#include "romConfig.h"
#include "settings.h"
#include "hardware/structs/resets.h"
#include "midi/midi.h"
#include "midi/midiUsb.h"
#include "midi/usbHost.h"
#include "esp/espInstall.h"
#include "sidCapture.h"
#include "tusb.h"

extern uint8_t cartSram[];                 // cart.cpp
extern uint8_t ram[];                      // emulator.cpp: the C64's RAM
extern bool REU_ENABLED;                   // main_active.cpp
extern volatile bool reuDMAActive;         // REU/reu.cpp

#define MIDI_BAUD 31250u
#define MIDI_TX_PIN PICO_DEFAULT_UART_TX_PIN
#define MIDI_RX_PIN PICO_DEFAULT_UART_RX_PIN
#define MIDI_LINE_PINS ((1u << _IRQ) | (1u << _NMI))

// The two pins are SIO outputs preset to 0 while MIDI is on (the PIOs and the CPU still read them): pulled LOW, or let
// go for the C64's pull-ups.
MIDI_INLINE void hwLines(uint8_t m) {
  const uint32_t low = ((m & MIDI_INT_IRQ) ? 1u << _IRQ : 0) | ((m & MIDI_INT_NMI) ? 1u << _NMI : 0);
  sio_hw->gpio_oe_clr = MIDI_LINE_PINS & ~low;
  sio_hw->gpio_oe_set = low;
}
// TIMER1's alarms (nothing else uses that timer) fire when its time is equal: one in the past would take 71 minutes.
MIDI_INLINE void hwAlarm(int n, uint32_t at) {
  const uint32_t now = timer1_hw->timerawl;
  timer1_hw->alarm[n] = (int32_t)(at - now) < 3 ? now + 3u : at;
}
MIDI_INLINE MidiPortState* port() { return (MidiPortState*)(cartSram + MIDI_PORT_STATE_OFFSET); }
#define MIDI_HW_TXFULL()    ((port()->uart->fr & UART_UARTFR_TXFF_BITS) != 0)
#define MIDI_HW_TX(b)       (port()->uart->dr = (b))
#define MIDI_HW_LINES(m)    hwLines(m)
#define MIDI_HW_NOW()       (timer1_hw->timerawl)
#define MIDI_HW_ALARM(n, t) hwAlarm((n), (t))
#define MIDI_HW_BARRIER()   __dmb()
#define MIDI_HW_SERIAL_ROOM()  (!port()->open || port()->head - port()->tail < sizeof port()->queue)
#define MIDI_HW_SERIAL_SEND(b) serialSend(b)
// The SwiftLink (core 0): a byte for the pump, which core 1 must ask TinyUSB for (its queue isn't for two cores).
MIDI_INLINE void serialSend(uint8_t b) {
  MidiPortState* const p = port();
  if (!p->open) return;                    // nobody there
  const uint32_t h = p->head;
  ((volatile uint8_t*)p->queue)[h % sizeof p->queue] = b;
  __dmb();
  p->head = h + 1u;
  hwAlarm(2, timer1_hw->timerawl);         // (SL_ALARM_SEND)
}
// In the copied code (below). short_call: relative branches, not -mlong-calls' absolute addresses.
#define MIDI_FUNC static __attribute__((section(".midihot"), noinline, short_call))

#include "midi/midi_model.h"
// The SwiftLink's, copied in place of the others' (there isn't room for both)
#define SL_FUNC static __attribute__((section(".slhot"), noinline, short_call))
#include "midi/acia6551.h"

#define SID_DRUMS_OFFSET 0x3620u           // the code's room too: tools/midicheck.py, ld/section_copy_to_ram_rodata.incl
#define SID_FUNC static __attribute__((section(".midihot"), noinline, short_call))
MIDI_FUNC void sidSend(uint32_t status, uint32_t note, uint32_t velocity);
#define SID_SEND(st, n, v) sidSend((st), (n), (v))
#define SID_NOW()          (timer_hw->timerawl)          // the capture's clock
#define SID_BARRIER()      __dmb()
#define SID_MUTE_STATE()   ((SidMute*)(cartSram + SID_MUTE_OFFSET))
#include "midi/sidDrums.h"
#include "midi/sidMaps.h"
extern void sidPage(uint16_t, uint8_t);     // sidCapture.cpp
#include "vicFeed.h"                        // d6Write, ioWriteOr
#define SID_OUT_OFFSET 0xBD40u
struct SidOut { uint32_t head, tail; uint8_t bytes[64]; };   // the serial port's, after SidLearn
static_assert(offsetof(SidMute, arm) == 0 && offsetof(SidMute, entry) == 32 && offsetof(SidMute, ask) == 48, "midi.h's SID_MUTE_ARM, SID_MUTE_ENTRY");
static_assert(SID_QUEUE == SID_RING, "the capture's queue");
// What it learned, kept (sidMemory.h)
#define SID_LOCK()       save_and_disable_interrupts()
#define SID_UNLOCK(x)    restore_interrupts(x)
#define SID_SLOT(i)      ((const SidKept*)(XIP_NOCACHE_NOALLOC_BASE + SIDKEPT_FLASH_OFFSET + (i) * SID_SLOT_SIZE))
#include "midi/sidMemory.h"
#include "midi/drumCheck.h"
#include "midi/lastTune.h"
#include "hardware/structs/powman.h"
#define DRUM_CHECK_OFFSET 0xB6E0u
#define SID_MEMORY_OFFSET 0xBD88u
#define SID_FLASH_OFFSET 0xBEC0u           // sidFlash()'s copy
#define SID_FLASH_ROOM 0x140u              // (tools/midicheck.py)
#define SID_ASIDE_OFFSET 0xC000u
#define SID_ASIDE_ROOM 0x3400u             // (whole pages of it are written to flash: up to 255 bytes after it are read)
static_assert(SID_OUT_OFFSET + sizeof(SidOut) <= SID_MEMORY_OFFSET && SID_MEMORY_OFFSET + sizeof(SidMemory) <= SID_FLASH_OFFSET && SID_FLASH_OFFSET + SID_FLASH_ROOM <= SID_ASIDE_OFFSET && SID_ASIDE_OFFSET + SID_ASIDE_ROOM + 0x100u <= 0x10000u, "SidMemory's room");
static_assert(SIDKEPT_FLASH_OFFSET + SID_SLOTS * SID_SLOT_SIZE <= PICO_FLASH_SIZE_BYTES - 0x10000u && SID_SLOT_SIZE % FLASH_SECTOR_SIZE == 0, "its flash");

static_assert(offsetof(MidiState, ioRead) == offsetof(MidiEntry, ioRead) &&
              offsetof(MidiState, ioWrite) == offsetof(MidiEntry, ioWrite), "cart.cpp's view of MidiState");
static_assert(SID_DRUMS_OFFSET + sizeof(SidDrums) + sizeof(SidLearn) <= MIDI_STATE_OFFSET &&
              MIDI_STATE_OFFSET + sizeof(MidiState) <= MIDI_PORT_STATE_OFFSET &&
              MIDI_PORT_STATE_OFFSET + sizeof(MidiPortState) <= DRUM_CHECK_OFFSET && DRUM_CHECK_OFFSET + sizeof(DrumCheck) + 4u <= SID_MUTE_OFFSET &&
              SID_MUTE_OFFSET + sizeof(SidMute) <= SID_OUT_OFFSET && SID_OUT_OFFSET + sizeof(SidOut) <= 0xC000, "below the 80 columns' memory");

MIDI_INLINE SidDrums* sidDrums() { return (SidDrums*)(cartSram + SID_DRUMS_OFFSET); }
MIDI_INLINE SidMute* sidMute() { return SID_MUTE_STATE(); }
MIDI_INLINE SidOut* sidOut() { return (SidOut*)(cartSram + SID_OUT_OFFSET); }
MIDI_INLINE SidMemory* sidMemory() { return (SidMemory*)(cartSram + SID_MEMORY_OFFSET); }
MIDI_INLINE DrumCheck* drumCheck() { return (DrumCheck*)(cartSram + DRUM_CHECK_OFFSET); }
MIDI_INLINE uint32_t* musicSince() { return (uint32_t*)(drumCheck() + 1); }
MIDI_INLINE MidiState* state() { return (MidiState*)(cartSram + MIDI_STATE_OFFSET); }

// ---- the code that is copied to SRAM ----
#define MIDI_HOT __attribute__((section(".midihot"), noinline, used))
extern "C" const uint8_t __midi_hot_start__[], __midi_hot_end__[];   // ld/section_copy_to_ram_rodata.incl

// Asks for the USB pump in core 1's next tud_task(). (Again after a while: the event was lost if TinyUSB's queue was full.)
MIDI_FUNC void usbKick(MidiPortState* p) {
  const uint32_t now = MIDI_HW_NOW();
  if (p->kicked && now - p->kickedAt < 20000u) return;
  p->kicked = 1;
  p->kickedAt = now;
  void (*const post)(dcd_event_t const*, bool) = &dcd_event_handler;   // SRAM code, by its address: this is a copy
  post(&p->kick, true);
}
MIDI_FUNC void usbPacket(MidiPortState* p, uint32_t w) {
  const uint32_t h = p->head;
  if (h - p->tail >= MIDI_USB_QUEUE) p->dropped = p->dropped + 1u;
  else {
    p->queue[h % MIDI_USB_QUEUE] = w;
    __dmb();
    p->head = h + 1u;
  }
  usbKick(p);
}
// A byte the program sent, into USB MIDI packets: a code index number, then a whole message or 3 bytes of a SysEx.
MIDI_FUNC void usbSent(MidiPortState* p, uint32_t b) {
  if (b >= 0xF8u) { usbPacket(p, 0x0Fu | b << 8); return; }       // clock, start, stop: between any others
  if (b == 0xF7u) {
    if (p->sysex) {
      const uint32_t n = p->have;
      uint32_t w = 5u + n;
      if (n > 0) w |= (uint32_t)p->msg[0] << 8;
      if (n > 1) w |= (uint32_t)p->msg[1] << 16;
      usbPacket(p, w | b << (8u + 8u * n));
    }
    p->sysex = 0; p->status = 0; p->have = 0;
    return;
  }
  if (b & 0x80u) {
    p->sysex = b == 0xF0u;
    p->have = 0;
    p->status = 0;
    if (b == 0xF0u) { p->msg[0] = (uint8_t)b; p->have = 1; return; }
    if (b == 0xF6u) { usbPacket(p, 0x05u | b << 8); return; }     // tune request
    if (b == 0xF4u || b == 0xF5u) return;                         // undefined
    p->status = (uint8_t)b;
    p->need = (b & 0xE0u) == 0xC0u || b == 0xF1u || b == 0xF3u ? 1 : 2;
    return;
  }
  if (p->sysex) {
    p->msg[p->have] = (uint8_t)b;
    p->have = (uint8_t)(p->have + 1);
    if (p->have < 3) return;
    p->have = 0;
    usbPacket(p, 0x04u | (uint32_t)p->msg[0] << 8 | (uint32_t)p->msg[1] << 16 | b << 24);
    return;
  }
  if (!p->status) return;                                         // data with no message to go with
  if (p->need == 2 && !p->have) { p->msg[0] = (uint8_t)b; p->have = 1; return; }
  const uint32_t st = p->status, cin = st < 0xF0u ? st >> 4 : p->need == 1 ? 2u : 3u;
  usbPacket(p, cin | st << 8 | (p->need == 1 ? b << 16 : (uint32_t)p->msg[0] << 16 | b << 24));
  p->have = 0;                                                    // (the status stays: running status)
  if (st >= 0xF0u) p->status = 0;
}

// The SID drums' notes: USB packets, or the serial port's bytes (it takes 32 at once with its FIFO: hotSidIrq()).
MIDI_FUNC void sidSend(uint32_t status, uint32_t note, uint32_t velocity) {
  MidiPortState* const p = port();
  if (p->usb) { usbPacket(p, status >> 4 | status << 8 | note << 16 | velocity << 24); return; }
  SidOut* const o = sidOut();
  if (o->head - o->tail > sizeof o->bytes - 3u) { p->dropped = p->dropped + 1u; return; }
  o->bytes[o->head++ % sizeof o->bytes] = (uint8_t)status;
  o->bytes[o->head++ % sizeof o->bytes] = (uint8_t)note;
  o->bytes[o->head++ % sizeof o->bytes] = (uint8_t)velocity;
}
// TIMER1's alarm 3 (core 1): the SID writes since the last time, or a little of the search for the tune.
MIDI_HOT static void hotSidIrq() {
  timer1_hw->intr = 8u;
  SidDrums* const s = sidDrums();
  const uint32_t t0 = MIDI_HW_NOW(), next = sidPoll(s, sidCap.ring, &sidCap.head, ram);
  SidOut* const o = sidOut();
  while (o->tail != o->head && !MIDI_HW_TXFULL()) MIDI_HW_TX(o->bytes[o->tail++ % sizeof o->bytes]);
  // The mute on or off. (Here, as others set d6Write, and the capture can end: then the drums are the SID's again.)
  SidMute* const m = sidMute();
  if (m->on && sidOn && !ioWriteOr[6]) {
    if (d6Write == &sidPage) {
      if (!(ioWriteOr[4] & 0x80u)) sidMuteStart(m, s->r);
      __dmb();
      d6Write = m->page;
      ioWriteOr[4] = 0x80u;
    }
  } else if (ioWriteOr[4] & 0x80u) {
    ioWriteOr[4] = 0;
    if (d6Write == m->page) d6Write = &sidPage;
  }
  const uint32_t t1 = MIDI_HW_NOW();
  if (t1 - t0 > s->maxUs) s->maxUs = t1 - t0;
  hwAlarm(3, t1 + next);
}

MIDI_HOT static uint8_t hotIORead(uint16_t addr) { return midiIORead(state(), addr); }
MIDI_HOT static void hotIOWrite(uint16_t addr, uint8_t v) {
  midiIOWrite(state(), addr, v);
  // USB waits for room in the ring: the program may have just emptied it by a reset, not by reading (core 1 looks).
  if (port()->usb && !port()->armed) MIDI_HW_ALARM(0, MIDI_HW_NOW());
}
MIDI_HOT static void hotInject(uint8_t b) { midiReceived(state(), b); }

MIDI_HOT static void hotUartIrq() {
  MidiState* const s = state();
  MidiPortState* const p = port();
  uart_hw_t* const u = p->uart;
  u->icr = 0x7FFu;                         // first: a byte that comes from here on raises it again
  while (!(u->fr & UART_UARTFR_RXFE_BITS)) {
    const uint32_t d = u->dr;
    if (d & UART_UARTDR_OE_BITS) s->overruns = s->overruns + 1;       // we were more than a byte (320us) late
    if (d & (UART_UARTDR_FE_BITS | UART_UARTDR_BE_BITS)) s->badFrames = s->badFrames + 1;   // a break, noise
    else if (p->usb) usbSent(p, d & 0xFFu);                           // the program's own byte, its time on the wire over
    else midiReceived(s, (uint8_t)d);
  }
  midiSent(s);
}
MIDI_HOT static void hotTimerIrq() {
  const uint32_t due = timer1_hw->ints & 15u;
  timer1_hw->intr = due;
  for (int n = 0; n < 4; n++) if (due & (1u << n)) midiAlarm(state(), n);
  if ((due & 1u) && port()->usb && !port()->armed) usbKick(port());

}


// The SwiftLink's (its own usbKick(): nothing of the above is there with it)
#define SL_HOT __attribute__((section(".slhot"), noinline, used))
extern "C" const uint8_t __sl_hot_start__[], __sl_hot_end__[];
SL_HOT static uint8_t slIORead(uint16_t addr) { return slRead(state(), addr); }
SL_HOT static void slIOWrite(uint16_t addr, uint8_t v) {
  slWrite(state(), addr, v);
  if (addr == 0xDE03 && !port()->usb) hwAlarm(2, timer1_hw->timerawl);     // the UART's new rate: core 1's
}
SL_HOT static void slInject(uint8_t b) { slReceived(state(), b); }
// On the UART header (core 1): the program's rate, and its bytes out. With the FIFOs: 32 bytes each way, 8ms at 38400.
// It has no RTS: the program or the modem asks for a pause with XON/XOFF. What comes then waits in the ring (255 bytes).
SL_FUNC void slUart(MidiPortState* p, const MidiState* s) {
  uart_hw_t* const u = p->uart;
  const uint8_t rate = s->sl.ctrl & 15u;
  if (rate != p->rate) {
    p->rate = rate;
    const uint32_t div = ((const uint32_t*)p->outBuf)[rate], cr = u->cr;
    u->cr = cr & ~UART_UARTCR_UARTEN_BITS;
    u->ibrd = div >> 7;
    u->fbrd = (div & 0x7Fu) >> 1;
    u->lcr_h = u->lcr_h;                   // (writing it latches the divider)
    u->cr = cr;
  }
  uint32_t t = p->tail;
  while (t != p->head && !(u->fr & UART_UARTFR_TXFF_BITS)) u->dr = ((const volatile uint8_t*)p->queue)[t++ % sizeof p->queue];
  __dmb();
  p->tail = t;
  u->imsc = UART_UARTIMSC_RXIM_BITS | UART_UARTIMSC_RTIM_BITS | (t != p->head ? UART_UARTIMSC_TXIM_BITS : 0u);
}
SL_HOT static void slUartIrq() {
  MidiState* const s = state();
  uart_hw_t* const u = port()->uart;
  u->icr = 0x7FFu;
  while (!(u->fr & UART_UARTFR_RXFE_BITS)) {
    const uint32_t d = u->dr;
    if (d & UART_UARTDR_OE_BITS) s->overruns = s->overruns + 1;
    if (d & (UART_UARTDR_FE_BITS | UART_UARTDR_BE_BITS)) s->badFrames = s->badFrames + 1;   // (another rate, a modem's start)
    else slReceived(s, (uint8_t)d);
  }
  slUart(port(), s);
}
SL_HOT static void slTimerIrq() {
  const uint32_t due = timer1_hw->ints & 15u;
  timer1_hw->intr = due;
  MidiPortState* const p = port();
  for (int n = 0; n < 4; n++) if (due & (1u << n)) slAlarm(state(), n);
  if (!p->usb) { if (due & 4u) slUart(p, state()); return; }
  const uint32_t now = MIDI_HW_NOW();
  // Bytes to go (alarm SL_ALARM_SEND), or room for the computer's next ones
  if (!(due & 4u) && p->armed) return;
  if (p->kicked && now - p->kickedAt < 20000u) return;
  p->kicked = 1;
  p->kickedAt = now;
  void (*const post)(dcd_event_t const*, bool) = &dcd_event_handler;
  post(&p->kick, true);
}

// The mute (sidMute.h), on core 0: from emulator.cpp's writeToC64(), and in place of sidPage() after the bus write.
// sidMuteAsk() in assembler: the 65816 at 1MHz has time for this, but not for ~4 clocks more, a second load or what the
// compiler makes of it (a cycle late: tests/C64/timing/sidmute.s).
MIDI_HOT static __attribute__((naked)) uint8_t hotSidMute(uint32_t, uint32_t, const void*) {   // r0 address, r1 value, r2 ask
  __asm volatile(
    "bfi   r2, r0, #3, #5\n"           // &ask[addr & 31]
    "lsrs  r0, r1, #4\n"
    "ldrd  r2, r3, [r2]\n"             // other, keep
    "bfi   r0, r1, #4, #1\n"           // sidMuteBit()
    "lsrs  r2, r0\n"
    "lsls  r2, r2, #31\n"
    "it    pl\n"
    "movpl r3, r1\n"                   // as written
    "and.w r0, r1, r3\n"
    "bx    lr\n");
}
static_assert(sizeof(SidAsk) == 8 && offsetof(SidAsk, keep) == 4, "hotSidMute()");
MIDI_HOT static void hotSidPage(uint16_t addr, uint8_t val) {
  sidMuteWrote(sidMute(), addr & 31u, val);
  void (*const page)(uint16_t, uint8_t) = &sidPage;               // SRAM code, by its address: this is a copy
  page(addr, val);
}

template <typename F> static F inSram(F f) {   // where the copy of a hot function is
  const uintptr_t a = (uintptr_t)f, sl = (uintptr_t)__sl_hot_start__;
  return (F)(a - (a >= sl && a < (uintptr_t)__sl_hot_end__ ? sl : (uintptr_t)__midi_hot_start__) + (uintptr_t)cartSram);
}

// ---- the interfaces ----
static const MidiInterfaceInfo INTERFACES[MIDI_COUNT] = {
  { "off", "Off", "Off", "Off", 0xDE, 0, 0, 0, 0, 0, 0,
    { "", "", "", "" } },
  { "sequential", "Sequential", "DIN: Sequential", "USB: Sequential", 0xDE, 0x00, 0x02, 0x01, 0x03, MIDI_INT_IRQ, 0,
    { "$DE00-$DE03  IRQ", "Sequential Circuits 242, Model 64,", "Geerdes, Dr.T's Model T",
      "Dr.T's KCS, Algorithmic Composer" } },
  { "passport", "Passport/Syntech", "DIN: Passport/Syntech", "USB: Passport/Syntech", 0xDE, 0x08, 0x08, 0x09, 0x09, MIDI_INT_IRQ, MIDI_CHIP_6840,
    { "$DE08-$DE09  IRQ  6840 $DE00-$DE07", "Passport, Syntech, Sentech, Sonus,", "Music Data",
      "MIDI/4, MasterTracks, Studio I" } },
  { "datel", "Datel/Siel/JMS", "DIN: Datel/Siel/JMS", "USB: Datel/Siel/JMS", 0xDE, 0x04, 0x06, 0x05, 0x07, MIDI_INT_IRQ, 0,
    { "$DE04-$DE07  IRQ", "Datel, Siel, Jellinghaus JMS, C-Lab,", "Steinberg",
      "Pro-16, SuperTrack, Cynthcart" } },
  { "namesoft", "Namesoft", "DIN: Namesoft", "USB: Namesoft", 0xDE, 0x00, 0x02, 0x01, 0x03, MIDI_INT_NMI, 0,
    { "$DE00-$DE03  NMI", "Namesoft", "As Sequential, but its interrupt is", "an NMI" } },
  { "maplin", "Maplin", "DIN: Maplin", "USB: Maplin", 0xDF, 0x00, 0x00, 0x01, 0x01, MIDI_INT_IRQ, 0,
    { "$DF00-$DF01  IRQ", "Maplin DIY kit", "The REU is off with it (it is at", "$DF00 too)" } },
  { "moog", "Moog Song Producer", "DIN: Moog Song Producer", "USB: Moog Song Producer", 0xDE, 0x00, 0x00, 0x01, 0x01, MIDI_INT_IRQ, MIDI_CHIP_MOOG,
    { "$DE00-$DE07  IRQ", "MIDI IN and output W. Nothing comes", "out of X, Y, Z and the drum triggers",
      "Experimental" } },
  { "kerberos", "Kerberos", "DIN: Kerberos", "USB: Kerberos", 0xDE, 0x00, 0x02, 0x01, 0x03, MIDI_INT_IRQ, MIDI_CHIP_KERBEROS,
    { "$DE39/$DE3A choose the address, IRQ,", "NMI. As Sequential until then.", "Its MIDI only, not its flash and RAM",
      "" } },
  { "siddrums", "SID drums (no cartridge)", "DIN: SID drums", "USB: SID drums", 0xDE, 0, 0, 0, 0, 0, 0,
    { "The music's drums on channel 10", "", "", "" } },
  { "swiftlink", "SwiftLink (modem)", "RX/TX: SwiftLink", "USB: SwiftLink", 0xDE, 0, 0, 0, 0, MIDI_INT_NMI, MIDI_CHIP_6551,
    { "$DE00-$DE03  NMI. Not MIDI: a serial", "port for a modem, up to 38400 baud:", "a WiFi modem on RX/TX, or the USB-C",
      "to a computer (tools/swiftlink.py)" } },
};

const MidiInterfaceInfo& midiInterface(uint8_t id) { return INTERFACES[id < MIDI_COUNT ? id : MIDI_OFF]; }

int midiFind(const char* name) {
  for (int i = 0; i < MIDI_COUNT; i++) if (!strcasecmp(name, INTERFACES[i].name)) return i;
  return -1;
}

// ---- boot ----
static bool wanted(const ChimeraSettings& s) {
  return s.midi > MIDI_OFF && s.midi < MIDI_COUNT && s.midiPort > MIDI_PORT_OFF && s.midiPort < MIDI_PORT_COUNT &&
         (s.bootMode == BOOT_VIRTUAL_6510 || s.bootMode == BOOT_VIRTUAL_65816) &&
         !(s.midi == MIDI_SID_DRUMS && s.col80) &&                         // (nothing is captured with them)
         !(s.midi == MIDI_SWIFTLINK && s.midiPort == MIDI_PORT_HOST);      // (no modem there)
}
bool midiWanted() { return wanted(settings); }

static bool coreOneAnswers(const ChimeraSettings& s) { return s.bootMode == BOOT_VIRTUAL_6510 || s.bootMode == BOOT_VIRTUAL_65816; }
static bool onSerial(const ChimeraSettings& s) { return wanted(s) && s.midiPort == MIDI_PORT_SERIAL; }
static UsbKind onUsb(const ChimeraSettings& s) {
  return !wanted(s) || s.midiPort != MIDI_PORT_USB ? USB_PLAIN : s.midi == MIDI_SWIFTLINK ? USB_WITH_SERIAL : USB_WITH_MIDI;
}

void midiConsoleUpdate() {
  stdio_set_driver_enabled(&stdio_uart, !onSerial(settings));
  if (midiUsbUpdate(onUsb(settings))) midiUsbReconnect();
  if (!coreOneAnswers(settings)) midiUsbJoin();          // (settings that weren't valid after all: midiConsoleEarly())
}
// The menu was off the bus (nothing answers USB there: tud_task() is core 1's, later): on again, as a new device if changed.
void midiAfterMenu() {
  stdio_set_driver_enabled(&stdio_uart, !onSerial(settings));
  midiUsbUpdate(onUsb(settings));
  if (onSerial(settings) && settings.midi == MIDI_SWIFTLINK) espAfterMenu();
  midiUsbJoin();
}

// Before settingsLoad() (which logs): straight from the flash; it checks them properly, and boot.cpp calls
// midiConsoleUpdate() after it.
static const ChimeraSettings* flashSettings() {
  if (!romAreaUsable()) return nullptr;
  const ChimeraSettings* const f = (const ChimeraSettings*)(XIP_BASE + SETTINGS_FLASH_OFFSET);
  return f->magic == SETTINGS_MAGIC && f->version == SETTINGS_VERSION ? f : nullptr;
}
extern "C" bool __real_stdio_init_all();
bool midiStdioInit() {
  const ChimeraSettings* const f = flashSettings();
  midiUsbEarly(f ? onUsb(*f) : USB_PLAIN);
  espEarly(f && onSerial(*f) && f->midi == MIDI_SWIFTLINK);
  return __real_stdio_init_all();
}
void midiConsoleEarly() {
  const ChimeraSettings* const f = flashSettings();
  if (f && onSerial(*f)) stdio_set_driver_enabled(&stdio_uart, false);
  // Off the bus until core 1 answers USB (midiCore1Start()), 2 seconds from now: a computer that gets no answer resets the
  // bus again and again, and 16 of those fill TinyUSB's queue. With a debugger attached its assertion then stops both
  // cores: a blank screen with a white border. Within milliseconds of joining: the computer hasn't noticed us yet.
  if (f && coreOneAnswers(*f)) midiUsbLeave();
}

// 31250 baud, 8N1, no FIFOs. (Registers: the SDK's functions would be new code in the frozen SRAM layout.)
// USB: UART1, its output to its own input in the chip, on no pin.
// The SID drums on the serial port: with the FIFOs, as no chip's buffer has to be like it.
static void uartStart(bool usb, bool fifo) {
  uart_hw_t* const u = usb ? uart1_hw : uart0_hw;
  port()->uart = u;
  if (usb) {
    hw_set_bits(&resets_hw->reset, RESETS_RESET_UART1_BITS);
    hw_clear_bits(&resets_hw->reset, RESETS_RESET_UART1_BITS);
    while (!(resets_hw->reset_done & RESETS_RESET_DONE_UART1_BITS)) tight_loop_contents();
  }
  while (u->fr & UART_UARTFR_BUSY_BITS) tight_loop_contents();           // the console's last characters
  u->cr = 0;
  const uint32_t div = (8u * clock_get_hz(clk_peri) / MIDI_BAUD) + 1u;   // 1/128: rounded to the nearest 1/64
  u->ibrd = div >> 7;
  u->fbrd = (div & 0x7Fu) >> 1;
  u->lcr_h = 3u << UART_UARTLCR_H_WLEN_LSB | (fifo ? UART_UARTLCR_H_FEN_BITS : 0u);                      // (writing it latches the divider)
  u->dmacr = 0;
  u->imsc = 0;
  u->icr = 0x7FFu;
  u->cr = UART_UARTCR_UARTEN_BITS | UART_UARTCR_TXE_BITS | UART_UARTCR_RXE_BITS | (usb ? UART_UARTCR_LBE_BITS : 0u);
  while (!(u->fr & UART_UARTFR_RXFE_BITS)) (void)u->dr;
  if (!usb) gpio_set_pulls(MIDI_RX_PIN, true, false);                    // idle HIGH with nothing connected
}

// ---- the learned tunes in flash (sidMemory.h) ----
// The flash can only be written while nothing reads it or the PSRAM. This core: its interrupts off. The other one: held
// in the C64's reset (its loop is SRAM code), or stopped.
// Runs from cartSram, a copy (sidDrumsBoot()): the SDK's functions come back with the flash's clock too fast for our clk_sys,
// so not one instruction can come from flash before romFlashSafeTiming(). (It calls by absolute addresses, all in SRAM: midicheck.py)
// DATA: whole pages. Null: the slot's first page all 0 (bits only go to 0: no erase), from NONE.
typedef void (*SidFlash)(uint32_t at, const uint8_t* data, uint32_t length, const uint8_t* none);
static __attribute__((section(".text.sidFlash"), noinline, used, aligned(8))) void sidFlash(uint32_t at, const uint8_t* data, uint32_t length, const uint8_t* none) {
  const uint32_t ints = save_and_disable_interrupts();
  const uint32_t timing = qmi_hw->m[1].timing, rfmt = qmi_hw->m[1].rfmt, rcmd = qmi_hw->m[1].rcmd, wfmt = qmi_hw->m[1].wfmt, wcmd = qmi_hw->m[1].wcmd;
  const uint32_t writable = xip_ctrl_hw->ctrl & XIP_CTRL_WRITABLE_M1_BITS;
  if (data) {
    flash_range_erase(at, (length + FLASH_SECTOR_SIZE - 1u) & ~(FLASH_SECTOR_SIZE - 1u));
    // The first page last: until then there's no tune there (the power can go at any time)
    for (uint32_t i = (length + FLASH_PAGE_SIZE - 1u) & ~(FLASH_PAGE_SIZE - 1u); i; i -= FLASH_PAGE_SIZE) flash_range_program(at + i - FLASH_PAGE_SIZE, data + i - FLASH_PAGE_SIZE, FLASH_PAGE_SIZE);
  } else flash_range_program(at, none, FLASH_PAGE_SIZE);
  qmi_hw->m[1].timing = timing; qmi_hw->m[1].rfmt = rfmt; qmi_hw->m[1].rcmd = rcmd;
  qmi_hw->m[1].wfmt = wfmt; qmi_hw->m[1].wcmd = wcmd;
  hw_set_bits(&xip_ctrl_hw->ctrl, writable);
  romFlashSafeTiming();
  restore_interrupts(ints);
}
static void sidFlashWrite(uint32_t slot, const uint8_t* data, uint32_t length) {
  uint8_t none[FLASH_PAGE_SIZE] = {};
  ((SidFlash)((uintptr_t)(cartSram + SID_FLASH_OFFSET) | 1u))(SIDKEPT_FLASH_OFFSET + slot * SID_SLOT_SIZE, data, length, none);
}
// The options menu's (optionsMenu.h): core 1 doesn't run yet, and sidDrumsBoot() hasn't either.
static bool sidSlotInUse(uint32_t i) { return SID_SLOT(i)->magic == SID_KEPT_MAGIC; }   // (no sums: the menu has little time)
uint8_t midiMenuLearned() {
  uint8_t n = 0;
  if (romAreaUsable()) for (uint32_t i = 0; i < SID_SLOTS; i++) n = (uint8_t)(n + sidSlotInUse(i));
  return n;
}
void midiMenuForget() {
  if (!romAreaUsable()) return;
  alignas(8) uint8_t code[SID_FLASH_ROOM];  // (on the stack: a cartridge may be in cartSram by now)
  const uint8_t none[FLASH_PAGE_SIZE] = {};
  memcpy(code, (const void*)((uintptr_t)&sidFlash & ~1u), sizeof code);
  __dsb();
  __isb();
  for (uint32_t i = 0; i < SID_SLOTS; i++) if (sidSlotInUse(i)) ((SidFlash)((uintptr_t)code | 1u))(SIDKEPT_FLASH_OFFSET + i * SID_SLOT_SIZE, nullptr, 0, none);
  LOG("MIDI: the learned tunes are forgotten, %u left\n", midiMenuLearned());
}
static void sidMemoryWriteAll() {
  sidMemoryWrite(sidMemory(), cartSram + SID_ASIDE_OFFSET, SID_ASIDE_ROOM, &sidFlashWrite, [](uint32_t slot) { sidFlashWrite(slot, nullptr, 0); });
}
static bool sidMemoryAnything() {          // the tune that plays now too
  if (sidLearnOf(sidDrums())->on) sidPutAside(sidMemory(), sidLearnOf(sidDrums()), cartSram + SID_ASIDE_OFFSET, SID_ASIDE_ROOM, SID_NOW());
  return sidMemoryDue(sidMemory());
}
// The C64's RESET button, seen by core 1: the line is held LOW until the flash is written. Core 0 waits for it in
// doResetSwitchProcess() (emulator.cpp), after a REU transfer if there is one.
static void sidMemoryInReset() {
  if (!sidMemoryAnything()) return;
  sio_hw->gpio_clr = 1u << _RST;           // (an SIO pin since boot. Not assertResetLine(): it logs, not from an interrupt)
  sio_hw->gpio_oe_set = 1u << _RST;
  const uint32_t t0 = SID_NOW();
  while (SID_NOW() - t0 < 5000u || (reuDMAActive && SID_NOW() - t0 < 200000u)) tight_loop_contents();
  if (!reuDMAActive && !gpio_get(_RST)) sidMemoryWriteAll();
  sio_hw->gpio_oe_clr = 1u << _RST;
}
// The drum check's notes, by the hot code's sidSend(): hotSidIrq() can't come between.
static void drumCheckSend(uint32_t note, uint32_t velocity) {
  const uint32_t lock = SID_LOCK();
  ((void (*)(uint32_t, uint32_t, uint32_t))inSram(&sidSend))((velocity ? 0x90u : 0x80u) | SID_DRUM_CHANNEL, note, drumCheckVelocity(velocity, settings.drumCheckVolume));
  SID_UNLOCK(lock);
}
// TIMER1's alarm 2 on core 1, its lowest priority: hotSidIrq() can come between. In flash, as nothing waits for it.
static void lastTuneNote() {
  const SidDrums* const d = sidDrums();
  const uint32_t now = SID_NOW();
  if (!d->busy) { *musicSince() = now; return; }
  const uint32_t v = lastTuneNow(d, sidLearnOf(sidDrums()), sidMemory(), *musicSince(), ((const SidMapsHeader*)(XIP_BASE + SIDMAPS_FLASH_OFFSET))->crc32, now);
  if (v && powman_hw->scratch[LAST_TUNE_SCRATCH] != v) powman_hw->scratch[LAST_TUNE_SCRATCH] = v;
}
void midiMenuLastTune(char* t, unsigned size) { lastTuneText(t, size, powman_hw->scratch[LAST_TUNE_SCRATCH], (const uint8_t*)(XIP_BASE + SIDMAPS_FLASH_OFFSET)); }
static void sidMemoryIrq() {
  timer1_hw->intr = 4u;
  if (!gpio_get(_RST)) sidMemoryInReset();
  uint32_t next = 10000u;
  uint32_t check = 10000u;
  if (drumCheck()->phase && !ioWriteOr[6]) check = drumCheckStep(drumCheck(), port()->host ? usbHostListens() : !port()->usb || tud_mounted(), !sidDrums()->busy, SID_NOW(), &drumCheckSend);
  if (!ioWriteOr[6]) next = sidMemoryStep(sidMemory(), sidDrums(), ram, cartSram + SID_ASIDE_OFFSET, SID_ASIDE_ROOM, SID_NOW());
  if (!ioWriteOr[6]) lastTuneNote();
  hwAlarm(2, MIDI_HW_NOW() + (next < check ? next : check));
}
// picoReboot()'s first call, on core 0 (the menu, !save, !reset, BOOTSEL), wrapped by the linker (CMakeLists.txt): it is in
// flash, so nothing in the frozen SRAM layout changes. picoReboot() stops core 1 next: here already.
extern "C" __attribute__((long_call)) void __real__Z11vicFeedStopv();
extern "C" __attribute__((used)) void __wrap__Z11vicFeedStopv() {
  __real__Z11vicFeedStopv();
  if (midiCurrent() != MIDI_SID_DRUMS || !romAreaUsable()) return;
  multicore_reset_core1();
  if (sidMemoryAnything()) sidMemoryWriteAll();
}

static void sidDrumsBoot() {
  SidDrums* const s = sidDrums();
  memset(s, 0, sizeof *s + sizeof(SidLearn));
  memset(sidOut(), 0, sizeof(SidOut));
  sidLearnOf(s)->on = settings.sidUnknown == 1;
  s->noMaps = romAreaUsable() ? sidMapsLoad(s, (const uint8_t*)(XIP_BASE + SIDMAPS_FLASH_OFFSET), &romCrc32) : "the firmware is too big";
  if (s->noMaps) LOG("MIDI: SID drums: no drum maps: %s\n", s->noMaps);
  s->tune = SID_NO_TUNE;
  memset(drumCheck(), 0, sizeof(DrumCheck));
  *musicSince() = SID_NOW();
  drumCheck()->phase = settings.drumCheckOff ? 0u : 1u;
  SidMute* const m = sidMute();
  memset(m, 0, sizeof *m);
  m->entry = inSram(&hotSidMute);
  m->page = inSram(&hotSidPage);
  m->on = settings.sidDrumsOnly == 1;
  memcpy(cartSram + SID_FLASH_OFFSET, (const void*)((uintptr_t)&sidFlash & ~1u), SID_FLASH_ROOM);
  __dsb();
  __isb();
  if (romAreaUsable()) sidMemoryBoot(sidMemory());
  else memset(sidMemory(), 0, sizeof(SidMemory));
}

bool midiBoot() {
  midiUsbLeave();
  if (!midiWanted()) return false;
  const MidiInterfaceInfo& m = INTERFACES[settings.midi];
  const bool sl = settings.midi == MIDI_SWIFTLINK;
  const uint8_t* const hot = sl ? __sl_hot_start__ : __midi_hot_start__;
  const uint32_t size = (uint32_t)((sl ? __sl_hot_end__ : __midi_hot_end__) - hot);
  if (cartBanked) {
    stdio_set_driver_enabled(&stdio_uart, true);
    LOG("MIDI: off, the bank switched cartridge has its $DE00 and memory\n");
    return false;
  }
  if (m.page == 0xDF && REU_ENABLED) {
    LOG("MIDI: %s is at $DF00: REU disabled\n", m.name);
    REU_ENABLED = false;
  }

  if (size > SID_DRUMS_OFFSET || ((uintptr_t)cartSram & 7u)) {   // (tools/midicheck.py sees this at build time)
    stdio_set_driver_enabled(&stdio_uart, true);
    LOG("MIDI: off, its code doesn't fit\n");
    return false;
  }

  memcpy(cartSram, hot, size);
  MidiState* const s = state();
  memset(s, 0, sizeof *s);
  s->ioRead = inSram(sl ? &slIORead : &hotIORead);
  s->ioWrite = inSram(sl ? &slIOWrite : &hotIOWrite);
  s->id = settings.midi;
  s->page = m.page;
  s->rCtrl = m.rCtrl;
  s->rStat = m.rStat;
  s->rTx = m.rTx;
  s->rRx = m.rRx;
  s->ints = m.ints;
  s->chips = m.chips;
  MidiPortState* const p = port();
  memset(p, 0, sizeof *p);
  const bool usb = settings.midiPort != MIDI_PORT_SERIAL;
  p->usb = usb;
  p->host = settings.midiPort == MIDI_PORT_HOST;
  p->serial = sl;
  p->kick.event_id = USBD_EVENT_FUNC_CALL;
  p->kick.func_call.func = &midiUsbPump;
  const bool sid = settings.midi == MIDI_SID_DRUMS;
  uartStart(usb, (sid || sl) && !usb);                  // (first: the model looks at it)
  if (sl) slReset(s); else midiModelReset(s);
  if (sl && !usb) {
    const uint32_t clk = clock_get_hz(clk_peri);
    for (uint i = 0; i < 16; i++) {                     // as uartStart(); no slower than the divider goes
      const uint32_t div = (uint32_t)((uint64_t)clk * 8u * s->sl.periods[i] / 10000000u) + 1u;
      ((uint32_t*)p->outBuf)[i] = div < 0x7FFFFFu ? div : 0x7FFFFFu;
    }
    p->rate = 0xFF;                                     // none yet: slUart()
    p->uart->ifls = 2u << UART_UARTIFLS_TXIFLSEL_LSB;   // received: from 4 bytes on (or a pause); to go: half empty
    midiSerialOpen(true);                               // (it has no carrier line)
  }
  __dsb();
  __isb();

  timer1_hw->armed = 15u;                  // (writing 1s disarms)
  timer1_hw->intr = 15u;
  irq_set_exclusive_handler(usb ? UART1_IRQ : UART0_IRQ, inSram(sl ? &slUartIrq : &hotUartIrq));
  for (uint n = 0; n < 4; n++) irq_set_exclusive_handler(TIMER1_IRQ_0 + n, sid && n == 3 ? inSram(&hotSidIrq) : sid && n == 2 ? &sidMemoryIrq : inSram(sl ? &slTimerIrq : &hotTimerIrq));
  if (sid) sidDrumsBoot();
  else cartAttachMidi(m.page == 0xDF);     // $DE/$DF accesses come here from now on
  if (p->host) LOG("MIDI: %s, on the USB-C port, for keyboards and synths; no console on it\n", m.name);
  else if (usb) LOG("MIDI: %s, on the USB-C port\n", m.name);
  else if (sl) LOG("MIDI: %s, on GPIO %d (out) and %d (in); the console is on USB only\n", m.name, MIDI_TX_PIN, MIDI_RX_PIN);
  else LOG("MIDI: %s, 31250 baud on GPIO %d (out) and %d (in); the console is on USB only\n", m.name, MIDI_TX_PIN,
      MIDI_RX_PIN);
  return true;
}

// ---- running ----
// No variables of our own (.bss is full): MIDI is attached when its state is where a bank switched cart's banks would be.
// (The SID drums aren't attached: the C64 doesn't see them.)
bool midiActive() {
  if (state()->ioRead != inSram(&hotIORead) && state()->ioRead != inSram(&slIORead)) return false;
  return state()->id == MIDI_SID_DRUMS ? !cartBanked : cartBanked && !cartHasFreeze;
}
uint8_t midiCurrent() { return midiActive() ? state()->id : (uint8_t)MIDI_OFF; }

MidiPortState* midiPortState() { return midiActive() ? port() : nullptr; }
uint32_t midiRingFree() {
  const MidiState* const s = state();
  if (s->id == MIDI_SID_DRUMS) return MIDI_RING - 1u;      // nothing comes in (midiInjectByte())
  if (s->id == MIDI_SWIFTLINK) {                           // (its receiver off: what comes is dropped)
    return s->flush || !(s->sl.cmd & SL_DTR) ? MIDI_RING - 1u : MIDI_RING - 1u - (uint8_t)(s->head - s->tail);
  }
  // Reset, or to be emptied by the next byte (midiReceived()): that one has to come
  if (s->flush || (s->ctrl & ACIA_RESET) == ACIA_RESET) return MIDI_RING - 1u;
  return MIDI_RING - 1u - (uint8_t)(s->head - s->tail);
}
void midiSerialOpen(bool open) {
  port()->open = open;
  state()->sl.up = open;
}
bool midiOnSerial() { return midiActive() && !port()->usb; }

void midiCore1Start() {
  if (midiActive() && port()->host) midiHostStart();
  else midiUsbJoin();                      // MIDI or not: the console too
  if (!midiActive()) return;
  const bool sid = midiCurrent() == MIDI_SID_DRUMS;
  if (sid) {
    if (port()->usb) port()->uart->imsc = UART_UARTIMSC_RXIM_BITS;      // (!midi out's bytes)
    sidCaptureStart();
    timer1_hw->inte = 12u;
    ((volatile uint8_t*)nvic_hw->ipr)[TIMER1_IRQ_2] = PICO_LOWEST_IRQ_PRIORITY;     // (this core's)
    irq_set_enabled(UART1_IRQ, port()->usb);
    if (port()->usb) dcd_event_handler(&port()->kick, false);
    irq_set_enabled(TIMER1_IRQ_3, true);
    hwAlarm(3, MIDI_HW_NOW() + 1000u);
    if (romAreaUsable()) { irq_set_enabled(TIMER1_IRQ_2, true); hwAlarm(2, MIDI_HW_NOW() + 2000u); }
    return;
  }
  // The interrupt lines: open drain.
  sio_hw->gpio_oe_clr = MIDI_LINE_PINS;
  sio_hw->gpio_clr = MIDI_LINE_PINS;
  gpio_set_function(_IRQ, GPIO_FUNC_SIO);
  gpio_set_function(_NMI, GPIO_FUNC_SIO);
  timer1_hw->inte = 15u;
  if (!port()->serial) {                                                // (the SwiftLink on USB needs no UART)
    port()->uart->imsc = UART_UARTIMSC_RXIM_BITS | UART_UARTIMSC_TXIM_BITS;
    irq_set_enabled(port()->usb ? UART1_IRQ : UART0_IRQ, true);         // (this core's NVIC)
  } else if (!port()->usb) {
    irq_set_enabled(UART0_IRQ, true);
    hwAlarm(2, MIDI_HW_NOW());                                          // slUart(): the rate, and its interrupts on
  }
  if (port()->usb) dcd_event_handler(&port()->kick, false);             // the computer may have been there first
  for (uint n = 0; n < 4; n++) irq_set_enabled(TIMER1_IRQ_0 + n, true);
}

void midiReset() {
  if (!midiActive()) return;
  if (port()->serial) slReset(state()); else midiModelReset(state());
}

bool midiSendByte(uint8_t b) {
  if (!midiActive() || port()->serial) return false;      // (the SwiftLink's way out is the C64's CPU's, core 0)
  const uint32_t t0 = MIDI_HW_NOW();
  while (MIDI_HW_TXFULL()) if (MIDI_HW_NOW() - t0 > 1000u) return false;
  MIDI_HW_TX(b);
  return true;
}

bool midiInjectByte(uint8_t b) {
  if (!midiActive() || state()->id == MIDI_SID_DRUMS) return false;
  const uint32_t ints = save_and_disable_interrupts();   // as from the UART's interrupt, on the same core
  inSram(port()->serial ? &slInject : &hotInject)(b);
  restore_interrupts(ints);
  return true;
}

bool midiStats(MidiStats& st) {
  if (!midiActive()) return false;
  const MidiState* const s = state();
  st = { s->received, s->sent, s->overruns, s->badFrames, (uint8_t)(s->head - s->tail),
         s->id == MIDI_SWIFTLINK ? s->sl.cmd : s->ctrl };
  return true;
}

// ---- the console ----
//   !midi                  the setting, what is attached now, and its counters
//   !midi list             the interfaces
//   !midi NAME             choose one (with the port off: on the serial port); from the next reset (!save)
//   !midi port off|serial|usb   where its MIDI goes; from the next reset. !midi off: the same as port off
//   !midi out 90 3C 7F     send these bytes to the MIDI OUT
//   !midi in 90 3C 7F      the C64 receives these bytes, as if from the MIDI IN
//   !midi unknown on|off   the SID drums of tunes with no map too, learned while they play: now, and !save keeps it
//   !midi unknown forget   what was learned of all tunes (in flash): gone with the next reset
//   !midi drums both|midi  the drums it plays: on the SID too, or silent there (sidMute.h): now, and !save keeps it
//   !midi loop on|off      the SwiftLink on the serial port: what is sent comes back, inside the chip: a test without wires
//   !midi test             with the SID drums: a kick, hi-hat, snare, hi-hat, 4 times
static void sidDrumsShow() {
  SidDrums* const s = sidDrums();
  const uint32_t t = s->tune;
  if (s->noMaps) printf("No drum maps: %s (tools/sidmapc.py --upload)\n", s->noMaps);
  else printf("Drum maps: %lu tunes\n", (unsigned long)s->nTunes);
  printf("SID drums: %s, hits %lu", t < s->nTunes ? s->tunes[t].name : "no tune found", (unsigned long)s->hits);
  for (uint i = 0; i < 8; i++) if (s->notes[i].note) printf(" %u:%lu", s->notes[i].note, (unsigned long)s->notes[i].count);
  printf(", writes %lu lost %lu, longest %luus, searches %lu:", (unsigned long)sidCap.tail, (unsigned long)s->lost,
         (unsigned long)s->maxUs, (unsigned long)s->scans);
  for (uint i = 0; i < s->nTunes; i++) printf(" %u/%u", s->foundLast[i], s->tunes[i].hashes);
  printf("\n");
  const SidMute* const m = sidMute();
  printf("On the SID: %s", !m->on ? "too" : !m->allow ? "too (this player sets its envelopes too late)" : "silent");
  if (m->on) printf(", %lu notes, %lu only their noise:", (unsigned long)m->muted, (unsigned long)m->quieter);
  for (uint i = 0; m->on && i < SID_MUTES; i++) {
    if (m->list[i].how) printf(" %X0/%02X%02X%s", m->list[i].wave, m->list[i].ad, m->list[i].sr, m->list[i].how == SID_MUTE_NOISE ? "n" : "");
  }
  printf("\n");
  const SidLearn* const l = sidLearnOf(s);
  if (!l->on) return;
  printf("  learned:");
  for (uint i = 0; i < SID_SOUNDS; i++) {
    const SidSound* const d = &l->sounds[i];
    if (d->live && d->note) printf(" %02X/%02X%02X+%u:%u", d->wave, d->ad, d->sr, d->noise, d->note);
  }
  printf("\n");
  const SidMemory* const k = sidMemory();
  uint aside = 0, slots = 0;
  for (uint i = 0; i < SID_SLOTS; i++) slots += sidUsedSlot(k, i);         // (no __builtin_popcount(): libgcc's is in SRAM)
  for (uint32_t at = 0; at < k->used && at < SID_ASIDE_ROOM; aside++) {
    const uint32_t n = sidAside(cartSram + SID_ASIDE_OFFSET, at)->length;
    if (!n) break;
    at += n;
  }
  printf("  remembered: %u tunes, %u more to write at the next reset (written %lu, lost %lu). This one: ",
         slots, aside, (unsigned long)k->nWritten, (unsigned long)k->nLost);
  if (k->phase < SID_M_PLAY) printf("%s\n", k->phase == SID_M_IDLE ? "none" : "looking");
  else printf("%s, player at $%04X, %u blocks%s\n", k->loaded ? "remembered" : k->known ? "learned" : "new", k->base, k->stable, k->forget ? "; all to be forgotten" : "");
}
bool midiCommand(const char* cmd, const char* arg) {
  if (strcasecmp(cmd, "midi")) return false;
  const bool out = !strncasecmp(arg, "out ", 4), in = !strncasecmp(arg, "in ", 3);
  if (out || in) {
    if (!midiActive()) { printf("ERR midi: not on (!midi NAME, !save)\n"); return true; }
    const char* p = arg + (out ? 4 : 3);
    int n = 0;
    while (true) {
      char* end;
      const unsigned long v = strtoul(p, &end, 16);
      if (end == p) break;
      p = end;
      if (v > 0xFF || !(out ? midiSendByte((uint8_t)v) : midiInjectByte((uint8_t)v))) {
        printf("ERR midi: byte %d not sent\n", n + 1);
        return true;
      }
      n++;
    }
    printf("OK midi %s %d byte(s)\n", out ? "out" : "in", n);
    return true;
  }
  if (!strcasecmp(arg, "test")) {
    if (midiCurrent() != MIDI_SID_DRUMS) { printf("ERR midi test: with the SID drums (!midi siddrums, !save)\n"); return true; }
    sidDrums()->test = 16;
    printf("OK midi test\n");
    return true;
  }
  const bool learn = !strcasecmp(arg, "unknown on");
  if (learn || !strcasecmp(arg, "unknown off")) {
    settings.sidUnknown = learn;
    if (midiCurrent() == MIDI_SID_DRUMS) sidLearnOf(sidDrums())->on = learn;
    printf("OK midi unknown %s\n", learn ? "on" : "off");
    return true;
  }
  if (!strcasecmp(arg, "unknown forget")) {
    if (midiCurrent() != MIDI_SID_DRUMS) { printf("ERR midi unknown forget: with the SID drums (!midi siddrums, !save)\n"); return true; }
    sidMemory()->forget = 1;
    printf("OK midi unknown forget: at the next reset\n");
    return true;
  }
  const bool only = !strcasecmp(arg, "drums midi");
  if (only || !strcasecmp(arg, "drums both")) {
    settings.sidDrumsOnly = only;
    if (midiCurrent() == MIDI_SID_DRUMS) sidMute()->on = only;
    printf("OK midi drums %s\n", only ? "midi" : "both");
    return true;
  }
  if (!strcasecmp(arg, "list")) {
    for (int i = 0; i < MIDI_COUNT; i++) printf("  %-10s %s\n", INTERFACES[i].name, INTERFACES[i].label);
    printf("OK %d\n", MIDI_COUNT);
    return true;
  }
  const bool loop = !strcasecmp(arg, "loop on");
  if (loop || !strcasecmp(arg, "loop off")) {
    if (!midiActive() || !port()->serial || port()->usb) { printf("ERR midi loop: with the SwiftLink on the serial port\n"); return true; }
    if (loop) hw_set_bits(&port()->uart->cr, UART_UARTCR_LBE_BITS); else hw_clear_bits(&port()->uart->cr, UART_UARTCR_LBE_BITS);
    printf("OK midi loop %s\n", loop ? "on" : "off");
    return true;
  }
  static const char* const PORTS[MIDI_PORT_COUNT] = { "off", "serial", "usb", "host" };
  if (!strcasecmp(arg, "off")) arg = "port off";
  if (!strncasecmp(arg, "port ", 5)) {
    int n = 0;
    while (n < MIDI_PORT_COUNT && strcasecmp(arg + 5, PORTS[n])) n++;
    if (n == MIDI_PORT_COUNT) { printf("ERR midi port off|serial|usb|host\n"); return true; }
    settings.midiPort = (uint8_t)n;
    if (n && !settings.midi) settings.midi = MIDI_SEQUENTIAL;
  } else if (arg[0]) {
    const int id = midiFind(arg);
    if (id < 0) { printf("ERR midi [list|NAME|port off/serial/usb|out HEX..|in HEX..|test|unknown on/off/forget|drums both/midi]\n"); return true; }
    settings.midi = (uint8_t)id;
    if (settings.midiPort == MIDI_PORT_OFF) settings.midiPort = settings.midi == MIDI_SWIFTLINK ? MIDI_PORT_USB : MIDI_PORT_SERIAL;
  }
  if (arg[0] && onSerial(settings)) printf("After !save the console is on USB only: the serial port (RX/TX) is the MIDI's or the modem's\n");
  MidiStats st;
  if (midiActive() && port()->serial && !port()->usb) {
    const uint32_t us = state()->sl.period;
    printf("RX/TX pins at %lu baud%s, control %02X, %lu bytes waiting to go\n", (unsigned long)((10000000u + us / 2u) / us),
           (port()->uart->cr & UART_UARTCR_LBE_BITS) ? " LOOPED BACK (!midi loop off)" : "", state()->sl.ctrl,
           (unsigned long)(port()->head - port()->tail));
  } else if (midiActive() && port()->serial) {
    printf("USB serial port %s, control %02X, %lu bytes waiting to go\n",
           !tud_mounted() ? "not connected" : port()->open ? "open" : "closed", state()->sl.ctrl,
           (unsigned long)(port()->head - port()->tail));
  } else if (midiActive() && port()->usb) {
    if (port()->host) printf("USB-C MIDI, packets out %lu in %lu dropped %lu\n", (unsigned long)port()->packetsOut, (unsigned long)port()->packetsIn, (unsigned long)port()->dropped);
    else printf("USB %s, packets out %lu in %lu dropped %lu\n", tud_mounted() ? "connected" : "not connected",
           (unsigned long)port()->packetsOut, (unsigned long)port()->packetsIn, (unsigned long)port()->dropped);
  }
  if (midiCurrent() == MIDI_SID_DRUMS) sidDrumsShow();
  if (settings.midi == MIDI_SID_DRUMS && settings.col80) printf("The SID drums are off with the 80 columns (!w80 boot off, !save)\n");
  if (settings.midi == MIDI_SID_DRUMS) printf("Unknown tunes: %s\n", settings.sidUnknown == 1 ? "on" : "off");
  printf("OK midi=%s port=%s", midiInterface(settings.midi).name, PORTS[settings.midiPort < MIDI_PORT_COUNT ? settings.midiPort : 0]);
  if (!midiStats(st)) { printf(" (now: off)\n"); return true; }
  printf(" (now: %s on %s) control %02X in %lu out %lu waiting %u overruns %lu bad frames %lu\n",
         INTERFACES[midiCurrent()].name, PORTS[port()->host ? MIDI_PORT_HOST : port()->usb ? MIDI_PORT_USB : MIDI_PORT_SERIAL], st.control,
         (unsigned long)st.received, (unsigned long)st.sent, st.waiting, (unsigned long)st.overruns, (unsigned long)st.badFrames);
  if (port()->host) { printf("USB MIDI:"); usbHostShow(); printf("\n"); }
  return true;
}
