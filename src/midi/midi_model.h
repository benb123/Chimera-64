// SPDX-License-Identifier: GPL-3.0-or-later
// The C64 MIDI interfaces' chips: a 6850 ACIA (all of them) and a 6840 timer (Passport), with each interface's
// register decode. No hardware in here: midi.cpp includes it with the board's MIDI_HW_*() macros, and
// tests/test_midi.cpp with a simulated UART and clock.
//
// The includer defines, before including it:
//   MIDI_HW_TXFULL()       the UART's one byte transmit buffer is full (the 6850's TDRE is its opposite)
//   MIDI_HW_TX(b)          put a byte in it
//   MIDI_HW_LINES(m)       pull these lines LOW (MIDI_INT_IRQ | MIDI_INT_NMI), let the others go
//   MIDI_HW_NOW()          a free running 32 bit us clock
//   MIDI_HW_ALARM(n, t)    call midiAlarm(s, n) at us time t, or soon if that has passed (n 0: receive, 1-3: the
//                          6840's timers)
//   MIDI_HW_BARRIER()      a memory barrier (the two cores)
//   MIDI_FUNC              how to declare the bigger functions (static, and where they go)
//
// Two cores, no locks. Core 0 runs the C64's CPU: midiIORead(), midiIOWrite(). Core 1 takes the interrupts:
// midiReceived(), midiSent(), midiAlarm(). Each shared flag has one side that sets it and one that clears it, and
// midiLines() can run on both at once (see there).
//
// Sources: codebase64 "C64 MIDI interfaces", VICE (c64-midi.c, midi.c), MAME (bus/c64/midi_*.cpp, 6840ptm.cpp),
// SID-Wizard (MIDI-C64.asm: the Song Producer), the Kerberos cartridge's VHDL, and the MC6850/MC6840 data sheets.

#ifndef MIDI_MODEL_H_
#define MIDI_MODEL_H_

#include <stdint.h>
#include "midi_types.h"

// Status and control bits of the 6850
enum { ACIA_RDRF = 0x01, ACIA_TDRE = 0x02, ACIA_OVRN = 0x20, ACIA_IRQ = 0x80 };
enum { ACIA_RESET = 0x03, ACIA_TX_MASK = 0x60, ACIA_TX_IRQ = 0x20, ACIA_RIE = 0x80 };

// The PAL C64's clock (the 6840 counts it): us per cycle in 1/2^24, and cycles per us in 1/2^16
#define MIDI_US_PER_CYCLE_Q24 17028425u    // 2^24 * 1000000 / 985248
#define MIDI_CYCLES_PER_US_Q16 64569u      // 2^16 * 985248 / 1000000

// Received bytes waiting (a program that is late to read) are handed over at least this long after its last read, so
// that each one gives its own NMI edge and the handler has time to finish. Less than a byte's 320us: it catches up.
#define MIDI_RX_GAP_US 128u

#define MIDI_RING 256u                     // received, not taken by the program yet (indices are uint8_t)

struct MidiPtm {
  uint16_t latch;
  uint8_t cr;
  volatile uint8_t seen;                   // timed out: core 0 found out itself (ptmCatchUp())
  volatile uint8_t running;
  volatile uint32_t gen;                   // core 0's: another one each time the counter is loaded or acknowledged
  volatile uint32_t hit;                   // core 1's: the generation it saw time out
  volatile uint32_t next;                  // the next time out, us (rounded up), and its fraction
  uint32_t nextFrac;                       //   (1/2^24 us)
  uint64_t period;                         // us in 1/2^24
  uint32_t cycles;
};

struct MidiState {
  // First: cart.cpp calls these (MidiEntry, midi.h).
  uint8_t (*ioRead)(uint16_t);
  void (*ioWrite)(uint16_t, uint8_t);

  // The interface (midiConfigure())
  uint8_t id, page;                        // MidiInterface; $DE or $DF
  uint16_t rCtrl, rStat, rTx, rRx;         // the 6850's registers in the page (MIDI_NO_REG: none)
  volatile uint8_t ints;                   // MIDI_INT_*: where its interrupt goes
  uint8_t chips;                           // MIDI_CHIP_*
  uint8_t kerbAddr, kerbCfg;

  // The 6850
  volatile uint8_t ctrl, rdr;
  volatile uint8_t rdrFull;                // core 1 sets, core 0 clears
  volatile uint8_t lost;                   // core 1 sets (a byte didn't fit the ring), core 0 clears: OVRN
  volatile uint8_t flush;                  // core 0 sets (out of master reset), core 1 clears: drop what waits
  volatile uint32_t readAt;                // when the program last read a byte
  volatile uint8_t head, tail;             // ring: core 1's
  uint8_t ring[MIDI_RING];

