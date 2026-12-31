// SPDX-License-Identifier: GPL-3.0-or-later
#include "pico/stdlib.h"
#include "util/logging.h"

// When true, registers are accessible like the CMD SuperCPU.
bool superCPURegEnabled = false;
// When true we add 1us the exec loop which is a tad faster than the C64 but works for Disk access.
volatile bool slowToNormal = false;  
// similar to slowToNormal but for disk access.
volatile bool diskAccessing = false; 
// If true bottleneck all RAM/ROM calls (IO is slow anyway) to NANOS_PER_READ_WRITE
volatile bool restrictReadWriteSpeed = false;

bool dosExtensionMode  = false; // Not implemented.
bool ramLinkRegEnabled = false; // Not implemented.

// Just in case dodgy memory tests are accessing the new regs and crashing things somehow.
bool lockAllExtraRegs  = false; 

extern volatile bool reset;

const uint8_t KEY_BACKARROW    = 57;   // <-

const uint8_t KEY_C            = 0x02;
const uint8_t KEY_SHIFT        = 0x01;

/* Quick Benchmark:

  A standard C64 runs this in 679 jiffies:

  10 TI$="000000"
  20 FORX=0TO10000:NEXT
  30 PRINTTI

  These are based on a 420MHz overclocked Pico/W:

  MIRROR_ALL_RAM_NO_21STP       151 (jiffies at 60/sec according to interrupt)
  MIRROR_BASIC_SCREEN_RAM       156
  MIRROR_ALL_RAM                158
  MIRROR_NOTHING                Need an 80 column cart...

  So from 4.3 to 4.5 X faster than a standard C64.

  These are based on a 460MHz overclocked Pico/W:

  MIRROR_ALL_RAM_NO_21STP       143 (jiffies at 60/sec according to interrupt)
  MIRROR_BASIC_SCREEN_RAM       143
  MIRROR_ALL_RAM                144
  MIRROR_NOTHING                Need an 80 column cart...

  So 4.75 X faster than a standard C64.

 */

#include "superCPUModes.h"

// Which writes reach the C64's RAM (for the VIC-II) in turbo (emulator65816.cpp). Default: everything but zero page
// and the stack, which the VIC-II practically never shows and BASIC/KERNAL write constantly (mirroring them
// held BASIC to ~4MHz).
volatile MIRROR_MODES mirrorMode = MIRROR_ALL_RAM_NO_21STP;

#ifndef MODE_CHANGED
  #define MODE_CHANGED modeChanged();
#endif

extern volatile bool w65Attention;
inline void modeChanged() {
  restrictReadWriteSpeed = (reset || slowToNormal || diskAccessing); 
  w65Attention = true;  // the 65816 picks up the change of speed at its next boundary
}

// ---- Disk access at 1MHz (65816 turbo) ----
// Serial bus loaders (KERNAL, JiffyDOS, fast loaders) time the C64's side in cycles: they only work at 1MHz.
// A write to CIA2 port A ($DD00) that changes a serial output (ATN, CLK, DATA: bits 3-5) slows to 1MHz; any
// $DD00 access while slow (a loader polling while the drive seeks) keeps it slow; turbo again once there has been
// none for IEC_IDLE_US (core 1 checks: iecSlowExpire()). Games write $DD00 for the VIC-II bank without changing
// the serial bits, so they stay in turbo.
#define IEC_IDLE_US 50000
static uint8_t iecLastPortA = 0;
volatile uint32_t iecLastAccessUs = 0;

inline void iecPortAWrite(uint8_t val) {
  const bool serialChanged = ((val ^ iecLastPortA) & 0x38) != 0;
  iecLastPortA = val;
  if (serialChanged || diskAccessing) {
    iecLastAccessUs = timer_hw->timerawl;
    if (!diskAccessing) {
      diskAccessing = true;
      MODE_CHANGED
    }
  }
}

inline void iecPortARead() {
  if (diskAccessing) iecLastAccessUs = timer_hw->timerawl;
}

// Core 1, every ~66ms.
inline void iecSlowExpire() {
  if (diskAccessing && timer_hw->timerawl - iecLastAccessUs > IEC_IDLE_US) {
    diskAccessing = false;
    MODE_CHANGED
  }
}

