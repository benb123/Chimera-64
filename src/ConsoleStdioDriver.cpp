// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdio.h>
#include <ctype.h>
#include <stdint.h>

#ifdef __arm__
  #include "pico/stdlib.h"
#endif
#include "pico/stdio/driver.h"

extern uint32_t millis();

const uint16_t CONSOLE_OUT_TIMEOUT = 500;

// Dummy UART. This can be a new device mapped into the C64 memory space to allow
// Comms to the USB port over serial.
class UART {
  public:

    // Indicate that the UART is no longer Active.
    void setIdle() {      
    }

    // e.g. C64 has accessed a port/memory access.
    bool isActive() {
      return false;
    }
    
    bool dequeueFromIn(uint8_t& value) {
      return false;
    }
    bool enqueueToIn(uint8_t value) {
      return true;
    }
    bool enqueueToOut(uint8_t value) {
      return true;
    }
};

extern UART  UARTConsole;

// See Emulator.cpp and Server.cpp
extern void stdoutProcess();

// Avoid the scenario where we are already 
bool insideOutFn = false;
bool insideFlushFn = false;

uint8_t mapASCIItoPETSCII(uint8_t ascii) {
  return ascii;
}

uint8_t mapPETSCIItoASCII(uint8_t petscii) {
  return petscii;
}

void console_out_chars(const char *buf, int len) {

  if (!UARTConsole.isActive() || insideOutFn) return;
  insideOutFn = true;

  // This loop will spin if the queue blocks.
  uint32_t timeout = millis() + CONSOLE_OUT_TIMEOUT;
  for (int i = 0; i < len; ) {
    char c = buf[i];

    // Single char new lines only.
    if (c == '\r') {
      i++;
      continue;
    }
    
    if (UARTConsole.enqueueToOut(mapASCIItoPETSCII(c))) {
      // Next byte since it enqueued OK.
      i++;
    } else {
      // Out Q full because no program is accessing the UART on the VZ side.
      if (millis() > timeout) {
        // Mark as idle until a VZ program reads I/O ports required.
        UARTConsole.setIdle();
        break;
      }
    }

    // MASTER mode requires the Z80 to keep running all there won't be a consumer!
    stdoutProcess();
  }
  insideOutFn = false;
}

//#define BLOCK_FLUSH_UNTIL_EMPTY

void console_out_flush(void) {

#ifdef BLOCK_FLUSH_UNTIL_EMPTY

  if (!UARTConsole.isActive() || insideFlushFn) return;
  insideFlushFn = true;

  // Spin until the VZ has read via IN instruction all bytes?
  uint32_t timeout = millis() + CONSOLE_OUT_TIMEOUT;
  
  while (!UARTConsole.outQueueEmpty()) {

    // MASTER mode requires the Z80 to keep running all there won't be a consumer!
    stdoutProcess();

    if (millis() > timeout) {
      //LOG("Flush timed out waiting for VZ to read console bytes.\n");
      UARTConsole.clearQueues();
      UARTConsole.setIdle();
      break;
    }
  }

  insideFlushFn = false;
#endif
}

int console_in_chars(char *buf, int len) {

  if (!UARTConsole.isActive()) return 0;

  // Will read until blocked.
  int read = 0;
  uint8_t c;
  while (read < len) {
    if (UARTConsole.dequeueFromIn(c)) {
      buf[read++] = mapPETSCIItoASCII(c);
      continue;
    }
    break;
  }
  return read;
}

stdio_driver_t consoleDriver {
  .out_chars = console_out_chars,
  .out_flush = console_out_flush,
  .in_chars = console_in_chars
};

stdio_driver_t* getConsoleStdioDriver() {
  return &consoleDriver;
}