  // The Song Producer's outputs X, Y and Z: 6850s with nothing connected
  volatile uint8_t extra[3];

  // The 6840
  MidiPtm ptm[3];
  uint8_t ptmMsb, ptmLsb, ptmSeen;         // write buffer, read buffer, the flags seen by a status read

  // The SwiftLink's 6551 (acia6551.h), with rdr, rdrFull, readAt, flush and the ring above
  struct {
    volatile uint8_t cmd, ctrl;
    volatile uint8_t up;                   // someone has the other end open
    uint8_t holding, shifting;             // core 0's: the transmitter
    uint32_t holdUntil, shiftEnd;
    volatile uint32_t irqSet, irqAck;      // core 1 counts interrupts, core 0 up to where it has seen them
    volatile uint32_t period, lastRx;      // us for a byte; core 1's: when the last one came
    uint32_t periods[16];
  } sl;

  volatile uint32_t received, sent, overruns, badFrames;   // for !midi
};

// ---- the interrupt lines ----

MIDI_INLINE bool aciaIrq(const MidiState* s) {
  const uint8_t c = s->ctrl;
  if ((c & ACIA_RESET) == ACIA_RESET) return false;
  if ((c & ACIA_RIE) && s->rdrFull) return true;
  return (c & ACIA_TX_MASK) == ACIA_TX_IRQ && !MIDI_HW_TXFULL();
}
MIDI_INLINE bool extraIrq(const MidiState* s, int i) {
  const uint8_t c = s->extra[i];           // (always ready to send)
  return (c & ACIA_RESET) != ACIA_RESET && (c & ACIA_TX_MASK) == ACIA_TX_IRQ;
}
// Timed out and not acknowledged. Neither core clears the other's part: core 0 goes on to the next generation.
MIDI_INLINE bool ptmFlag(const MidiPtm* t) { return t->seen || t->hit == t->gen; }
MIDI_INLINE bool ptmIrq(const MidiState* s) {
  return ((s->ptm[0].cr & 0x40) && ptmFlag(&s->ptm[0])) || ((s->ptm[1].cr & 0x40) && ptmFlag(&s->ptm[1])) ||
         ((s->ptm[2].cr & 0x40) && ptmFlag(&s->ptm[2]));
}
MIDI_INLINE uint8_t midiWantedLines(const MidiState* s) {
  bool on = aciaIrq(s);
  if (s->chips & MIDI_CHIP_6840) on = on || ptmIrq(s);
  if (s->chips & MIDI_CHIP_MOOG) on = on || extraIrq(s, 0) || extraIrq(s, 1) || extraIrq(s, 2);
  return on ? s->ints : 0;
}
// After any change. Both cores can be in here: whoever writes the lines last looks at the state again after that,
// so an old answer written over a new one is put right.
MIDI_FUNC void midiLines(const MidiState* s) {
  uint8_t want = midiWantedLines(s);
  while (true) {
    MIDI_HW_LINES(want);
    MIDI_HW_BARRIER();
    const uint8_t again = midiWantedLines(s);
    if (again == want) return;
    want = again;
  }
}

// ---- the 6850's receiver ----

// Core 1: the next waiting byte into the receive register, when it is empty and the gap is over.
MIDI_FUNC void midiDeliver(MidiState* s) {
  if (s->flush) { s->tail = s->head; s->flush = 0; }
  if (s->rdrFull || s->tail == s->head || (s->ctrl & ACIA_RESET) == ACIA_RESET) return;
  const uint32_t now = MIDI_HW_NOW();
  if (now - s->readAt < MIDI_RX_GAP_US) {
    MIDI_HW_ALARM(0, now + MIDI_RX_GAP_US);
    return;
  }
  s->rdr = s->ring[s->tail];
  s->tail = (uint8_t)(s->tail + 1);
  MIDI_HW_BARRIER();
  s->rdrFull = 1;
  midiLines(s);
}

// Core 1: a byte from the MIDI IN.
MIDI_FUNC void midiReceived(MidiState* s, uint8_t b) {
  s->received = s->received + 1;
  if ((s->ctrl & ACIA_RESET) == ACIA_RESET) return;   // held in reset: nobody listens
  if (s->flush) { s->tail = s->head; s->flush = 0; }
  if ((uint8_t)(s->head + 1) == s->tail) {
    s->lost = 1;
    s->overruns = s->overruns + 1;
  } else {
    s->ring[s->head] = b;
    s->head = (uint8_t)(s->head + 1);
  }
  MIDI_HW_BARRIER();                       // (core 0 clears rdrFull, then looks at the ring: one of us sees the other)
  midiDeliver(s);
}