inline uint8_t superCPUxD0B0ReadRegs(uint16_t addr) {

  switch (addr) {
    case 0xD0B0: // 53424 (Detect enabled SuperCPU)
      return slowToNormal ? 0b11000000 : 0b01000000; // Latter being V2 SuperCPU in C64 mode. (0b00.. is C128).

    case 0xD0B2: // 53426
      return (superCPURegEnabled ? (1 << 7) : 0) | (slowToNormal ? (1 << 6) : 0);

    case 0xD0B3: { // 53427
      uint8_t bank = 0; // C128 only. Not supported right now.
      switch (mirrorMode) {
        case MIRROR_VIC_BANK0:
          return 0b00000100 | (bank << 1);
        case MIRROR_VIC_BANK0_NO_21STP:
          return 0b00000101 | (bank << 1);
        case MIRROR_VIC_BANK1:
          return 0b01000000 | (bank << 1);
        case MIRROR_VIC_BANK2_GEOS:
          return 0b00000000 | (bank << 1);
        case MIRROR_VIC_BANK3:
          return 0b01000100 | (bank << 1);
        case MIRROR_BASIC_SCREEN_RAM:
          return 0b10000000 | (bank << 1);
        case MIRROR_ALL_RAM:
          return 0b11000100 | (bank << 1);
        case MIRROR_ALL_RAM_NO_21STP:
          return 0b11000101 | (bank << 1);
        default:
        case MIRROR_NOTHING:
          return 0b10000100;
      }
      break;
    }

    case 0xD0B4: // 53428 the simpler version of 0xD0B3 !
      switch (mirrorMode) {
        case MIRROR_VIC_BANK2_GEOS:
          return 0b00000000;
        case MIRROR_VIC_BANK1:
          return 0b01000000;
        case MIRROR_BASIC_SCREEN_RAM:
          return 0b10000000;
        default:
        case MIRROR_NOTHING:
          return 0b11000000;
      }
      break;

    case 0xD0B5: // 53429 - READ-ONLY switches on the original Super CMD
      // bit 7 - JiffyDOS on = 1
      // bit 6 - speed switch 0 = turbo, 1 = normal
      return 0x00;

    case 0xD0B6: // 53430 - READ-ONLY
      // bit 7 - processor emulation mode (1 = emulation). TODO: probably enabled?
      // bit 6 - RESET switch pressed (v1 only).
      return (1 << 7);

    case 0xD0B8: // 53432 - TODO: Not sure how this should work.
      // bit 7 - software speed flag (1 = normal, 0 = turbo)
      // bit 6 - master speed flag (1 = normal via any source)
      return (slowToNormal ? (1 << 7) : 0) | (slowToNormal ? (1 << 6) : 0);

    default:
      break;
  }
  return 0xFF;
}

inline void superCPU0xD074WriteRegs(uint16_t addr, uint8_t val) {
  // CMD SuperCPU support regs.

  // Version 1 Registers (write only)

  if (superCPURegEnabled) {
    // 53364 $D074 - VIC Bank 2/GEOS Optimisation Mirror (0x8000-0xBFFF)
    // 53365 $D075 - VIC Bank 1/Optimisation Mirror (0x4000-0x7FFF)
    // 53366 $D076 - BASIC optimisation mirror 0x0400-0x07FF
    // 53367 $D077 - No opimisation (mirror ALL memory)
    // (A byte each in one word, not a switch: small, as this is inlined in writeToC64(), whose size is fixed.)
    constexpr uint32_t MODES = MIRROR_VIC_BANK2_GEOS | MIRROR_VIC_BANK1 << 8 | MIRROR_BASIC_SCREEN_RAM << 16 | (uint32_t)MIRROR_ALL_RAM << 24;
    if (addr >= 0xD074 && addr <= 0xD077) mirrorMode = (MIRROR_MODES)(MODES >> ((addr & 3u) * 8u) & 0xFFu);
  }

  // Always writable registers.
  // 53370 $D07A - Select EMULATED normal speed (~1Mhz)
  // 53371 $D07B - Select fast speed (hopefully ~20Mhz)
  // 53374 $D07E - hardware reg enable, 53375 $D07F - disable.
  const uint32_t pair = addr & 0xFFFEu;
  if (pair == 0xD07A) {
    slowToNormal = !(addr & 1u);
    MODE_CHANGED
  } else if (pair == 0xD07E) superCPURegEnabled = !(addr & 1u);
}

