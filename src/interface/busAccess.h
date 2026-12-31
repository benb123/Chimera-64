// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef CPU_COMMON_H
#define CPU_COMMON_H

//#define PIO_TESTER

#include "PicoHardware.h"
#include "hardware/pio.h"
#include "../util/Utils.h"
#include "../util/logging.h"
#include "../util/FIFO4.h"

extern volatile bool doBusMasterOps;

extern uint8_t ram[64 * 1024];
extern bool LOGRAM;

extern FIFO4 fifo4;

// Becomes 1 when READ/WRITE is about to start for CPU cycle.
#define IRQ_RW_BEGIN    2 

// Becomes 1 is WRITE is blocked (3 cycles after BA low)
#define IRQ_WR_BLOCKED	1 

//#define ACK_WRITES

extern void initCommonPins();
extern uint8_t readDataLines();
extern void setDataLines(uint8_t val);
extern void setAddressLines(uint16_t addr);
extern void setOverclock();

extern void initActivePIO();
extern bool ownBuses(); // Return true if the bus wasn't already owned and is now or false it was already owned.
extern void freeBuses(bool reu = false);
extern void waitBusAvailable();
extern void setSELxLines(SEL_MODE mode, bool delay = true);
extern void assertResetLine(bool assert = true);
extern void releaseResetForInput();

extern volatile SEL_MODE SELxMode; // See busAccess.cpp

extern volatile bool busOwned;
extern volatile bool doBusMasterOps;

const uint8_t sm = 0;

// NOTE: see vreg_set_voltage() calls also in busAccess.cpp
const float PIO_CYCLE_NS = 12.0f; // each tick of the PIO clock in ns.
// A whole number of clk_sys cycles per PIO cycle: 6 at 480MHz = 12.5ns. A fractional divider (5.76 = 12ns) jitters
// the PIO's cycles (5 or 6 clocks) against PHI2: ~1 boot in 4 the 1MHz CPU's ops just missed IRQ_RW_BEGIN and lost
// a cycle each (788-907 jiffies, not 678; which boots, changed with code layout). The PIO delays that place the bus
// timing were tuned at 12ns and are scaled for 12.5ns (ba_monitor's nop, rd_wr's BA sample): unscaled, 12.5ns moved
// it enough for Armalyte's title screen to self-destruct (7f6c7b2).
const float clkdiv = (float)(int)(PIO_CYCLE_NS / (1.0f / CLK_MHZ) / 1000.0f + 0.5f);
//const float   clkdiv = 6.0f; // i.e. ~12ns per PIO clock cycle (@ 500Mhz)

// See 6510.cpp
const PIO emulatorPIO = pio0;

// Functions are inline for performance reasons and the fact they they are so simple.

inline void settleDelay() {
        // ~10ns settle time.
      __asm volatile ("nop":); // nop == ~2.17ns at 440Mhz, 2ns at 500Mhz.
      __asm volatile ("nop":);
      __asm volatile ("nop":);
      __asm volatile ("nop":);
      __asm volatile ("nop":);
}

inline void DataLinesAsInputs() {
  gpio_set_dir_in_masked64(0xFFULL << DATA_LSB);
}

inline void DataLinesAsOutputs() {
  gpio_set_dir_out_masked64(0xFFULL << DATA_LSB);
}

inline void AddressLinesAsInputs() {
  gpio_set_dir_in_masked64(0xFFFFULL << ADDR_LSB);
}

inline void AddressLinesAsOutputs() {
  gpio_set_dir_out_masked64(0xFFFFULL << ADDR_LSB);
}

// This state is where we are sniffing the busses and letting the C64 run unimpacted.
// NOTE the Address and Data lines should be set to inputs here!
inline void selectReadOnly(bool doDelay = true) {
  setSELxLines((SEL_MODE)SEL_NOP, doDelay);
}

inline SEL_MODE getSELxLines() {
  return SELxMode;
}

// When PHI2 is LOW, a VIC-II cycle is in progress.
inline void waitPHI2Low() {
   while (gpio_get(PHI2));
}

// When PHI2 is HIGH, a 6510 cycle is in progress.
inline void waitPHI2High() {
   while (!gpio_get(PHI2));
}

// BA is pulled LOW on VIC-II cycles (PHI2 LOW) and returns HIGH also on VIC-II cycles.
inline void waitBAHigh() {
  while (!gpio_get(BA));
}

inline void wait6510BusAllowed() {
  while ( (gpio_get_all() & ((1 << BA) | (1 << PHI2))) != ((1 << BA) | (1 << PHI2)) ); // Has access
}

// Wait n full HIGH edges
//   _1_   _2_   _3_
// __   ___   ___   _