// Core 1: the transmit buffer has emptied.
MIDI_INLINE void midiSent(MidiState* s) { midiLines(s); }

MIDI_FUNC uint8_t aciaStatus(const MidiState* s) {
  if ((s->ctrl & ACIA_RESET) == ACIA_RESET) return 0;
  uint8_t v = 0;
  if (s->rdrFull) v |= ACIA_RDRF;
  if (s->lost) v |= ACIA_OVRN;
  if (!MIDI_HW_TXFULL()) v |= ACIA_TDRE;
  if (aciaIrq(s)) v |= ACIA_IRQ;
  return v;
}

MIDI_FUNC uint8_t aciaData(MidiState* s) {
  const uint8_t b = s->rdr;
  if (s->rdrFull) {
    const uint32_t now = MIDI_HW_NOW();
    s->lost = 0;
    s->readAt = now;
    MIDI_HW_BARRIER();
    s->rdrFull = 0;
    MIDI_HW_BARRIER();
    midiLines(s);
    if (s->head != s->tail) MIDI_HW_ALARM(0, now + MIDI_RX_GAP_US);
  }
  return b;
}

MIDI_FUNC void aciaControl(MidiState* s, uint8_t v) {
  const bool was = (s->ctrl & ACIA_RESET) == ACIA_RESET, is = (v & ACIA_RESET) == ACIA_RESET;
  if (was && !is) s->flush = 1;            // only what comes from now on
  if (was || is) { s->rdrFull = 0; s->lost = 0; }
  MIDI_HW_BARRIER();
  s->ctrl = v;                             // (the clock divider and word length aren't used: always 31250, 8N1)
  MIDI_HW_BARRIER();
  midiLines(s);
}

MIDI_FUNC void aciaSend(MidiState* s, uint8_t v) {
  if ((s->ctrl & ACIA_RESET) == ACIA_RESET || MIDI_HW_TXFULL()) return;
  MIDI_HW_TX(v);
  s->sent = s->sent + 1;
  midiLines(s);
}

// ---- the 6840 ----
// Its three timers count the C64's clock (the external clock inputs too, as MAME has them), gates always open. A timer
// asks for an alarm only while its flag is clear, so one with a tiny period that nobody serves costs nothing. The
// pulse and frequency measuring modes need gate signals: such a timer doesn't run.

MIDI_INLINE bool ptmHeld(const MidiState* s) { return s->ptm[0].cr & 1; }

MIDI_INLINE void ptmPeriod(MidiState* s, int i) {
  MidiPtm* const t = &s->ptm[i];
  uint32_t n = (t->cr & 0x04) ? ((t->latch >> 8) + 1u) * ((t->latch & 0xFFu) + 1u) : t->latch + 1u;   // dual 8 bit
  if (i == 2 && (t->cr & 1)) n *= 8;                                                                  // timer 3's / 8
  t->cycles = n;
  t->period = (uint64_t)n * MIDI_US_PER_CYCLE_Q24;
}

// Moves `next` on by n periods from the exact time FROM (us, fraction).
MIDI_INLINE void ptmMove(MidiPtm* t, uint32_t from, uint32_t frac, uint32_t n) {
  const uint64_t at = (uint64_t)frac + t->period * n;
  t->next = from + (uint32_t)(at >> 24);
  t->nextFrac = (uint32_t)at & 0xFFFFFFu;
}

// The flag down, `next` as it is now, and an alarm for it.
MIDI_INLINE void ptmArm(MidiState* s, int i) {
  MidiPtm* const t = &s->ptm[i];
  MIDI_HW_BARRIER();
  t->seen = 0;
  t->gen = t->gen + 1;                     // (last: an alarm that comes before this marks the old one)
  s->ptmSeen &= (uint8_t)~(1u << i);
  MIDI_HW_BARRIER();
  if (t->running) MIDI_HW_ALARM(1 + i, t->next + 1u);
}

// Counter := latches, and count.
MIDI_FUNC void ptmLoad(MidiState* s, int i) {
  MidiPtm* const t = &s->ptm[i];
  ptmPeriod(s, i);
  t->running = !ptmHeld(s) && !(t->cr & 0x08);
  if (t->running) ptmMove(t, MIDI_HW_NOW(), 0, 1);
  ptmArm(s, i);
}