inline void superCPU0xD0B0WriteRegs(uint16_t addr, uint8_t val) {

  if (superCPURegEnabled) {
    switch (addr) {
      case 0xD0B2: // 53426
        superCPURegEnabled = val & (1 << 7);
        slowToNormal = (val & (1 << 6));
        MODE_CHANGED
        break;

      case 0xD0B3: // 53427
        //bool bank = val & (1 << 1); // C128 only. Not supported right now.
        switch (val & 0b11000100) {
          case 0b00000100:
            mirrorMode = (val & 0x01) ? // 1 = mirror OFF!            
              MIRROR_VIC_BANK0_NO_21STP : MIRROR_VIC_BANK0;
            break;
          case 0b01000000:
            mirrorMode = MIRROR_VIC_BANK1;
            break;
          case 0b00000000:
            mirrorMode = MIRROR_VIC_BANK2_GEOS;
            break;
          case 0b01000100:
            mirrorMode = MIRROR_VIC_BANK3;
            break;
          case 0b10000000:
            mirrorMode = MIRROR_BASIC_SCREEN_RAM;
            break;
          case 0b11000100:
          case 0b11000000:
            mirrorMode = (val & 0x01) ? // 1 = mirror OFF!            
              MIRROR_ALL_RAM_NO_21STP : MIRROR_ALL_RAM;
            break;
          case 0b10000100:
            mirrorMode = MIRROR_NOTHING;
            break;
        }
        break;

      case 0xD0B4: // 53428 the simpler version of 0xD0B3 !
        switch (val & 0b11000100) {
          case 0b00000000:
            mirrorMode = MIRROR_VIC_BANK2_GEOS;
            break;
          case 0b01000000:
            mirrorMode = MIRROR_VIC_BANK1;
            break;
          case 0b10000000:
            mirrorMode = MIRROR_BASIC_SCREEN_RAM;
            break;
          case 0b11000000:
            mirrorMode = MIRROR_ALL_RAM;
            break;
        }
        break;

      case 0xD0B8: // 53432 - TODO: Not sure how this should work.
        // bit 7 - software speed flag (1 = normal, 0 = turbo)
        // bit 6 - master speed flag (1 = normal via any source)
        slowToNormal = ((val & (1 << 7)) || (val & (1 << 6)));
        MODE_CHANGED
        break;

      case 0xD0BC: // 53436
        dosExtensionMode  = val & (1 << 7);
        ramLinkRegEnabled = val & (1 << 6);
        break;
    }
  }
}

// Kernal Routines used to detect when we should go normal speed/fast speed.
// TALK/LISTEN == slow, UNTALK/UNLISTEN == fast.

const uint16_t ADDR_IEC_TALK     = 0xED09;
const uint16_t ADDR_IEC_UNTALK   = 0xEDEF;
const uint16_t ADDR_IEC_LISTEN   = 0xED0C;
const uint16_t ADDR_IEC_UNLISTEN = 0xEDFE;

void inline slowDownOnIEC(uint16_t addr) {
      switch (addr) {        
        case ADDR_IEC_TALK:
        case ADDR_IEC_LISTEN:
          // Slow mode.
          diskAccessing = true; 
          MODE_CHANGED
          break;

        case ADDR_IEC_UNTALK:
        case ADDR_IEC_UNLISTEN:
          // Fast mode.
          diskAccessing = false;
          MODE_CHANGED
          break;
        
        case 0xEA81:
          // *Inside the IRQ ISR* on the PLA (post key checking JSR of the *standard Kernal*). 
          if ( (GET_RAM(0xCB) == KEY_BACKARROW) && ((GET_RAM(653) & (KEY_C | KEY_SHIFT)) > 0) ) { // 1 = SHIFT, 2 = C= (also 4 = Ctrl and combinations).
            ACCELERATOR_MODE = (GET_RAM(653) == KEY_SHIFT);
            slowToNormal = !ACCELERATOR_MODE; // Same but opposite.
            MODE_CHANGED

            // Clear <- key press.
            SET_RAM_CACHE(0xC6, 0x00); // empty keybuffer (number of keys in buffer).
            writeByte(0xC6, GET_RAM(0xC6));
            waitWriteCompleted();
            SET_RAM_CACHE(0xCB, 0x00);
            writeByte(0xCB, GET_RAM(0xCB));
            waitWriteCompleted();

            //LOG("%s\n", ACCELERATOR_MODE ? "ACCELERATED" : "NORMAL");
          }
          break;
      }
}