inline void delayClocks(int16_t clocks) {
  uint32_t status = save_and_disable_interrupts();    
  
  // Exclude the current 1/2 cycle if already HIGH.
  while (gpio_get(PHI2));

  do {
    while (!gpio_get(PHI2));
    while (gpio_get(PHI2));
  } 
  while (--clocks >= 0);

  restore_interrupts(status);
}

// Wait n full clocks where the 6510 has access.
inline void delay6510ActiveClocks(int16_t clocks) {
  uint32_t status = save_and_disable_interrupts();
  
  // Exclude the current 1/2 cycle if already HIGH.
  while (gpio_get(PHI2));

  do {
    while ( (gpio_get_all() & ((1 << BA) | (1 << PHI2))) != ((1 << BA) | (1 << PHI2)) ); // No access
    while (gpio_get(PHI2));
  } while (--clocks >= 0);

  restore_interrupts(status);
}

//	25..10: A15 A14 A13 A12 A11 A10 A9 A8 A7 A6 A5 A4 A3 A2 A1 A0 
//	1:     _GAME (0 for IO, 1 for RAM/ROM)
inline uint32_t MK_ADDRESS(uint16_t a, bool io) {
  return (a << 10) | (io ? 0 : BIT(1));
}

//	9..2:  D7-D0
//	1:     _GAME (0 for IO, 1 for RAM/ROM)
//  0:      READ (0)/WRITE (1)
inline constexpr uint32_t MK_DATA_WRITE(uint8_t d) {
    return (((uint32_t)d) << 2) | BIT(0);
}

/*

  Kernal ROM Code example of queuing with sync reads

  STA $0800 R R R W
  LDA $0800 R R R R

 8 R ($0800)    <- LAST
 7 R (DUMMY ROM)
 6 R (DUMMY ROM)
 5 R (DUMMY ROM)
 4 W ($0800)
 3 R (DUMMY ROM)
 2 R (DUMMY ROM)
 1 R (DUMMY ROM) <- FIRST

*/

/*
	READ Format:
  31..27: 0 (unused)
	25..10: A15 A14 A13 A12 A11 A10 A9 A8 A7 A6 A5 A4 A3 A2 A1 A0 
	9..2:   D7-D0 (0/ignored)
	1:     _GAME (0 for IO, 1 for RAM/ROM)
	0:      0 for READ
  */

const int8_t DQ_READ_VALUE = -10;       // Actual READ value from FIFO
const int8_t DQ_DUMMY_WRITE_VALUE = -9; // ACK write from FIFO

// Async form.
// Note that read will be queued after any outstanding writes in progress.
// RDY (BA) stalls of READs are done by the PIO itself (see pio_rd_wr_byte.pio).
inline void queueRead(uint32_t op) {
  pio_sm_put_blocking(emulatorPIO, sm, op);
}

inline void readByteRequest(uint16_t addr) {
  queueRead(MK_ADDRESS(addr, false));
  fifo4.put(DQ_READ_VALUE);
}

// Async form.
// Note that read will be queued after any outstanding writes in progress.
inline void readIOByteRequest(uint16_t addr) {
  queueRead(MK_ADDRESS(addr, true));
  fifo4.put(DQ_READ_VALUE);
}

// When the ROMs are read from RAM async, we need to return the byte we fetched from RAM in readByteResult()...
inline void syncReadInject(uint16_t addr, uint8_t inject) {
  queueRead(MK_ADDRESS(addr, false));
  fifo4.put(inject);
}

// Every READ (and SAMPLE op) result from the PIO is 11 bits, sampled at the PHI2 HIGH->LOW edge
// that ends its cycle (GPIO 21..31): D7..D0 _GAME _NMI _IRQ.
#define BUS_SAMPLE_IRQ_HIGH   0x001u  // _IRQ pin HIGH (not asserted)
#define BUS_SAMPLE_NMI_HIGH   0x002u  // _NMI pin HIGH (not asserted)
#define BUS_SAMPLE_DATA_SHIFT 3

// The SAMPLE op: all 1s, which no READ/WRITE word uses (bits 26..31 are always 0 for those).
// It costs no bus cycle: the PIO samples straight away, or just after the end of a WRITE still queued.
#define PIO_SAMPLE_OP 0xFFFFFFFFu

