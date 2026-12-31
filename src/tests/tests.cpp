// SPDX-License-Identifier: GPL-3.0-or-later

#include <ctype.h>
#include <stdint.h>
#include "interface/busAccess.h"
#include "REU/reu.h"
#include "tests.h"
#include "../util/logging.h"
#include <math.h>

#define LOW_LEVEL_RW

const unsigned long testCount = 50000;

extern uint8_t readFromC64(uint16_t addr);
extern void writeToC64(uint16_t addr, uint8_t val);

// Remember ROM must be read from Pico memory but stll synced to bus.
#define ROM_READ_BYTE_VR(addr) readFromC64(addr); readByteResult();
#define READ_BYTE_VR(addr) readFromC64(addr); readByteResult();
#define WRITE_BYTE_VR(addr, data) writeToC64(addr, data); waitWriteCompleted();

#define READ_BYTE_REU(addr) readREURegister((uint8_t)addr)
#define WRITE_BYTE_REU(addr, data) writeREURegister((uint8_t)addr, data)

// If testing accelerator mode.
#define PIO_MODE

#ifdef LOW_LEVEL_RW 
  #ifdef PIO_MODE
    #define READ_BYTE(addr) readByte(addr)
    #define WRITE_BYTE(addr, data) writeByte(addr, data); waitWriteCompleted();
    #define IO_READ(addr) readIOByte(addr)
    #define IO_WRITE(addr, data) writeIOByte(addr, data); waitWriteCompleted();

  #else
    extern void writeByteToC64NonPIO(uint16_t addr, uint8_t val);
    extern uint8_t readByteFromC64NonPIO(uint16_t addr);
    #define READ_BYTE(addr) readByteFromC64NonPIO(addr)
    #define WRITE_BYTE(addr, data) writeByteToC64NonPIO(addr, data);
    #define IO_READ(addr) readByteFromC64NonPIO(addr)
    #define IO_WRITE(addr, data) writeByteToC64NonPIO(addr, data)
  #endif
#else
    #define READ_BYTE(addr) READ_BYTE_VR(addr)
    #define WRITE_BYTE(addr, data) WRITE_BYTE_VR(addr, data)
#endif

// NOTE! This can't work in Emulator mode as only RAM is mapped in (carts are copied to RAM)
void testKernalROMAndCartReadsVirtual(bool test8KCart) {
    LOG("testKernalROMAndCartReadsVirtual() - No values reported after this line is good!\n");
    uint8_t val;
    for (uint32_t i = 0; i < 1000000 * 3; i++) {

      val = ROM_READ_BYTE_VR(0xFFFC); // Should be 0xE2 from kernal.
      if (val != 0xE2) {
        LOG("%x != 0xE2 ", val);
      }
      
      //sleep_ms(1);

      if (test8KCart) {
        val = ROM_READ_BYTE_VR(0x8004); 
        if (val != 0xC3) {
            LOG("%x != 0xC3 ", val);
        }
        
        //sleep_ms(1);

        val = ROM_READ_BYTE_VR(0x8005); // Should be a B/0x42 if Cart present.
        if (val != 0xC2) {
            LOG("%x != 0xC2 ", val);
        }

        //sleep_ms(1);

        val = ROM_READ_BYTE_VR(0x8006); // Should be a M/0x4D if Cart present.
        if (val != 0xCD) {
            LOG("%x != 0xCD ", val);
        }
      }

      //sleep_ms(1);
    }
}

// MAKE SURE YOU DON'T HAVE A KERNEL ULTIMAX MODE CART IN LIKE JUPITER LANDER!!! You will be scratching your head.
void testReadRAM() {
    uint16_t addr = 0x1234;
    uint8_t expected = 0xA5;

    uint16_t addr2 = 0x4321;
    uint8_t expected2 = 0x5A;

    LOG("Write to memory loc %04x value %02x\n", addr, expected);
    WRITE_BYTE(addr, expected);

    LOG("Write to a different memory loc %04x value %02x\n", addr2, expected2);
    WRITE_BYTE(addr2, expected2);

    sleep_us(1);
    LOG("Read addr %04x back as the expected value and a second location %04x.\n", addr, addr2);
    for (unsigned long i =0; i < testCount * 10; i++) {

      uint8_t read = READ_BYTE(addr);
      if (read != expected) {
        LOG("%x != expected %x\n", read, expected);
      }

      // Read somewhere else.
      uint8_t read2 = READ_BYTE(addr2);
      if (read2 != expected2) {
        LOG("%x expected %x!\n", read2, expected2);
      }
    }
}

