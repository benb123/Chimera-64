// SPDX-License-Identifier: GPL-3.0-or-later
// The SwiftLink's 6551 (after midi_model.h: the same rules, two cores and MIDI_HW_*() macros, and no hardware or
// constants in memory; it calls nothing of that model's, as only one of the two is copied to SRAM: midi.cpp). $DE00 data, $DE01 status, $DE02 command, $DE03 control; its interrupt is an NMI.
//
// The includer also defines:
//   SL_FUNC                 how to declare the bigger functions (as MIDI_FUNC)
//   MIDI_HW_SERIAL_ROOM()   the way out takes another byte (nobody at the other end: always, it goes nowhere)
//   MIDI_HW_SERIAL_SEND(b)  a byte out (core 0)
//
// Like the chip: a byte in or out takes its time at the program's baud rate (a SwiftLink's crystal is twice the 6551's
// usual one: its 19200 is 38400), and the interrupt stays until the status is read. Unlike it: nothing is ever overrun.
// A byte the program hasn't taken stays, the next ones wait in the ring, and when that is full, at the computer. The same
// when the program takes RTS away (command bits 3-2 0).

#ifndef ACIA6551_H_
#define ACIA6551_H_

enum { SL_RDRF = 0x08, SL_TDRE = 0x10, SL_NO_DCD = 0x20, SL_NO_DSR = 0x40, SL_IRQ = 0x80 };
enum { SL_DTR = 0x01, SL_NO_RX_IRQ = 0x02, SL_RTS_MASK = 0x0C, SL_TX_IRQ = 0x04 };
// The alarms (core 1)
enum { SL_ALARM_RX = 0, SL_ALARM_TX = 1, SL_ALARM_SEND = 2, SL_ALARM_CMD = 3 };

MIDI_INLINE bool slIrq(const MidiState* s) { return s->sl.irqSet != s->sl.irqAck && (s->sl.cmd & SL_DTR); }
// After any change, on either core: as midiLines()
SL_FUNC void slLines(const MidiState* s) {
  uint8_t want = slIrq(s) ? s->ints : 0;
  while (true) {
    MIDI_HW_LINES(want);
    MIDI_HW_BARRIER();
    const uint8_t again = slIrq(s) ? s->ints : 0;
    if (again == want) return;
    want = again;
  }
}
MIDI_INLINE bool slListening(const MidiState* s) { return (s->sl.cmd & SL_DTR) && (s->sl.cmd & SL_RTS_MASK); }
MIDI_INLINE void slRaise(MidiState* s) { s->sl.irqSet = s->sl.irqSet + 1u; }        // core 1 only

// Core 1: the next waiting byte into the receive register, when that is empty and the line has had the time for it.
SL_FUNC void slDeliver(MidiState* s) {
  if (s->flush) { s->tail = s->head; s->flush = 0; }
  if (s->tail == s->head || !slListening(s)) return;
  const uint32_t now = MIDI_HW_NOW(), period = s->sl.period, since = now - s->sl.lastRx;
  if (since < period) { MIDI_HW_ALARM(SL_ALARM_RX, now + period - since); return; }
  if (s->rdrFull) {
    // The chip would overrun now, with an interrupt. The interrupt alone: a program that read the status for another
    // reason just as this byte came may be waiting for one.
    s->sl.lastRx = now;
    if (!(s->sl.cmd & SL_NO_RX_IRQ)) { slRaise(s); slLines(s); }
    MIDI_HW_ALARM(SL_ALARM_RX, now + period);
    return;
  }
  // Late: catching up, but the interrupt handler gets the time to finish
  const uint32_t gap = period / 2u < MIDI_RX_GAP_US ? period / 2u : MIDI_RX_GAP_US, read = now - s->readAt;
  if (read < gap) { MIDI_HW_ALARM(SL_ALARM_RX, now + gap - read); return; }
  s->rdr = s->ring[s->tail];
  s->tail = (uint8_t)(s->tail + 1);
  s->sl.lastRx = now;
  MIDI_HW_BARRIER();
  s->rdrFull = 1;
  MIDI_HW_BARRIER();                       // (before the interrupt: slStatus() reads them the other way round)
  if (!(s->sl.cmd & SL_NO_RX_IRQ)) { slRaise(s); slLines(s); }
  if (s->tail != s->head) MIDI_HW_ALARM(SL_ALARM_RX, now + period);
}

// Core 1: a byte from the other end.
SL_FUNC void slReceived(MidiState* s, uint8_t b) {
  s->received = s->received + 1;
  if (!(s->sl.cmd & SL_DTR)) return;       // the receiver is off
  if (s->flush) { s->tail = s->head; s->flush = 0; }
  if ((uint8_t)(s->head + 1) == s->tail) { s->overruns = s->overruns + 1; return; }    // (there was no room to ask for)
  s->ring[s->head] = b;
  s->head = (uint8_t)(s->head + 1);
  MIDI_HW_BARRIER();
  slDeliver(s);
}