// The last READ/SAMPLE result (core 0 only). Its _IRQ/_NMI bits are what the 6510 would have
// latched during that cycle's PHI2 HIGH.
extern uint32_t lastBusSample;
// _NMI was seen LOW while waiting for a $DD0D READ's result: a pulse shorter than a cycle (an NMI acknowledged by
// that read in the cycle the CIA raised it) that the end of cycle sample misses. The 6510's NMI edge detector catches
// it (VICE irq-ackn-bug/cia2new). Only watched when nmiPulseWatch is set as the read is queued: one more instruction
// in every read's wait loop made the next op late now and then (681-683 jiffies, not 678). Core 0 only; cleared by
// the CPU's NMI poll.
extern bool nmiPulseSeen, nmiPulseWatch;

// A READ whose result hasn't been collected yet (the last C64->REU DMA byte, so the CPU can carry on
// straight after the DMA). Results come back in order, so it is collected before any later result.
// See reu.cpp. Core 0 only.
extern bool deferredReadPending;
extern void collectDeferredRead();

// True if BA was seen LOW while waiting for the last READ result, i.e. the PIO held it (RDY stall).
// The 6510 keeps latching IRQ/NMI during a stall, so the CPU core re-polls when the last cycle of an
// instruction was a stalled READ (see W65_BOUNDARY_HOOK in emulator6510.cpp). Core 0 only.
extern bool lastReadStalled;
// _IRQ/_NMI (BUS_SAMPLE_* format) as last seen while BA was still LOW during that stall: what the 6510
// latched in the last stalled cycle (the lines only change ~150-200ns into PHI1, after BA has risen).
extern uint32_t stallBusSample;
extern uint32_t rdWrWaitPC;

// Keyboard snooping for the SHIFT+SHIFT+INST/DEL reset (emulator.cpp): set when the read just queued is of
// CIA1 port B ($DC01), so its result is passed to kbdObserve(). Core 0 only.
extern bool kbdReadPending;
extern uint8_t kbdObserve(uint8_t portB);  // returns the value the CPU sees (virtual keys, emulator.cpp)

// Async form.
inline uint8_t readByteResult() {
  if (__builtin_expect(deferredReadPending, 0)) collectDeferredRead();
  // A READ was held by RDY if, while we wait for it, the PIO is back at wait_rw_begin with BA LOW. Just
  // "BA LOW while waiting" is not enough: for most sprites BA falls late in PHI2, after the PIO already
  // decided not to stall, and before the result is pushed (a random false stall, VICE irqdma test6).
  // _IRQ/_NMI for the re-poll: what was there during a stalled PHI2 HIGH (when the 6510 latches), else
  // the first stalled sample seen.
  bool baSeenLow = false;
  bool phi2Sample = false;
  if (__builtin_expect(nmiPulseWatch, 0)) {  // (BA isn't watched until _NMI goes LOW: a stall here is missed)
    nmiPulseWatch = false;
    while (pio_sm_is_rx_fifo_empty(emulatorPIO, sm))
      if (!(sio_hw->gpio_in & (1u << _NMI))) { nmiPulseSeen = true; break; }
  }
  while (pio_sm_is_rx_fifo_empty(emulatorPIO, sm)) {
    const uint32_t g = sio_hw->gpio_in;   // GPIO 0..31: PHI2, BA, _IRQ, _NMI
    if (!(g & (1u << BA)) && emulatorPIO->sm[sm].addr == rdWrWaitPC) {
      const bool phi2 = (g & (1u << PHI2)) != 0;
      if (phi2 || !phi2Sample) {
        stallBusSample = ((g & (1u << _IRQ)) ? BUS_SAMPLE_IRQ_HIGH : 0) | ((g & (1u << _NMI)) ? BUS_SAMPLE_NMI_HIGH : 0);
        phi2Sample |= phi2;
      }
      baSeenLow = true;
    }
  }
  const uint32_t raw = pio_sm_get(emulatorPIO, sm);
  lastReadStalled = baSeenLow;
  lastBusSample = raw;
  const uint8_t value = (uint8_t)(raw >> BUS_SAMPLE_DATA_SHIFT);
  int16_t rvalue = fifo4.get();
  uint8_t result = rvalue < 0 ? value : (uint8_t)rvalue;
  if (__builtin_expect(kbdReadPending, 0)) {
    kbdReadPending = false;
    result = kbdObserve(result);
  }
  return result;
}

// Sample _IRQ/_NMI at the end of the last queued bus op (blocks until that op has finished).
// Only call with no READ results outstanding.
inline uint32_t sampleBusAfterLastOp() {
  if (__builtin_expect(deferredReadPending, 0)) collectDeferredRead();
  pio_sm_put_blocking(emulatorPIO, sm, PIO_SAMPLE_OP);
  lastBusSample = pio_sm_get_blocking(emulatorPIO, sm);
  return lastBusSample;
}

inline bool readByteAvailable() {
  return pio_sm_is_rx_fifo_empty(emulatorPIO, sm);
}