void testWriteRAM() {
    LOG("testWriteRAM - Writing 0x2000 endlessly...\n");
    uint8_t val = 0;
    for (unsigned long i =0; i < testCount * 10; i++) {
      WRITE_BYTE(0x2000, val++);
    }
}

/*
VIC-II Normal/not blanked:

benchmarkReadWriteRAM: 10915 nanos, 0 reads, 0 writes, avg 10.915000 nanos per iteration, avg 10.915000 per op.
benchmarkReadWriteRAM: 1093736 nanos, 0 reads, 1000 writes, avg 1093.735962 nanos per iteration, avg 1093.735962 per op.
benchmarkReadWriteRAM: 1118795 nanos, 1000 reads, 0 writes, avg 1118.795044 nanos per iteration, avg 1118.795044 per op.
benchmarkReadWriteRAM: 2303?69 nanos, 1000 reads, 1000 writes, avg 2210.37119: nanos per iteration, avg 1105.18687? per op.

VIC-II blanked (no badlines)

benchmarkReadWriteRAM: 10915 nanos, 0 reads, 0 writes, avg 10.915000 nanos per iteration, avg 10.915000 per op.
benchmarkReadWriteRAM: 102399? nanos, 0 reads, 1000 writes, avg 1012.283020 nanos per iteration, avg 1012.283020 per op.
benchmarkReadWriteRAM: 10495?7 nanos, 1000 reads, 0 writes, avg 1028.567017 nanos per iteration, avg 1028.565017 per op.
benchmarkReadWriteRAM: 2038446 nanos, 1000 reads, 1000 writes, avg 2038.446045 nanos per iteration, avg 1019.2303X2 per op.
*/

void private_nopBenchmark(const uint iterations) {
    for (uint i = 0; i < iterations; i++) {      
      __asm volatile ("nop":);
    }
}

void private_readBenchmark(const uint iterations) {
    for (uint i = 0; i < iterations; i++) {      
      READ_BYTE(0x1000);
    }
}

void private_writeBenchmark(const uint iterations) {
    for (uint i = 0; i < iterations; i++) {      
      WRITE_BYTE(0x1000, 0xFF);
    }
}

void private_readWriteBenchmark(const uint iterations) {
    for (uint i = 0; i < iterations; i++) {      
      READ_BYTE(0x1000);
      WRITE_BYTE(0x1000, 0xFF);
    }
}

void benchmarkReadWriteRAM(BENCHMARK_OP op) {
    const uint iterations = 1000;
    startStopWatchTicks();
    switch (op) {
      case nop:
        private_nopBenchmark(iterations);
        break;
      case read:
        private_readBenchmark(iterations);
        break;
      case write:
        private_writeBenchmark(iterations);
        break;
      case readwrite:
        private_readWriteBenchmark(iterations);
        break;
    }

    int nanos = TicksToNanos(getStopWatchElapsedTicks());
    float nsPerIteration = (float)nanos / (float)iterations;
    float nsPerOp = (op == readwrite) ? (nsPerIteration / 2.0) : nsPerIteration;
    LOG("\nbenchmarkReadWriteRAM: %d nanos, %d reads, %d writes, avg %f nanos per iteration, avg %f per op.\n", 
      nanos, 
      (op == read)  || (op == readwrite) ? iterations : 0, 
      (op == write) || (op == readwrite) ? iterations : 0, 
      nsPerIteration,
      nsPerOp);

}

void testReadWriteRAMTest(bool report) {
    LOG("testReadWriteRAMTest - %s\n", report ? "No values reported after this line is good!" : "error reporting DISABLED!");
    uint8_t val = 0x00;
    for (unsigned long i =0; i < testCount; i++) {

      if (report && ((i & 255) == 0)) LOG(".");
      
      WRITE_BYTE(0x7000, val);

      sleep_us(val);

      WRITE_BYTE(0x3333, val + 1);

      uint8_t read = READ_BYTE(0x7000);

      if (report) {
        // Don't slow down.
        if (val != read) {
          LOG("(1) %x != expected %x\n", read, val);
        }
        read = READ_BYTE(0x7000);
        if (val != read) {
          LOG("(2) %x != expected %x\n", read, val);
        }
        read = READ_BYTE(0x7000);
        if (val != read) {
          LOG("(3) %x != expected %x\n", read, val);
        }
      }

      val++;
    }
}

