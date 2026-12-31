// SPDX-License-Identifier: GPL-3.0-or-later
// Boot mode PASSIVE (options menu): the C64's own 6510 runs, the Pico only sniffs the bus and is the REU.
// Core 1 watches every bus cycle (pio_sniff_bus.pio) and answers reads of the REU registers at $DF00. A DMA
// takes the bus from the 6510 with _DMA (commenceDMA() -> ownBuses()) and hands it back afterwards.
//
// HARDWARE: _IO2 is on GPIO 9 (read by getBusTx()); GPIO 22 is always _NMI.

#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/structs/sio.h"
#include "util/logging.h"
#include "util/scrn_utils.h"
#include "interface/busAccess.h"
#include "REU/reu.h"
#include "pio_ba_monitor.pio.h"
#include "remote.h"
#include "tusb.h"
#include "settings.h"
#include "passiveRom.h"

extern bool REU_ENABLED;

static volatile bool passiveWelcomePending = false;
// Diagnosis (console 'r' on core 0).
static volatile uint32_t regReads = 0, regReadsLate = 0, regWrites = 0, ff00Triggers = 0;
static bool passiveREUOK = false;

// The REU's _IRQ: GPIO 21 as an open collector output (pulled LOW or released).
static void reuIntTriggeredPassive(bool setOrClear) {
  gpio_set_dir(_IRQ, setOrClear);  // Output LOW (value preset to 0) or input (released, pulled up by the C64).
}

// 6510 READ. _io2 LOW: $DF00-$DFFF with I/O banked in, so it's ours.
static inline void __not_in_flash_func(handleRead)(uint16_t address, bool _io2) {
  if (!_io2) {
    const uint8_t value = preReadREURegister(address);
    // During the read_window instruction's delay the SM's PC already shows the next one (mov x, null); the
    // PULL after it is the deadline.
    const uint32_t pc = pio_sm_get_pc(sniffBusPIO, sbSM);
    if (pc == sniffReadWindowPC || pc == sniffReadWindowPC + 1) {
      setDataForReadResult(value);
      // Did the sniffer take it (its TX FIFO empties) or had it already passed its PULL (it then pushes its end
      // of cycle sample, and drops our answer at the start of the next cycle)? Either way stay in step with it.
      while (true) {
        if (!pio_sm_is_rx_fifo_empty(sniffBusPIO, sbSM)) {
          (void)getBusReadValue();
          regReadsLate++;
          break;
        }
        if (pio_sm_is_tx_fifo_empty(sniffBusPIO, sbSM)) {
          postReadREURegister(address);
          regReads++;
          break;
        }
      }
    } else {
      // Too late: the sniffer is past its PULL. Queuing it now would drive it onto the bus for the next READ
      // (whatever address that is). Drop it (this read sees open bus) and collect the sniffer's second sample.
      regReadsLate++;
      (void)getBusReadValue();
    }
  } else {
    (void)getBusReadValue();  // Not ours: collect what was read.
    // The KERNAL's start-up banner: show ours too (once). Bus reads of $E444 are opcode fetches in practice.
    if (address == 0xE444 && passiveWelcomePending) {
      passiveWelcomePending = false;
      welcome(passiveREUOK, REU_ENABLED, false, true);
    }
  }
}

// 6510 WRITE.
static inline void __not_in_flash_func(handleWrite)(uint16_t address, uint8_t data, bool _io2) {
  if (!_io2) {
    regWrites++;
    writeREURegister(address, data);
  } else if (address == 0xFF00) {
    if (reuFF00Decode()) ff00Triggers++;  // A DMA armed for an $FF00 write (REU command bit 4 clear) starts now.
  }
}

static void __not_in_flash_func(monitorBus)() {
  uint16_t address;
  uint8_t data;
  bool _io2;
  while (true) {
    if (getBusTx(address, data, _io2)) {
      handleRead(address, _io2);
    } else {
      handleWrite(address, data, _io2);
    }
  }
}