// Core 0: time outs that have passed; `next` is ahead again after this. Never too far: each step is rounded down (a
// 64 bit division would be a library call, and this code runs from a copy: midi.cpp).
MIDI_FUNC void ptmCatchUp(MidiState* s, int i) {
  MidiPtm* const t = &s->ptm[i];
  if (!t->running) return;
  const uint32_t now = MIDI_HW_NOW();
  if ((int32_t)(now - t->next) < 0) return;
  const uint32_t us = (uint32_t)(t->period >> 24) + 1u;
  t->seen = 1;                             // first: core 1 may find `next` moved on
  MIDI_HW_BARRIER();
  while ((int32_t)(now - t->next) >= 0) {
    const uint32_t n = (now - t->next) / us;
    ptmMove(t, t->next, t->nextFrac, n ? n : 1u);
  }
}

MIDI_FUNC void ptmClearFlag(MidiState* s, int i) {
  ptmCatchUp(s, i);
  ptmArm(s, i);
}

MIDI_FUNC uint8_t ptmRead(MidiState* s, uint8_t r) {
  if (r == 0) return 0;
  if (r == 1) {
    uint8_t v = (uint8_t)((ptmFlag(&s->ptm[0]) ? 1 : 0) | (ptmFlag(&s->ptm[1]) ? 2 : 0) |
                          (ptmFlag(&s->ptm[2]) ? 4 : 0));
    s->ptmSeen |= v;
    if (ptmIrq(s)) v |= 0x80;
    return v;
  }
  if (r & 1) return s->ptmLsb;
  const int i = (r - 2) >> 1;
  MidiPtm* const t = &s->ptm[i];
  uint16_t value = t->latch;
  if (t->running) {
    ptmCatchUp(s, i);
    const uint32_t us = t->next - MIDI_HW_NOW();
    uint32_t left = (int32_t)us <= 0 ? 0 : (uint32_t)(((uint64_t)us * MIDI_CYCLES_PER_US_Q16) >> 16);
    if (left >= t->cycles) left = t->cycles - 1u;
    if (i == 2 && (t->cr & 1)) left >>= 3;
    const uint32_t lsbs = (t->latch & 0xFFu) + 1u;
    value = (t->cr & 0x04) ? (uint16_t)((left / lsbs) << 8 | left % lsbs) : (uint16_t)left;
  }
  if (ptmFlag(t)) {
    if (s->ptmSeen & (1u << i)) ptmClearFlag(s, i);   // the status has been read, now the counter: acknowledged
    midiLines(s);                          // (or ptmCatchUp() has just seen it time out, before core 1 did)
  }
  s->ptmLsb = (uint8_t)value;
  return (uint8_t)(value >> 8);
}

MIDI_FUNC void ptmWrite(MidiState* s, uint8_t r, uint8_t v) {
  if (r < 2) {                             // control: $0 is timer 1's or 3's, as timer 2's bit 0 says
    const int i = r ? 1 : (s->ptm[1].cr & 1) ? 0 : 2;
    const uint8_t diff = s->ptm[i].cr ^ v;
    s->ptm[i].cr = v;
    if (i == 0 && (diff & 1)) {            // the internal reset: all three stop, or start from their latches
      for (int k = 0; k < 3; k++) ptmLoad(s, k);
    } else if ((diff & 0x3C) || (i == 2 && (diff & 1))) {
      ptmLoad(s, i);
    }
    midiLines(s);
    return;
  }
  if (!(r & 1)) { s->ptmMsb = v; return; }
  const int i = (r - 3) >> 1;
  MidiPtm* const t = &s->ptm[i];
  if (!(t->cr & 0x10) || ptmHeld(s)) {     // the counter starts again from the new latches
    t->latch = (uint16_t)(s->ptmMsb << 8 | v);
    ptmLoad(s, i);
  } else {                                 // they count from the next time out on
    ptmClearFlag(s, i);
    t->latch = (uint16_t)(s->ptmMsb << 8 | v);
    ptmPeriod(s, i);
  }
  midiLines(s);
}

// ---- alarms (core 1) ----

MIDI_FUNC void midiAlarm(MidiState* s, int n) {
  if (n == 0) { midiDeliver(s); return; }
  MidiPtm* const t = &s->ptm[n - 1];
  const uint32_t gen = t->gen;
  MIDI_HW_BARRIER();
  if (!t->running || (int32_t)(MIDI_HW_NOW() - t->next) < 0) return;
  t->hit = gen;                            // (core 0 may be on to the next one meanwhile: then this says nothing)
  MIDI_HW_BARRIER();
  midiLines(s);
}