void checkThreeReads(uint16_t addr, uint8_t val) {

      //IO_WRITE(53280, val & 0x0f); // Change border colour

      uint8_t read = READ_BYTE(addr);
      if (val != read) {
        LOG("%x: (1) %x != expected %x\n", addr, read, val);
      }
      read = READ_BYTE(addr);
      if (val != read) {
        LOG("%x: (2) %x != expected %x\n", addr, read, val);
      }
      read = READ_BYTE(addr);
      if (val != read) {
        LOG("%x: (3) %x != expected %x\n", addr, read, val);
      }
}

void testReadAllRAMTest() {
    LOG("testReadAllRAMTest - look for VICII corruption!\n");
    for (uint i = 0; i < 30; i++) {
        for (uint16_t addr = 2; addr < 0xA000; addr++) {
            READ_BYTE(addr);
        }
    }
}

void testWriteAllRAMTest() {
    LOG("testWriteAllRAMTest - look for VICII corruption!\n");
    for (uint i = 0; i < 30; i++) {
        for (uint16_t addr = 2; addr < 0xA000; addr++) {
            WRITE_BYTE(addr, 0x55);
            WRITE_BYTE(addr, 0xAA);
        }
    }
}

void testReadWriteAllRAMTest() {
    LOG("testReadWriteAllRAMTest - No values reported after this line is good!\n");
    const uint8_t val1 = 0xAA;
    const uint8_t val2 = 0x55;

    //vrEmuMemoryWriteFunction(1, 0x00); // ROMS off.

    // Exclude virtual I/O port... and screen RAM. The ROM and BASIC ROMs are mapped in still...
    for (uint i = 0; i < 10; i++) {
      LOG(".");
      for (uint16_t addr = 2048; addr < 0xA000; addr++) {
        
        IO_WRITE(53280, addr & 0x0F);
        WRITE_BYTE(addr, val1);
        checkThreeReads(addr, val1);

        uint8_t v = IO_READ(53280);
        if ((v & 0x0F) != (addr & 0x0F)) {
          LOG("Addr %d: %d not expected %d!", 53280, v, addr & 0x0F);
          v = IO_READ(53280);
          if ((v & 0x0F) != (addr & 0x0F)) {
            LOG("(2) Addr %d: %d not expected %d!", 53280, v, addr & 0x0F);
          }
        }
        WRITE_BYTE(addr, val2);
        checkThreeReads(addr, val2);
      }
    }

    //vrEmuMemoryWriteFunction(1, 0x07); // ROMS on.

}

// Check for stuck or open address lines...
void testRAMAddressTest() {
    LOG("testRAMAddressTest 1 (address bits 15..12 and 3..0) - No values reported after this line is good!\n");

    //vrEmuMemoryWriteFunction(1, 0x00); // ROMS off.

    // Test that memory is not overlapping repeating due to address lines...
    // First address bits 15..12 and 3..0 are encoded in each byte.
    for (uint16_t addr = 2048; addr < 0xA000; addr++) {
      WRITE_BYTE(addr, ((addr >> 8) & 0xF0) | (addr & 0x0F));
    }

    for (uint16_t addr = 2048; addr < 0xA000; addr++) {
      uint8_t expected = ((addr >> 8) & 0xF0) | (addr & 0x0F);
      checkThreeReads(addr, expected);
    }

    LOG("testRAMAddressTest 2 (address bits 11..8 and 7..4) - No values reported after this line is good!\n");

    // Second address bits 11..8 and 7..4 are encoded in each byte.
    for (uint16_t addr = 2048; addr < 0xA000; addr++) {
      WRITE_BYTE(addr, (addr >> 4) & 0xFF);
    }

    for (uint16_t addr = 2048; addr < 0xA000; addr++) {
      uint8_t expected = (addr >> 4) & 0xFF;
      checkThreeReads(addr, expected);
    }

    //vrEmuMemoryWriteFunction(1, 0x07); // ROMS on.

}