// Hand the C64 back to its 6510 (reset), with the REU on the bus if enabled. Called with the bus owned.
// Never returns.
void runPassiveMode(bool reuEnabled) {
  REU_ENABLED = reuEnabled;
  bool reuOK = false;
  if (REU_ENABLED) {
    // The REU's DMA writes wait for the BA monitor's BA_low (REU/reu.cpp): pio0 SM1's ba_monitor here.
    extern const volatile uint32_t* reuBaPcReg;
    extern uint32_t reuBaKnownPC;
    extern int bmPioOffsetSM1;
    reuBaPcReg = &emulatorPIO->sm[sm + 1].addr;
    reuBaKnownPC = (uint)bmPioOffsetSM1 + ba_monitor_offset_BA_low;
    LOG("Init REU...\n");
    reuOK = initREU(&writeByte, &readByteRequest, &readByteResult, &reuIntTriggeredPassive);
    if (!reuOK) {
      LOG("REU RAM failed: passive mode without the REU\n");
      REU_ENABLED = false;
    }
  }

  // _IRQ: open collector output driven by SIO (it's a PIO input in the active modes).
  gpio_init(_IRQ);
  gpio_put(_IRQ, false);
  gpio_set_dir(_IRQ, false);

  assertResetLine(true);
  sleep_ms(10);

  // The bus service (passiveRom.h): the REU, SHIFT+SHIFT+INST/DEL, and a library KERNAL / BASIC through Ultimax.
  // False if the PIOs are taken (the VIC feed): monitorBus() as before.
  const bool romMode = passiveRomSetup(REU_ENABLED, reuOK);
  if (REU_ENABLED && !romMode) {
    restartPassivePIO();
    passiveREUOK = reuOK;
  }

  freeBuses();  // _DMA released; the sniffer gets the GPIOs (if initialised).

  if (romMode) {
    multicore_launch_core1(passiveRomCore1);
  } else if (REU_ENABLED) {
    passiveWelcomePending = true;
    multicore_launch_core1(monitorBus);
  }

  LOG("PASSIVE mode: real 6510, REU %s\n", REU_ENABLED ? "enabled" : "off");
  assertResetLine(false);

  // Core 0 is free in passive mode: the console. 'l' the log since boot, 'r' passive REU counters and DMAs.
  while (true) {
    tud_task();  // USB: no background task (CMakeLists.txt)
    const int ch = getchar_timeout_us(0);
    if (ch < 0) {
      if (romMode) {
        passiveRomShadow(2000);  // core 0 follows the 6510 (core 1 answers the bus)
        passiveRomKeys();        // typed keys: the KERNAL's hook in (or out)
        if (passiveRomMenuKeys()) passiveRomMenuReboot();  // SHIFT+SHIFT+INST/DEL held: the options menu
      } else {
        sleep_ms(1);
      }
      continue;
    }
    if (!remoteInLine() && passiveRomConsole(ch, romMode)) continue;  // '>' typing, 'v' the screen
    if (ch >= 0 && remoteConsoleChar(ch)) {  // '!' commands (remote.h)
      if (remoteReboot != REMOTE_REBOOT_NONE) {
        if (remoteReboot == REMOTE_REBOOT_MENU) setMenuRebootMarker(true);
        busy_wait_ms(50);  // lets USB send the reply
        picoReboot(remoteReboot);
      }
      continue;
    }
    if (ch == 'l') {
      logPrintBuffer();
    } else if (ch == 'p' && romMode) {
      passiveRomStats();
    } else if (ch == 'r') {
      printf("\nPassive REU: register reads %lu (late, dropped: %lu), writes %lu, $FF00 triggers %lu\n",
             (unsigned long)regReads, (unsigned long)regReadsLate, (unsigned long)regWrites,
             (unsigned long)ff00Triggers);
      printREUDMAStats();
    }
  }
}