// ---- the Kerberos' own registers ----
// $DE39: which addresses the 6850 answers (bits 7-5: writes at $DE0x, x / 2; 3-1: reads; 7: any). $DE3A: bit 0 IRQ,
// 1 NMI, 5 enable. (Its flash and RAM aren't here: $DE3B-$DE3F do nothing.)
MIDI_FUNC void kerbApply(MidiState* s) {
  const bool on = s->kerbCfg & 0x20;
  const uint8_t w = s->kerbAddr >> 5, r = (s->kerbAddr >> 1) & 7;
  s->rCtrl = on && w != 7 ? (uint16_t)(w * 2) : (uint16_t)MIDI_NO_REG;   // (7: midiIOWrite()/Read() look at kerbAddr)
  s->rTx   = on && w != 7 ? (uint16_t)(w * 2 + 1) : (uint16_t)MIDI_NO_REG;
  s->rStat = on && r != 7 ? (uint16_t)(r * 2) : (uint16_t)MIDI_NO_REG;
  s->rRx   = on && r != 7 ? (uint16_t)(r * 2 + 1) : (uint16_t)MIDI_NO_REG;
  s->ints = s->kerbCfg & 3;
  midiLines(s);
}

// ---- $DE00-$DFFF (core 0) ----

MIDI_INLINE uint8_t midiIORead(MidiState* s, uint16_t addr) {
  if ((addr >> 8) != s->page) return 0xFF;
  uint8_t r = (uint8_t)addr;
  if ((s->chips & MIDI_CHIP_KERBEROS) && (s->kerbCfg & 0x20) && (s->kerbAddr & 0x0E) == 0x0E && r < 16) {
    return (r & 1) ? aciaData(s) : aciaStatus(s);
  }
  if (r == s->rStat) return aciaStatus(s);
  if (r == s->rRx) return aciaData(s);
  if ((s->chips & MIDI_CHIP_6840) && r < 8) return ptmRead(s, r);
  if ((s->chips & MIDI_CHIP_MOOG) && r >= 2 && r < 8) {   // outputs X, Y, Z: always ready, nothing received
    if (r & 1) return 0;
    const int i = (r >> 1) - 1;
    if ((s->extra[i] & ACIA_RESET) == ACIA_RESET) return 0;
    return (uint8_t)(ACIA_TDRE | (extraIrq(s, i) ? ACIA_IRQ : 0));
  }
  return 0xFF;
}

MIDI_INLINE void midiIOWrite(MidiState* s, uint16_t addr, uint8_t v) {
  if ((addr >> 8) != s->page) return;
  const uint8_t r = (uint8_t)addr;
  if (s->chips & MIDI_CHIP_KERBEROS) {
    if (r == 0x39) { s->kerbAddr = v; kerbApply(s); return; }
    if (r == 0x3A) { s->kerbCfg = v; kerbApply(s); return; }
    if ((s->kerbCfg & 0x20) && (s->kerbAddr & 0xE0) == 0xE0 && r < 16) {
      if (r & 1) aciaSend(s, v); else aciaControl(s, v);
      return;
    }
  }
  if (r == s->rCtrl) { aciaControl(s, v); return; }
  if (r == s->rTx) { aciaSend(s, v); return; }
  if ((s->chips & MIDI_CHIP_6840) && r < 8) { ptmWrite(s, r, v); return; }
  if ((s->chips & MIDI_CHIP_MOOG) && r >= 2 && r < 8 && !(r & 1)) {
    s->extra[(r >> 1) - 1] = v;
    midiLines(s);
  }
}

// ---- power on and the C64's reset ----

MIDI_INLINE void midiModelReset(MidiState* s) {
  s->ctrl = ACIA_RESET;                    // nothing in or out until the program has set it up
  s->rdrFull = 0;
  s->lost = 0;
  s->flush = 1;
  for (int i = 0; i < 3; i++) {
    s->extra[i] = ACIA_RESET;
    s->ptm[i].cr = i == 0 ? 1 : 0;         // the 6840: held, latches at their maximum
    s->ptm[i].latch = 0xFFFF;
  }
  for (int i = 0; i < 3; i++) ptmLoad(s, i);
  s->ptmMsb = s->ptmLsb = s->ptmSeen = 0;
  s->kerbAddr = 0x02;                      // the Kerberos' menu sets these; without it, a Sequential's
  s->kerbCfg = 0x21;
  if (s->chips & MIDI_CHIP_KERBEROS) kerbApply(s);
  midiLines(s);
}

#endif