void testCIA(uint16_t ddrb, bool reporting) {  // or DC03 for second CIA
  LOG("testCIA - Writing and Reading the CIA DDRB port %x. Reporting is %s\n", ddrb, reporting ? "enabled" : "DISABLED!");
  uint delay = 0;
  for (unsigned long i =0; i < testCount * 5; i++) {

// NOTE that DD02 is the DDRA for the same CIA that banks the Video Memory (2 bits on that port). 
// THIS CAN CAUSE PUZZLING IMAGE FLICKERING so don't use that one.

    IO_WRITE(ddrb, 0xAA); 

    if (!delay) sleep_us(delay);

    uint8_t val = IO_READ(ddrb);
    if (reporting && (val != 0xAA)) {
      LOG("CIA DDRB %x != expected %x\n", val, 0xAA);
    }
    
    if (!delay) sleep_us(delay);

    IO_WRITE(ddrb, 0x55); 

    if (!delay) sleep_us(delay);

    val = IO_READ(ddrb);
    if (reporting && (val != 0x55)) {
      LOG("CIA DDRB %x != expected %x\n", val, 0x55);
    }

    if (!delay) sleep_us(delay);
  }
}

// TODO: When VICII is enabled either R or W of CIA (or both) has issues!
void testCIAVirtual(uint16_t ddra, bool reporting) {  // or DC02 for second CIA
  LOG("testCIA (virtual mapping) - Writing and Reading the CIA DDRA port %x\n", ddra);
  uint delay = 0;
  for (unsigned long i = 0; i < testCount * 5; i++) {

    WRITE_BYTE_VR(ddra, 0xAA);
    if (delay) sleep_us(delay);

    uint8_t val = READ_BYTE_VR(ddra);
    if (delay) sleep_us(delay);

    if (reporting && (val != 0xAA)) {
      LOG("CIA DDRA %x != expected %x\n", val, 0xAA);
    }
    
    WRITE_BYTE_VR(ddra, 0x55); 
    if (delay) sleep_us(delay);

    val = READ_BYTE_VR(ddra);
    if (delay) sleep_us(delay);

    if (reporting && (val != 0x55)) {
      LOG("CIA DDRA %x != expected %x\n", val, 0x55);
    }
  }
}

const uint8_t cyclesPerLine = 63;

uint8_t getCyclesPerLine(uint16_t raster, uint8_t yScroll, bool dmaEnabled) {  
  if (raster < 0x30) {
    // Top border
    return cyclesPerLine;
  } else if (raster > 0xF7) {
    // Bottom border
    return cyclesPerLine;
  } else {
    if (dmaEnabled && ((raster & 0x07) == yScroll)) {
      // Display area badline to get char data when screen unblanked).
      return (cyclesPerLine - 40 - 3); // 40 for char ptrs and 3 for BA takeover.
    } else {
      return cyclesPerLine;
    }
  }
}

#define RASTER(d011, d012) (((d011 & 0x0080) << 1) | d012)

uint8_t minRaster = 0xFF;
uint32_t cycleCount;

