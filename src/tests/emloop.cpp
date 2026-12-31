// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdio.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "pico/multicore.h"
#include "interface/PicoHardware.h"
#include "interface/busAccess.h"
#include "util/Utils.h"

#define CHIPS_IMPL
#include "6502/m6502.h"

#include "util/timeit_ns.h"
#include "util/timeit_ms.h"

const uint32_t TIMEIT_ITERS = 1000000;
TimeItNs testTimer("TEST", TIMEIT_ITERS);
TimeItMs intTimer("INT", 60);
TimeItNs cpuTimer("CPU", TIMEIT_ITERS);
TimeItNs readTimer("RD", TIMEIT_ITERS);
TimeItNs writeTimer("WR", TIMEIT_ITERS / 3);

// #define TEST_TIMING_START   testTimer.start();
// #define TEST_TIMING_STOP    testTimer.stop();
#define TEST_TIMING_START
#define TEST_TIMING_STOP

// #define INT_TIMING_START   intTimer.start();
// #define INT_TIMING_STOP    intTimer.stop();
#define INT_TIMING_START
#define INT_TIMING_STOP

// #define CPU_TIMING_START   cpuTimer.start();
// #define CPU_TIMING_STOP    cpuTimer.stop();
#define CPU_TIMING_START
#define CPU_TIMING_STOP

// #define READ_TIMING_START  readTimer.start();
// #define READ_TIMING_STOP   readTimer.stop();
#define READ_TIMING_START
#define READ_TIMING_STOP

// #define WRITE_TIMING_START writeTimer.start();  
// #define WRITE_TIMING_STOP  writeTimer.stop();
#define WRITE_TIMING_START
#define WRITE_TIMING_STOP

// Read from memory for emulator.
uint8_t readFromC64(uint16_t addr) {
  if ( ((addr & 0xF000) == 0xD000) ) {
    return readIOByte(addr);
  } else {
    return readByte(addr);
  }
}

// Write byte for emulator.
void writeToC64(uint16_t addr, uint8_t val) {
  if ( ((addr & 0xF000) == 0xD000) ) {
    writeIOByte(addr, val);
  } else {
    writeByte(addr, val);
  }
}

//#define M6502_IN_USE

static void __not_in_flash_func(testEmulatorRunLoop)() {

  uint64_t pins;
#ifdef M6502_IN_USE
  // create a new CPU_6510 compatible emulation. 
  LOG("Create 6510 processor in RESET state...\n");

  m6502_desc_t config = {
    true, //bool bcd_disabled              /* set to true if BCD mode is disabled */
    NULL, // m6510_in_cb,                  /* NOTE we don't call m6510_iorq() so don't need most of this struct! */
    NULL, // m6510_out_cb,
    NULL, // void* m6510_user_data         /* optional callback user data */
    0xFF, //uint8_t m6510_io_pullup        /* IO port bits that are 1 when reading */
    0xFF  //uint8_t m6510_io_floating      /* unconnected IO port pins */    
  };

  LOG("RUN virtual 6510 processor...");
  m6502_t cpu;
  pins = m6502_init(&cpu, &config);
  LOG("started.\n");
#else
  uint8_t ins = 0;
  uint8_t test = 0;
#endif

  while (true) {    

    CPU_TIMING_START
#ifdef M6502_IN_USE
    pins = m6502_tick(&cpu, pins); // ns: avg=276, min=176, max=378, last=317
#else
    switch (ins & 0x03) { // LSB only
    
        // IO

        case 0: {
            // Request Read I/O.
            pins = M6502_RW;
            M6502_SET_ADDR(pins, 53280);
            break;
        }
        case 1: {
            // WRITE I/O.
            pins = 0;
            M6502_SET_ADDR(pins, 53280);
            M6502_SET_DATA(pins, test);
            break;
        }

        // RAM

        case 2: {
            // Request Read Mem.
            pins = M6502_RW;
            M6502_SET_ADDR(pins, 0x2001);
            break;
        }
        case 3: {
            // WRITE RAM.
            pins = 0;
            M6502_SET_ADDR(pins, 0x2001);
            M6502_SET_DATA(pins, test);
            break;
        }
    }

    test++;

    ins++;
    sleep_ns(335); // max before < 985248 Hz.  ALL cases.

    //sleep_ns(500); // max before < 985248 Hz.  WRITE IO.
    //sleep_ns(500); // max before < 985248 Hz. WRITE RAM
    
    //sleep_ns(390); // max before < 985248 Hz. READ IO
    //sleep_ns(380); // max before < 985248 Hz. READ RAM

#endif
    CPU_TIMING_STOP

    // extract 16-bit address from pin mask
    const uint16_t addr = M6502_GET_ADDR(pins);

    // perform memory access
    if (pins & M6502_RW) {
        M6502_SET_DATA(pins, readFromC64(addr));
    }
    else {
        // a memory write
        WRITE_TIMING_START
        writeToC64(addr, M6502_GET_DATA(pins)); // ns: avg=117, min=117, max=160, last=117
    }      
  }
}

static volatile io_irq_ctrl_hw_t* irq_ctrl_base;

static void __not_in_flash_func(emulator_core1_entry)() {

  // IMPORTANT
  irq_ctrl_base = get_core_num() ? &iobank0_hw->proc1_irq_ctrl : &iobank0_hw->proc0_irq_ctrl;

  testEmulatorRunLoop();
}

void __not_in_flash_func(runTestEmulator)() {
  
  LOG("C64 booted - we own the bus.\n");

  LOG("NOTE Pico is running at clk_sys = %d KHz\n", frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_SYS));
  
  // Handoff to the 2nd core so we can keep Interrupts as normal for USB processing etc.
  multicore_launch_core1(emulator_core1_entry);

  while (true);
}