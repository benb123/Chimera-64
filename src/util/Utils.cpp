// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * Common Utilities
 */

#include <stdio.h>
#include "pico/stdlib.h"
#ifdef __arm__
  #include "pico/stdlib.h"
#endif
#include "Utils.h"
#include <string.h>
#include <stdarg.h>
#include "logging.h"

static uint startTime = millis();

uint tickStartTime;

/*void busy_wait_ns(uint16_t ns) {
  // TODO: Count clocks instead;
  for (uint i = 0; i < 3000 * ns; i++) {
    tight_loop_contents();
  }
}*/

// Fixed 2 nibbles wide.
void printHexByte(uint8_t val) {
  LOG("%02x", val);
}

// Fixed 4 nibbles wide.
void printHexWord(uint16_t val) {
  LOG("%04x", val);
}

uint millis() {
  absolute_time_t t = get_absolute_time ();
  return to_ms_since_boot(t);
}


void delay(uint ms) {
  ms += millis();
  while (millis() < ms);
}

// 12345678901234567890123456789012
// AAAA 0011223344556677 01234567
// AAAA 00 11 22 33 44 55 66 77 88 99 AA BB CC DD EE FF |0123456789ABCDEF|

uint16_t dumpBytes(uint16_t addr, uint8_t (*getbyte_ptr)(uint16_t, bool), int len, bool memory, bool ascii, bool nl) {

  uint16_t origAddr = addr;
  uint8_t bytes[16];

  printHexWord(addr); LOG(" ");
  for (int i = 0; i < len; i++) {
    if (i == 8) LOG(" "); // 2nd bank of 8 bytes.
    uint8_t b = getbyte_ptr(addr, memory);
    bytes[i] = getbyte_ptr(addr, memory);
    printHexByte(b);
    if (len > 8) LOG(" "); // Only on wider screens.

    addr++;
    if (addr < origAddr) {
      // Wrap-around detected. Change length and end early.
      len = i + 1;
      break;
    }
  }

  if (ascii) {
    LOG(len > 8 ? " |" : " ");
    for (int i = 0; i < len; i++) {
      char c = (char)bytes[i];
      if (c >= 32 && c < 127) {
        LOG("%c", c);
      } else {
        LOG(".");
      }
    }
    if (len > 8) LOG("|");
  }

  if (nl) {
    LOG("\n");
  }

  return addr;
}