// In order to read the real I/O space, we need to assert the _GAME line. The 6510 I/O port is currently
// set to all RAM config (CHAREN = 1, HIRAM = 0, LORAM = 0).
inline uint8_t readIOByte(uint16_t addr) {
  readIOByteRequest(addr);
  // Raw: D7 D6 D5 D4 D3 D2 D1 D0
  return readByteResult(); // could be an injected byte
}

// Note that read will be queued after any outstanding writes in progress.
inline uint8_t readByte(uint16_t addr) {
  readByteRequest(addr);
  return readByteResult(); // could be an injected byte
}

/*
; WRITE Format: 
  31..28: 0 (unused).
	25..10: A15 A14 A13 A12 A11 A10 A9 A8 A7 A6 A5 A4 A3 A2 A1 A0 
	9..2:   D7-D0
	1:     _GAME (0 for IO, 1 for RAM/ROM)
	0:      1 for WRITE
*/

#ifdef PIO_TESTER  
inline void writePIOTester(uint32_t gpios) {
  pio_sm_put_blocking(emulatorPIO, sm, gpios);
}
#endif

// In order to write the real I/O space, we need to assert the _GAME line. The 6510 I/O port is currently
// set to all RAM config (CHAREN = 1, HIRAM = 0, LORAM = 0).
inline void writeIOByte(uint16_t addr, uint8_t b) {
  uint32_t item = MK_ADDRESS(addr, true) | MK_DATA_WRITE(b);
  pio_sm_put_blocking(emulatorPIO, sm, item);
#ifdef ACK_WRITES
  fifo4.put(DQ_DUMMY_WRITE_VALUE);
#endif
}

inline void writeByte(uint16_t addr, uint8_t b) {
  uint32_t item = MK_ADDRESS(addr, false) | MK_DATA_WRITE(b);
  pio_sm_put_blocking(emulatorPIO, sm, item);
#ifdef ACK_WRITES
  fifo4.put(DQ_DUMMY_WRITE_VALUE);
#endif
}

inline void waitWriteCompleted() {
#ifdef ACK_WRITES
  // For every write we expect an ACK junk byte.
  pio_sm_get_blocking(emulatorPIO, sm);
  fifo4.get();
#else
  waitPHI2High();
  waitPHI2Low();
#endif
}

// ------ Passive mode functions -------

// GPIO READ/WRITE FORMAT (GPIO 19..47):
// 28..13 A15 .. A0
// 12.. 5 D7  .. D0
// 4      _GAME (unused)
// 3      _NMI (unused)
// 2      _IRQ (unused)
// 1      unused
// 0      RD
// Every cycle pushes twice: the address early in PHI2 HIGH, then (READ: unless answered) the bus at its end.

const PIO sniffBusPIO = pio2;
extern int sbSM;

extern void initPassivePIO();
extern void restartPassivePIO();
extern uint32_t sniffReadWindowPC;  // answer a READ only while the sniffer SM is still at this PC  // Init if needed and reset the sniffer SM (stopped; freeBuses() starts it).

// Return: true for READ. false for WRITE (writtenData set). _io2: the _IO2 line (LOW = $DF00-$DFFF with I/O
// mapped in: the REU's). _IO2 is on GPIO 9, outside the sniffer's window: read it here while PHI2 is HIGH,
// after the address push. Only for $DFxx (it can't be LOW otherwise), polled a little as it follows the
// address decode. For a READ the caller then answers (setDataForReadResult()) or collects (getBusReadValue()).
inline bool getBusTx(uint16_t& address, uint8_t& writtenData, bool& _io2) {
    uint32_t value = pio_sm_get_blocking(sniffBusPIO, sbSM);
    address = (value >> 13);
    const bool read = value & BIT(0);
    bool io2Low = false;
    if ((address >> 8) == 0xDF) {
      for (int i = 0; i < 32 && !io2Low; i++) io2Low = !(sio_hw->gpio_in & BIT(_IO2));
    }
    _io2 = !io2Low;
    if (!read) {
      value = pio_sm_get_blocking(sniffBusPIO, sbSM);  // the data, at the end of PHI2 HIGH
      writtenData = (value >> 5) & 0xFF;
    }
    return read;
}

inline void setDataForReadResult(uint8_t data) {
  // 0x00 will be a non-zero value.
  pio_sm_put_blocking(sniffBusPIO, sbSM, 0x100 | data);
}

// If we don't respond with a value, we must read the value that was read.
inline uint8_t getBusReadValue() {
    uint32_t value = pio_sm_get_blocking(sniffBusPIO, sbSM);
    return (value >> 5) & 0xFF;
}

#endif