void testVICII(bool blankScreen, uint8_t rasterSkip) {
    
    LOG("testVICII - blankScreen = %d\n", blankScreen);
    uint8_t xScroll = 0x03;
    uint8_t yScroll = 0x03;
    IO_WRITE(0xD016, 0x08 | xScroll);    // plain 40 col mode.
    const uint8_t D011 = 0x08 | yScroll; // text 25 row mode
    IO_WRITE(0xD011, (D011 & ~0x10) | (blankScreen ? 0x00 : 0x10)); // Screen unblanked == DMA contention occurs.
    IO_WRITE(53280, 0x03);
    IO_WRITE(53281, 0x05);
    IO_WRITE(0xD015, 0x00); // All sprites off!

    uint8_t colour = 0;
    uint8_t colour2 = 1;

    // Install raster IRQ on line 1 to test with.
    IO_WRITE(0xD012, 1);
    IO_WRITE(0xD01A, 0x01); // Enable Raster IRQ.

    const uint32_t expectedCyclesFrame = blankScreen ? 
      19656 : 
      (19656 - (25 * 43)); // 18581 cycles with no sprites and text mode badlines.

    LOG("Wait for this raster to start at beginning of line...");
    uint16_t raster = 10;
    while (RASTER(IO_READ(0xD011), IO_READ(0xD012)) != raster);
    raster += 2;
    while (IO_READ(0xD012) != raster);
    cycleCount = raster * cyclesPerLine;

    IO_WRITE(0xD019, 0x01); // Clear any Raster IRQ.
    for (unsigned long i =0; i < testCount / 2; i++) {
      
      // 2 Writes and 2 reads to change border colours.
      IO_WRITE(0xD020, colour & 0x0F ); cycleCount++;
      uint8_t c = IO_READ(0xD020); cycleCount++;
      if (c != (colour | 0xF0)) {
        LOG("%d != %d", c, colour);
      }
      colour++;
      IO_WRITE(0xD021, colour2 & 0x0F ); cycleCount++;
      uint8_t c2 = IO_READ(0xD021); cycleCount++;
      if (c2 != (colour2 | 0xF0)) {
        LOG("%d != %d", c2, colour2);
      }
      colour2++;

      // Test Read for each cycle of the line - 2 as there are writes also.
      uint8_t cycles = getCyclesPerLine(raster, yScroll, !blankScreen) - 8; // The 3 writes and 5 reads.
      uint8_t D011 = IO_READ(0xD011); cycleCount++;
      uint8_t D012 = IO_READ(0xD012); cycleCount++;
      for (uint8_t c = 0; c < cycles; c++) {
        IO_READ(0xD012); cycleCount++;
      }

      uint16_t actualRaster = RASTER(D011, D012);
      // if (abs(actualRaster - raster) > 1) {
      //   LOG("%d v %d,", actualRaster, raster);
      // }

      bool rasterIrq = (IO_READ(0xD019) & 0x01) == 0x01; cycleCount++;
      IO_WRITE(0xD019, 0x01); cycleCount++; // Clear any Raster IRQ.

      // There should be an IRQ raised for line 1 that triggers a earlier (0 here).
      if ((raster == 0) && !rasterIrq) {
        LOG("No IRQ %d %d,", actualRaster, raster);
      }
      

      // The C64C gets to 311 then 0, 1 are never seen and 2 is barely seen. Why???
      if ((raster == 3) && (actualRaster != 3)) {
        LOG("%d != %d,", actualRaster, raster);
      }

      raster += rasterSkip;
      if (raster > 311) {
        // Top of frame again.
        raster = 0;
        colour = 0;
        colour2 = 1;
        if (cycleCount != expectedCyclesFrame) {
          LOG("cc=%d ", cycleCount);
        }
        cycleCount = 0;
      }
    }
}

void testGAME() {
  LOG("Test GAME line.\n");
    uint8_t col = 0;
    const uint16_t addr = 1000;
    const uint16_t reg = 53280;
    for (unsigned long i = 0; i < 255; i++) {
        IO_WRITE(reg, col);
        WRITE_BYTE(addr, col << 1); // Write a bogus value to RAM underneath IO
        uint8_t b = IO_READ(reg) & 0x0F;
        if (b != (col & 0x0F)) {
            LOG("FAILED to write to %d Got %d not %d\n!", reg, b, col);
        }
        col++;
    }
}

// Call from the main.cpp.
void testLoop() {
    
    bool blankScreen = false;
    while (true) {
      LOG("---- testLoop - blankScreen = %d ----\n", blankScreen);

      testVICII(blankScreen);
      testGAME();
      benchmarkReadWriteRAM(nop); // No ops!
      benchmarkReadWriteRAM(write); // write
      benchmarkReadWriteRAM(read); // read
      benchmarkReadWriteRAM(readwrite);  // write+read

      testRAMAddressTest();
      testCIA(0xDC03, false);
      testCIA(0xDD03, false);
      testCIAVirtual(0xDC03, false);
      testCIAVirtual(0xDD03, false);
      testWriteAllRAMTest();

      testKernalROMAndCartReadsVirtual();
      testReadRAM();
      testReadAllRAMTest();
      testWriteRAM();
      testReadWriteRAMTest(true);
      testReadWriteAllRAMTest();

      testReadAllRAMTest();
      testWriteAllRAMTest();
      blankScreen = !blankScreen;
    }
}