// Core 0: the transmitter: a byte in the shifter, one behind it (then it is full), each for a period.
MIDI_INLINE bool slTxEmpty(MidiState* s) {
  const uint32_t now = MIDI_HW_NOW();
  if (s->sl.holding && (int32_t)(now - s->sl.holdUntil) >= 0) s->sl.holding = 0;
  if (s->sl.shifting && (int32_t)(now - s->sl.shiftEnd) >= 0) s->sl.shifting = 0;
  return !s->sl.holding && MIDI_HW_SERIAL_ROOM();
}
SL_FUNC void slSend(MidiState* s, uint8_t v) {
  (void)slTxEmpty(s);
  if (!MIDI_HW_SERIAL_ROOM()) return;
  const uint32_t now = MIDI_HW_NOW();
  if (!s->sl.shifting) { s->sl.shifting = 1; s->sl.shiftEnd = now + s->sl.period; }
  else if (!s->sl.holding) {
    s->sl.holding = 1;
    s->sl.holdUntil = s->sl.shiftEnd;
    s->sl.shiftEnd = s->sl.shiftEnd + s->sl.period;
  }
  s->sent = s->sent + 1;
  MIDI_HW_SERIAL_SEND(v);
  if ((s->sl.cmd & SL_RTS_MASK) == SL_TX_IRQ) MIDI_HW_ALARM(SL_ALARM_TX, s->sl.holding ? s->sl.holdUntil : now);
}

SL_FUNC uint8_t slStatus(MidiState* s) {
  const uint32_t set = s->sl.irqSet;
  uint8_t v = 0;
  if (set != s->sl.irqAck) {               // reading it ends the interrupt
    if (s->sl.cmd & SL_DTR) v |= SL_IRQ;
    MIDI_HW_BARRIER();
    s->sl.irqAck = set;                    // (one that core 1 raises meanwhile stays)
    MIDI_HW_BARRIER();
    slLines(s);
  }
  if (s->rdrFull) v |= SL_RDRF;
  if (slTxEmpty(s)) v |= SL_TDRE;
  if (!s->sl.up) v |= SL_NO_DCD | SL_NO_DSR;
  return v;
}

SL_FUNC uint8_t slData(MidiState* s) {
  const uint8_t b = s->rdr;
  if (s->rdrFull) {
    const uint32_t now = MIDI_HW_NOW();
    s->readAt = now;
    MIDI_HW_BARRIER();
    s->rdrFull = 0;
    MIDI_HW_BARRIER();                     // (core 1 fills the ring, then looks at rdrFull: one of us sees the other)
    if (s->head != s->tail) MIDI_HW_ALARM(SL_ALARM_RX, now);
  }
  return b;
}

SL_FUNC void slCommand(MidiState* s, uint8_t v) {
  if ((s->sl.cmd & SL_DTR) && !(v & SL_DTR)) { s->rdrFull = 0; s->flush = 1; }
  MIDI_HW_BARRIER();
  s->sl.cmd = v;
  MIDI_HW_BARRIER();
  slLines(s);
  MIDI_HW_ALARM(SL_ALARM_CMD, MIDI_HW_NOW());      // what that lets through: core 1's side of it
}

// $DE00-$DFFF (core 0). (No switch: its table would be a constant in memory.)
MIDI_INLINE uint8_t slRead(MidiState* s, uint16_t addr) {
  if (addr == 0xDE01) return slStatus(s);
  if (addr == 0xDE00) return slData(s);
  if (addr == 0xDE02) return s->sl.cmd;
  if (addr == 0xDE03) return s->sl.ctrl;
  return 0xFF;
}
MIDI_INLINE void slWrite(MidiState* s, uint16_t addr, uint8_t v) {
  if ((addr >> 8) != 0xDE) return;
  const uint8_t r = (uint8_t)addr;
  if (r == 0) slSend(s, v);
  else if (r == 1) slCommand(s, (uint8_t)((s->sl.cmd & 0xE0) | SL_NO_RX_IRQ));         // the programmed reset
  else if (r == 2) slCommand(s, v);
  else if (r == 3) { s->sl.ctrl = v; s->sl.period = s->sl.periods[v & 15]; }
}

// Core 1
SL_FUNC void slAlarm(MidiState* s, int n) {
  if (n == SL_ALARM_RX) slDeliver(s);
  else if (n == SL_ALARM_TX) {
    if ((s->sl.cmd & SL_RTS_MASK) != SL_TX_IRQ) return;
    if (!MIDI_HW_SERIAL_ROOM()) { MIDI_HW_ALARM(SL_ALARM_TX, MIDI_HW_NOW() + 1000u); return; }
    slRaise(s);
    slLines(s);
  } else if (n == SL_ALARM_CMD) {
    // Its interrupts on, and what they are for is there already
    const bool rx = s->rdrFull && !(s->sl.cmd & SL_NO_RX_IRQ), tx = (s->sl.cmd & SL_RTS_MASK) == SL_TX_IRQ;
    if ((rx || tx) && s->sl.irqSet == s->sl.irqAck) { slRaise(s); slLines(s); }
    slDeliver(s);
  }
}

// The C64's reset, and power on
MIDI_INLINE void slReset(MidiState* s) {
  static const uint32_t DOUBLE_RATE[16] = { 38400, 100, 150, 220, 269, 300, 600, 1200, 2400, 3600, 4800, 7200, 9600, 14400, 19200, 38400 };
  for (int i = 0; i < 16; i++) s->sl.periods[i] = 10000000u / DOUBLE_RATE[i];          // a start, 8 data and a stop bit
  s->sl.cmd = SL_NO_RX_IRQ;
  s->sl.ctrl = 0;
  s->sl.period = s->sl.periods[0];
  s->sl.holding = s->sl.shifting = 0;
  s->rdrFull = 0;
  s->flush = 1;
  s->sl.irqAck = s->sl.irqSet;
  slLines(s);
}
#endif
