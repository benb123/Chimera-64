// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulator.h"
#include "psram.h"

#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include "pico/stdlib.h"
#ifdef PICOBOARD
  #include "pico/cyw43_arch.h"
#endif
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "pico/multicore.h"
#include "interface/PicoHardware.h"
#include "interface/busAccess.h"
#include "util/Utils.h"
#include "REU/reu.h"
#include "resources.h"

#include "util/timeit_ns.h"
#include "util/timeit_ms.h"
#include "pio_ba_monitor.pio.h"

extern void __not_in_flash_func(emulatorRunLoop6510)();
extern void __not_in_flash_func(emulatorRunLoop65816)();

// The virtual CPUs' code shares one SRAM region (ld/section_copy_to_ram_text.incl: the CPU overlay). crt0 doesn't
// copy it: the booted CPU's is copied from flash here, at the start of runEmulator(), before core 1 is launched and
// before anything in emulator6510.cpp / emulator65816.cpp runs.
extern "C" uint8_t __cpu_overlay_start__[], __cpu_overlay_end__[];
extern "C" uint8_t __load_start_ovl6510[], __load_stop_ovl6510[], __load_start_ovl65816[], __load_stop_ovl65816[];
static void loadCpuOverlay(bool use65816) {
  const uint8_t* const from = use65816 ? __load_start_ovl65816 : __load_start_ovl6510;
  const uint8_t* const to = use65816 ? __load_stop_ovl65816 : __load_stop_ovl6510;
  __builtin_memcpy(__cpu_overlay_start__, from, (size_t)(to - from));
  __dsb();
  __isb();
}

// Implement in 6510/65816 impl.
void (*dumpCore)() = NULL;

const uint32_t TIMEIT_ITERS = 1000000;
TimeItNs cpuTimer("CPU", TIMEIT_ITERS);

#define CPU_TIMING_START   //cpuTimer.start();
#define CPU_TIMING_STOP    //cpuTimer.stop();

uint32_t status;
#define DISABLE_INTS status = save_and_disable_interrupts();
#define ENABLE_INTS  restore_interrupts(status);

uint8_t charROM[4 * 1024];
uint8_t romCartLow[8 * 1024]; // $8000-$9FFF
uint8_t romBASIC[8 * 1024];   // Or Cart High if 16KB cart fitted.
#define romCartHi romBASIC
uint8_t romKernal[8 * 1024];

// Called from reu.cpp
volatile bool reuIRQ = false;
void reuIntTriggeredEmulatorMode(bool setOrClear) {
  reuIRQ = setOrClear;
}

#define LOG_CIA_READS     //if (((addr & 0xFF00) == 0xDC00) || ((addr & 0xFF00) == 0xDD00)) LOG("CIA READ %x=%x\n", addr, b);
#define LOG_CIA_WRITES    //if (((addr & 0xFF00) == 0xDC00) || ((addr & 0xFF00) == 0xDD00)) LOG("CIA WRITE %x=%x\n", addr, val);
//#define LOG_CIA_READS     if ((addr & 0xFF04) == 0xDD04) LOG("CIAR %x=%x\n", addr, b); // 4, 5, 6, 7 ...
//#define LOG_CIA_WRITES    if ((addr & 0xFF04) == 0xDD04) LOG("CIAW %x=%x\n", addr, val);
#define LOG_KERNAL_READS  //LOG("KRNL RD: %04x ", addr);
#define LOG_HIROM_READS   //LOG("HIROM RD: %04x ", addr);
#define LOG_BASIC_READS   //LOG("BAS RD: %04x ", addr);
#define LOG_CHARROM_READS //LOG("CHR RD: %04x ", addr);

extern stdio_driver_t* getConsoleStdioDriver();

// TODO: revisit but irq_remove_handler() crashes!
bool irqHandlerInstalled = false;

extern uint32_t bootStartTime;

volatile bool reset = false;
bool USE_65816 = false; // Virtual 65816 instead of 6510 (options menu boot mode 3).



#define ENABLE_RAM_CACHE true

// CMD SuperCPU registers ($D074-$D07F, $D0B0-$D0BC, $D200-$D3FF RAM): virtual 65816 only (lockAllExtraRegs).
#define SUPER_CPU

// Commodore 64 memory requirements.
// For performance, we run reference these from internal RAM.
// Pico has 264KB (88KB used below).
#define romCartHi romBASIC

// 6510 Port lines ($01) for memory bank switching. We don't have access to these.
//const uint8_t LOWRAM = 0b000001;
//const uint8_t HIRAM  = 0b000010;
//const uint8_t CHAREN = 0b000100;

#define RASTER(d011, d012) (((d011 & 0x0080) << 1) | d012)

#define READ_BYTE(a) readByteRequest(a)
#define READ_IO_BYTE(a) readIOByteRequest(a)
#define SYNC_READ(a, b) syncReadInject(a, b);

inline uint8_t GET_ROM(const uint8_t* arr, uint16_t addr, uint16_t romAddr) {
  // NOTE that the ROMs are always banked out i.e. all RAM in the 64KB space. We
  // bank in I/O only as needed.
  uint8_t b = arr[addr - romAddr];
  SYNC_READ(addr, b)
  return b;
}

inline uint8_t GET_RAM(uint16_t addr) {
  uint8_t b = 0;
  if (ENABLE_RAM_CACHE) {
    b = ram[addr];
    SYNC_READ(addr, b)
  } else {
    READ_BYTE(addr);
  }
  return b; // Dummy value returned.
}

inline void SET_RAM_CACHE(uint16_t addr, uint8_t b) {
  // Needed for 0x0000 and 0x0001 so can't disable.
  ram[addr] = b;
}

#include "superCPU.hpp"
#include "cart.h"
#include "hardware/watchdog.h"
#include "hardware/vreg.h"
#include "hardware/clocks.h"
#include "pico/bootrom.h"
#include "boot/picoboot_constants.h"
#include "pico/multicore.h"
#include "hardware/exception.h"
#include "tusb.h"
#include "settings.h"
#include "remote.h"
#include "vicFeed.h"
#include "sidCapture.h"
#include "midi/midi.h"

// ---- Turbo control (settings.h TurboControl), set at boot ----
// C128:    $D030 as a C128's VIC-II in C64 mode: bit 0 selects the speed set (else 1MHz); reads $FC | the bits
//          written (a C64's VIC-II reads $FF: how software tells a C128).
// U64REG:  the Ultimate 64's $D031: bits 0-3 a speed index (U64_MHZ: the Elite-II's), bit 7 badline timing
//          (ignored: turbo doesn't stop for badlines anyway). Reads what was written.
// U64BIT:  $D031, and $D030 bit 0 as the Ultimate's "turbo enable bit" (0 = 1MHz, 1 = the speed; reads $FE | it).
// The writes still go to the VIC-II. At boot and RESET: the speed set (U64REG), or 1MHz (C128, U64BIT).
uint8_t turboControl = 0;
volatile bool turboRestart = false;  // TURBO_MHZ changed: turbo.h restarts its throttle and bus timing
uint32_t d030Writes = 0, d031Writes = 0;  // whatever the setting (console 't': can a game be affected?)
static uint8_t ctlD030 = 0;  // $D030 bits 0-1 as written
static uint8_t ctlD031 = 0;  // $D031 as written
static uint8_t menuMhz = 1;  // the speed set in the options (TURBO_MHZ at boot; 0 = MAX)
static const uint8_t U64_MHZ[16] = { 1, 2, 3, 4, 6, 8, 10, 12, 14, 16, 20, 24, 32, 40, 48, 64 };
extern bool ACCELERATOR_MODE;  // main_active.cpp: a speed above 1MHz is set
extern uint8_t TURBO_MHZ;      // main_active.cpp: the turbo speed (0 = unthrottled)

static void turboControlApply() {
  bool slow;
  switch (turboControl) {
    case TURBO_CTL_C128:   slow = !(ACCELERATOR_MODE && (ctlD030 & 1)); break;
    case TURBO_CTL_U64REG: slow = TURBO_MHZ == 1; break;
    case TURBO_CTL_U64BIT: slow = TURBO_MHZ == 1 || !(ctlD030 & 1); break;
    default:               slow = !ACCELERATOR_MODE; break;
  }
  slowToNormal = slow;
  MODE_CHANGED
}

static void setTurboMhz(uint8_t mhz) {
  if (mhz != TURBO_MHZ) { TURBO_MHZ = mhz; turboRestart = true; }
}

// At boot (runEmulator()) and RESET.
static void turboControlReset() {
  ctlD030 = 0;
  setTurboMhz(menuMhz);
  ctlD031 = 15;  // reads back as the index of the speed set (MAX: the top one)
  for (uint8_t i = 0; i < 16; i++) if (U64_MHZ[i] == menuMhz) ctlD031 = i;
  turboControlApply();
}

// Is a read of addr (in page $D0) a turbo control register now? Its value: turboControlValue().
static inline bool turboControlReads(uint16_t addr) {
  if (addr == 0xD030) return turboControl == TURBO_CTL_C128 || turboControl == TURBO_CTL_U64BIT;
  if (addr == 0xD031) return turboControl == TURBO_CTL_U64REG || turboControl == TURBO_CTL_U64BIT;
  return false;
}
static inline uint8_t turboControlValue(uint16_t addr) {
  if (addr == 0xD031) return ctlD031;
  return turboControl == TURBO_CTL_C128 ? (0xFC | ctlD030) : (0xFE | (ctlD030 & 1));
}

// Pages $D0 and $D6 (and $D2, $D4: never): turbo control's reads, the 80 column mode's VDC.
static inline bool extraIOReads(uint16_t addr) {
  if ((addr >> 8) == 0xD0) return turboControlReads(addr);
  return (addr >> 8) == 0xD6 && d6Read;
}
static inline uint8_t extraIOValue(uint16_t addr) {
  return (addr >> 8) == 0xD0 ? turboControlValue(addr) : d6Read(addr);
}

// A write to $D030 or $D031.
static void turboControlWrite(uint16_t addr, uint8_t v) {
  if (addr == 0xD030) {
    d030Writes++;
    if (turboControl == TURBO_CTL_C128 || turboControl == TURBO_CTL_U64BIT) { ctlD030 = v & 3; turboControlApply(); }
  } else {
    d031Writes++;
    if (turboControl == TURBO_CTL_U64REG || turboControl == TURBO_CTL_U64BIT) {
      ctlD031 = v;
      setTurboMhz(U64_MHZ[v & 15]);
      turboControlApply();
    }
  }
}

// ---- SHIFT + SHIFT + INST/DEL held for half a second: reboot into the options menu ----
// The Pico can't scan the keyboard itself without taking bus cycles from the program, so it watches the
// program's own scans: $DC00 selects a row, the $DC01 read returns its keys (bit LOW = held). Only reads with
// exactly one row selected (as the KERNAL scans) are used.
// A joystick in port 1 pulls the same $DC01 bits LOW in every row (fire = col 4 = right SHIFT, up = col 0 =
// INST/DEL), so each key also has to be up in row 3 (7/B/V, the same columns), which a joystick can't do.
static uint8_t kbdPortA = 0xFF, kbdDDRA = 0x00;
static uint8_t kbdRows[8];             // keys held per row (bit set = held), from the last scan of that row
static uint8_t kbdRowsSeen = 0;        // rows seen since the combination was last checked
static uint32_t kbdHeldSinceUs = 0;
static bool kbdHeld = false;
static bool kbdArmed = true;           // released since the last reset (a reset needs a fresh press)
bool kbdReadPending = false;

// Typed from the USB console (emulator.h).
static uint8_t kbdInjBuf[256];
volatile uint8_t kbdInjHead = 0, kbdInjTail = 0;

void kbdInjectNow() {
  const uint8_t n = ram[0xC6], max = ram[0x289];  // chars waiting, buffer size (10; 0 until the KERNAL sets it)
  if (n >= max || n >= 10) return;
  ram[0x277 + n] = kbdInjBuf[kbdInjTail];
  kbdInjTail = kbdInjTail + 1;
  ram[0xC6] = n + 1;
}

// Core 1: queue a PETSCII code (dropped if 255 are already waiting).
static void kbdQueue(uint8_t petscii) {
  if ((uint8_t)(kbdInjHead + 1) == kbdInjTail) return;
  kbdInjBuf[kbdInjHead] = petscii;
  kbdInjHead = kbdInjHead + 1;
  w65Attention = true;
}

// ASCII from the console to PETSCII. Letters of either case type the unshifted (upper case) key. Escapes:
// {CLR} {HOME} {UP} {DOWN} {LEFT} {RIGHT} {DEL} {INST} {F1}..{F8} {RVSON} {RVSOFF} {RET} {n} (n = decimal code).
static bool typing = false;
static char escBuf[8];
static int escLen = -1;  // >= 0 inside {...}

static void typeChar(int ch) {
  if (escLen >= 0) {
    if (ch == '}') {
      escBuf[escLen] = 0;
      escLen = -1;
      static const struct { const char* name; uint8_t code; } ESC[] = {
        {"CLR", 147}, {"HOME", 19}, {"UP", 145}, {"DOWN", 17}, {"LEFT", 157}, {"RIGHT", 29}, {"DEL", 20},
        {"INST", 148}, {"F1", 133}, {"F3", 134}, {"F5", 135}, {"F7", 136}, {"F2", 137}, {"F4", 138},
        {"F6", 139}, {"F8", 140}, {"RVSON", 18}, {"RVSOFF", 146}, {"RET", 13},
      };
      for (auto& e : ESC) if (strcasecmp(escBuf, e.name) == 0) { kbdQueue(e.code); return; }
      if (escBuf[0] >= '0' && escBuf[0] <= '9') kbdQueue((uint8_t)atoi(escBuf));
    } else if (escLen < (int)sizeof(escBuf) - 1) {
      escBuf[escLen++] = (char)ch;
    }
    return;
  }
  if (ch == '\r' || ch == '\n') { kbdQueue(13); typing = false; return; }
  if (ch == '{') { escLen = 0; return; }
  if (ch >= 'a' && ch <= 'z') ch -= 32;
  if (ch >= 0x20 && ch <= 0x5F) kbdQueue((uint8_t)ch);
}

// The screen ($0400) as text, from the RAM cache. Screen codes in the upper case set; graphics as '#',
// reversed characters as themselves.
static void printScreenText() {
  printf("\nSCREEN\n");
  for (int row = 0; row < 25; row++) {
    char line[41];
    int len = 0;
    for (int col = 0; col < 40; col++) {
      const uint8_t sc = ram[0x400 + row * 40 + col] & 0x7F;
      char ch;
      if (sc == 0x00) ch = '@';
      else if (sc <= 0x1A) ch = (char)('A' + sc - 1);
      else if (sc == 0x1B) ch = '[';
      else if (sc == 0x1C) ch = '\\';
      else if (sc == 0x1D) ch = ']';
      else if (sc == 0x1E) ch = '^';
      else if (sc == 0x1F) ch = '_';
      else if (sc <= 0x3F) ch = (char)sc;
      else ch = '#';
      line[col] = ch;
      if (ch != ' ') len = col + 1;
    }
    line[len] = 0;
    printf("%s\n", line);
  }
  printf("END SCREEN\n");
}
volatile bool softResetRequest = false; // core 0 reboots into the options menu (menuRebootNow())
volatile bool w65Attention = false;     // emulator.h

// SHIFT+SHIFT+INST/DEL: reboot the RP2350 into the options menu, so whatever is chosen there (ROMs, cart, boot
// mode, REU) takes effect. Core 0, at an instruction boundary: it owns the bus, to leave the marker in C64 RAM
// (and the scratch registers). Then just reboot, exactly as the Pico's RESET button: boot sees the C64 still
// running and resets it itself. (Holding _RST LOW through the reboot made boot take it for a power on.)
// Also the console's !reset / !save / !menu (remote.h): a reset is as the Pico's RESET button (no marker).
// Remote '!load' / '!sync' (remote.cpp): core 1 put bytes in the RAM cache; core 0 writes that range to the C64's
// RAM (for the VIC-II) at a boundary, through softResetRequest's check (no cost at 1MHz). Also '!exit': the last
// value a program wrote to $D7FF (VICE's debug cartridge: test programs write their result there, 0 = passed).
volatile uint32_t remoteSyncLo = 0xFFFF, remoteSyncHi = 0;
volatile bool remoteSyncPending = false;
volatile int16_t debugCartExit = -1;

void menuRebootNow() {
  __asm volatile("nop\n nop");   // 4 bytes: keeps the code after it in place (readFromC64/writeToC64's cart I/O test)
  if (remoteSyncPending) {
    for (uint32_t a = remoteSyncLo; a <= remoteSyncHi && a <= 0xFFFF; a++) writeByte((uint16_t)a, ram[a]);
    waitWriteCompleted();
    remoteSyncPending = false;
    if (remoteReboot == REMOTE_REBOOT_NONE) { softResetRequest = false; return; }
  }
  softResetRequest = false;
  const uint8_t kind = remoteReboot;
  if (kind == REMOTE_REBOOT_NONE || kind == REMOTE_REBOOT_MENU) {
    LOG("\n%s: options menu\n", kind == REMOTE_REBOOT_MENU ? "!menu" : "SHIFT+SHIFT+INST/DEL");  // core 0: no USB
    for (int i = 0; i < 4; i++) {
      writeByte(MENU_REBOOT_RAM + i, MENU_REBOOT_RAM_SIG[i]);
      waitWriteCompleted();
    }
    setMenuRebootMarker(true);
  } else {
    setMenuRebootMarker(false);
  }
  busy_wait_ms(50);  // lets USB send the message (core 1 services USB)
  picoReboot(kind);
}

static inline void kbdTrackWrite(uint16_t addr, uint8_t val) {
  if ((addr & 0x0F) == 0x00) kbdPortA = val;
  else if ((addr & 0x0F) == 0x02) kbdDDRA = val;
}

// Virtual key presses (remote '!key'): held keys per row, cleared in the $DC01 the CPU sees for the rows the
// program selects, as a real key would pull them LOW. Games read the keyboard matrix, not the KERNAL's buffer.
static volatile uint8_t kbdVirtual[8];
static volatile uint32_t kbdVirtualUntilUs = 0;
static volatile bool kbdVirtualOn = false;
void kbdVirtualPress(const uint8_t rowCols[8], uint32_t ms) {
  for (int r = 0; r < 8; r++) kbdVirtual[r] = rowCols[r];
  kbdVirtualUntilUs = timer_hw->timerawl + ms * 1000;
  kbdVirtualOn = true;
}

static void kbdObserveReal(uint8_t portB, uint8_t rows);

uint8_t kbdObserve(uint8_t portB) {
  // Rows driven LOW: output bits (DDR A = 1) that are 0. Input bits float HIGH.
  const uint8_t rows = (uint8_t)~(kbdPortA | ~kbdDDRA);
  kbdObserveReal(portB, rows);
  if (__builtin_expect(kbdVirtualOn, 0)) {
    if ((int32_t)(timer_hw->timerawl - kbdVirtualUntilUs) >= 0) {
      kbdVirtualOn = false;
    } else {
      for (int r = 0; r < 8; r++) if (rows & (1u << r)) portB &= (uint8_t)~kbdVirtual[r];
    }
  }
  return portB;
}

static void kbdObserveReal(uint8_t portB, uint8_t rows) {
  if (rows == 0 || (rows & (rows - 1))) return;  // none, or more than one row
  const int r = __builtin_ctz(rows);
  kbdRows[r] = (uint8_t)~portB;
  kbdRowsSeen |= rows;

  const uint8_t NEEDED = (1 << 0) | (1 << 1) | (1 << 3) | (1 << 6);
  if ((kbdRowsSeen & NEEDED) != NEEDED) return;
  kbdRowsSeen = 0;

  const bool del = (kbdRows[0] & 0x01) && !(kbdRows[3] & 0x01);    // INST/DEL: row 0, col 0
  const bool lshift = (kbdRows[1] & 0x80) && !(kbdRows[3] & 0x80); // LSHIFT: row 1, col 7
  const bool rshift = (kbdRows[6] & 0x10) && !(kbdRows[3] & 0x10); // RSHIFT: row 6, col 4
  const bool held = del && lshift && rshift;
  const uint32_t now = timer_hw->timerawl;
  if (!held) {
    kbdHeld = false;
    kbdArmed = true;
  } else if (!kbdHeld) {
    kbdHeld = true;
    kbdHeldSinceUs = now;
  } else if (kbdArmed && now - kbdHeldSinceUs > 500000) {
    kbdArmed = false;
    softResetRequest = true;
    w65Attention = true;
  }
}

extern uint8_t exRomAndGameUpperBits;

bool isRam(uint16_t addr) {
  bool ram = true;
  for (uint8_t i = 0; i < 3; i++) {
    uint8_t t = readByte(addr);
    writeByte(addr, t + i);
    waitWriteCompleted();
    ram = ram && (readByte(addr) == (t + i));
    writeByte(addr, t); // Restore.
    waitWriteCompleted();
  }
  return ram;
}



// Read from memory for emulator.
void readFromC64(uint16_t addr)
{
    switch (addr >> 12) {

    // $0000-$0FFF
    case 0x0:
        if (addr == 1) {
            // TODO: ignoring cassette lines PB3-6 since we don't have access
            // to those lines anyway.
            // Direction port on 6510. Setting a bit to INPUT will result.
            // in the port being pulled HIGH.

            // Default:
            // 47 /$2F 0010 1111 ; 0
            // 55 /$37 0011 0111 ; 1
            //            - INPUT on P4 is HIGH | latched value ($27)

            // DDR all INPUTS:
            // 0  /$00 0000 0000 ; 0
            // 23 /$17 0001 0111 ; 1
            //            -  ---  Always HIGH on INPUT ($17)
            //           -        P5 reads as LOW when INPUT.

            // DDR all OUTPUTS:
            // 255/$FF 1111 1111 ; 0
            // 231/$E7 1110 0111 ; 1
            //         --- Capacitive values $E0/$00. Settle to 0 from boot and never high again?

            const uint8_t ddr = virtualPort[0];
            SYNC_READ(addr, 
              (virtualPort[1] & ddr) | // latched value where ddr bit is 1
              (0x17 & ~ddr)            // P4, P2-0 Port lines pulled HIGH on INPUT.
            );
        } else {
          GET_RAM(addr);
        }
        break;

    // $1000-$7FFF
    case 0x1:
    case 0x2:
    case 0x3:
    case 0x4:
    case 0x5:
    case 0x6:
    case 0x7:
        if (pla & MAP_RAM) {
            GET_RAM(addr);
        } else {
            // Ultimax mode reads possibly hardware.
            LOG("1. UMAX RD %d!", addr);
            READ_BYTE(addr);
        }
        break;

    // $8000-$8FFF
    // $9000-$9FFF
    case 0x8:
    case 0x9:
        // ROML first: the 8K/16K cart PLA entries have MAP_RAM set too (RAM under the cart, where writes go).
        if (pla & MAP_CARTLO) {
            // Ultimax has a cart here always.
            if (CACHE_CARTS) {
                GET_ROM(cartLo, addr, 0x8000);
            } else {
                READ_BYTE(addr);
            }
        } else if (pla & MAP_RAM) {
            GET_RAM(addr);
        } else {
            LOG("4. UMAX RD %d!", addr);
            READ_BYTE(addr);
        }
        break;

    // $A000-$BFFF
    case 0xA:
    case 0xB:
        if (pla & MAP_BASIC) {
            LOG_BASIC_READS
            GET_ROM(romBASIC, addr, 0xA000);
        } else if (pla & MAP_CARTHI) {
            if (CACHE_CARTS) {
                GET_ROM(cartHi, addr, 0xA000);
            } else {
                READ_BYTE(addr);
            }
        } else if (pla & MAP_RAM) {
            GET_RAM(addr);
        } else {
            LOG("3. UMAX RD %d!", addr);
            READ_BYTE(addr);
        }
        break;

    // $C000-$CFFF
    case 0xC:
        if (pla & MAP_RAM) {
            GET_RAM(addr);
        } else {
            LOG("2. UMAX RD %d!", addr);
            READ_BYTE(addr);
        }
        break;

    // $D000-$DFFF
    case 0xD:
        if (pla & MAP_IO) {

            const uint8_t page = addr >> 8;

            // Colour RAM: $D800-$DBFF
            if (page >= 0xD8 && page < 0xDC) {
#ifdef READ_CACHED_COLRAM
                uint8_t b = colourRAM[addr - 0xD800] | 0xF0;
                SYNC_READ(addr, b);
#else
                READ_IO_BYTE(addr);
#endif
            } else if (cartBanked && (page == 0xDE || (cartOwnsIO2 && page == 0xDF))) {
                // Bank switched cart I/O (cart.cpp). The read still happens on the bus.
                uint8_t b = cartIORead(addr);
                SYNC_READ(addr, b);
            } else if (REU_ENABLED && (page == (REU_BASE >> 8))) {
                uint8_t b = preReadREURegister(addr);
                SYNC_READ(addr, b);
                postReadREURegister(addr);
                LOG_REU("REU %04x>%02x", addr, b);
            } else if (__builtin_expect((page | 6) == 0xD6, 0) && extraIOReads(addr)) {
                // $D030/$D031 (turbo control) and, with the 80 column mode on, $D6xx (its VDC: vicFeed.cpp). One
                // test for every other page, as before: the serial bus's $DD00 reads (JiffyDOS) don't tolerate more
                // time here (an extra compare stopped disk loads).
                SYNC_READ(addr, extraIOValue(addr));  // the read still happens on the bus
#ifdef SUPER_CPU
            } else if (!lockAllExtraRegs &&
                addr >= 0xD0B0 && addr <= 0xD0BC) {
                SYNC_READ(addr, superCPUxD0B0ReadRegs(addr));

            } else if (!lockAllExtraRegs &&
                addr >= 0xD200 && addr <= 0xD3FF) {
                SYNC_READ(addr, extraRam[addr - 0xD200]);
#endif
            } else {
                READ_IO_BYTE(addr);
                LOG_CIA_READS
                if (page == 0xDC && (addr & 0x0F) == 0x01) kbdReadPending = true;  // CIA1 port B: keyboard
                else if (page == 0xDD && (addr & 0x0F) == 0x00) iecPortARead();     // serial bus polling
            }

        } else if (pla & MAP_CHARROM) {
            // Copy the previous DRAM copy we made earlier
            // (fake cartridge boot).
            LOG_CHARROM_READS
            GET_ROM(charROM, addr, 0xD000);

        } else {
            // No I/O or Char ROM mapped, so RAM.
            GET_RAM(addr);
        }
        break;

    // $E000-$FFFF
    case 0xE:
    case 0xF:
        if (pla & MAP_KERNEL) {

#ifdef SLOW_DOWN_ON_IEC
            slowDownOnIEC();
#endif

            LOG_KERNAL_READS
            GET_ROM(romKernal, addr, 0xE000);

        } else if (pla & MAP_CARTHI_UMAX) {
            if (CACHE_CARTS) {
                LOG_HIROM_READS
                GET_ROM(cartHi, addr, 0xE000);
            } else {
                READ_BYTE(addr);
            }

        } else {
            GET_RAM(addr);
        }
        break;
    }
}


// Besides IO space, writes are sent to RAM so this is simpler than reading!
// Lost-cycle diagnosis (core 1 reads it): 1 = REU register write before DMA, 2 = DMA (reu.cpp),
// 3 = back from the REU register write, 0 = set at each instruction boundary (emulator6510.cpp).
volatile uint8_t reuPhase = 0;

void writeToC64(uint16_t addr, uint8_t val) {

  if ( ((addr >> 12) == 0xD) ) {

    if (pla & MAP_IO) {

      // IO Present

      //if (addr != 0xDC00 && ((addr < 0xD800) || (addr > 0xDBFF)) ) { // Too frequent - keyboard scan I believe. Also colour RAM.
      //  LOG("%04x<%02x ", addr, val);
      //}

#ifdef SUPER_CPU
      if (!lockAllExtraRegs && superCPURegEnabled && addr >= 0xD200 && addr <= 0xD3FF) {
        // CMD SuperCPU extra 512 Bytes RAM: not the VIC-II registers it would mirror on the bus.
        extraRam[addr - 0xD200] = val;
        return;
      }
#endif
      // A write is always made to I/O space. (ioWriteOr: $1F for $D6xx with the 80 column mode's VDC on, so its writes
      // go to $D61F, where the SID, mirrored there, has no register; $D600/$D601 are voice 1's frequency.)
      // Bit 7, for $D4xx only (not a part of the address): the SID drums choose what the SID gets (midi.h).
      uint32_t orWith = ioWriteOr[(addr >> 8) & 15];
      uint8_t busVal = val;
      if (__builtin_expect(orWith & 0x80u, 0)) {
        orWith = 0;
        const uint8_t* const ask = sidMuteAskAt();
        if (__builtin_expect(SID_MUTE_ARM(ask, addr), 0)) busVal = SID_MUTE_ENTRY(ask, addr, val);
      }
      writeIOByte(addr | orWith, busVal);

      const uint8_t page = addr >> 8;
      if (addr == 0xD7FF) debugCartExit = val;     // VICE debug cartridge: a test program's result
      if (page == 0xDC) kbdTrackWrite(addr, val);  // CIA1 port A / DDR A: keyboard row select

      // I/O enabled or Ultimax mode (always I/O)
      if ( (page >= 0xD8) && (page < 0xDC) ) {
        // Colour RAM write.
        colourRAM[addr - 0xD800] = val | 0xF0; // 4 bits.
      } else if (cartBanked && (page == 0xDE || (cartOwnsIO2 && page == 0xDF))) {
        cartIOWrite(addr, val);  // Bank switched cart registers (cart.cpp).
      } else if (REU_ENABLED && (page == (REU_BASE >> 8))) {
        LOG_REU("REU %04x<%02x", addr, val);
        reuPhase = 1;
        if (writeREURegister(addr, val)) {  // Only lowest 5 bits are considered (no subtraction necessary)
          // DMA occured.
        }
        reuPhase = 3;
      }// else {
        
        if (page == 0xDD && (addr & 0x0F) == 0x00) iecPortAWrite(val);  // serial bus: 1MHz (superCPU.hpp)
        if (__builtin_expect(page == 0xD0, 0) && (addr & 0xFE) == 0x30) turboControlWrite(addr, val);  // (still written to the VIC-II)
        else if (__builtin_expect((addr >> 10) == 0x35, 0) && d6Write) d6Write(addr, val);  // $D4-$D7: the 80 column mode's VDC, the SID capture
#ifdef SUPER_CPU
        if (!lockAllExtraRegs && ((addr >= 0xD074) && (addr <= 0xD07F))) {
          superCPU0xD074WriteRegs(addr, val);
        } else if (!lockAllExtraRegs && ((addr >= 0xD0B0) && (addr <= 0xD0BC))) {
          superCPU0xD0B0WriteRegs(addr, val);
        }
#endif
        //LOG_CIA_WRITES

      //} 
    } else {
        // Write to RAM in C64 under the IO space as well as the cache.
        writeByte(addr, val);
        SET_RAM_CACHE(addr, val);
    }
    return;
  }
  
  if (REU_ENABLED && (addr == 0xFF00) && reuFF00Decode()) {
      // TODO: If the DMA commenced, a second write in the case of an INC $FF00 instruction wouldn't occur so the address wouldn't be incremented
      // as the bus wouldn't have been unavailable when writing the incremented value back.
      // So we throw away the write.
      __asm volatile(".rept 5\n nop\n .endr");   // keeps the function its size (the code after it in place)
      return;
  }
  
  // RAM

  SET_RAM_CACHE(addr, val);

  if (addr <= 1) {
    uint16_t newPla = PLA[
      // 0, 8, 16, 24 to offset into resources.cpp table accordingly.
      exRomAndGameUpperBits | 
      // Index the 0..7 values within said table for each group of 4.
      (virtualPort[1] & 0x07) | 
      // Direction port on 6510. Setting a bit to INPUT will result in the port
      // being pulled HIGH so this needs considering e.g. for the MMU part of the test suite.
      ((~virtualPort[0]) & 0x07)
    ];
    if (newPla != pla) {
      pla = newPla;
      //LOG("New PLA setting: %x\n", pla);
    }        
  }

  // These mirror regions don't overlap i.e continuous function.

  // if (( (mirrorMode & MIRROR_1ST_TWO_PAGES) && (addr < 0x0200))                       ||
  //     ( (mirrorMode & MIRROR_VIC_BANK0) && (addr >= 0x0200) && (addr < 0x4000))       ||
  //     ( (mirrorMode & MIRROR_BASIC_SCREEN_RAM) && (addr >= 0x400) && (addr <= 0x7E8)) ||
  //     ( (mirrorMode & MIRROR_VIC_BANK1) && (addr >= 0x4000) && (addr < 0x8000))       ||
  //     ( (mirrorMode & MIRROR_VIC_BANK2_GEOS) && (addr >= 0x8000) && (addr < 0xC000))  ||
  //     ( (mirrorMode & MIRROR_VIC_BANK3) && (addr >= 0xC000) )) {

    // Mirror byte.
    writeByte(addr, val);
  // } 
}

volatile int32_t           events;
volatile io_bank0_irq_ctrl_hw_t* irq_ctrl_base;

#define getEventsForGPIOIRQ(gpio) ( ( (irq_ctrl_base->ints[gpio / 8]) >> 4 * (gpio % 8) ) & 0xf )

// IRQ and NMI are not handled here: the PIO samples them with each bus cycle (see emulator.h).
// Enable/disable the _RST falling edge interrupt for the core that handles it (core 1: irq_ctrl_base).
// Not gpio_set_irq_enabled(): that writes the *calling* core's enable register, and doResetSwitchProcess()
// runs on core 0 - so after the first reset core 1 never saw _RST again (the virtual CPU wasn't reset while
// the real CIAs were: frozen cursor).
static inline void setResetIRQEnabled(bool enabled) {
  io_rw_32* inte = &irq_ctrl_base->inte[_RST / 8];
  const uint32_t mask = (uint32_t)GPIO_IRQ_EDGE_FALL << (4 * (_RST % 8));
  if (enabled) hw_set_bits(inte, mask); else hw_clear_bits(inte, mask);
}

inline void __not_in_flash_func(c64_ints_gpio_callback)() {

  // Edge triggered RESET
  if ((events = getEventsForGPIOIRQ(_RST)) & (GPIO_IRQ_EDGE_FALL) ) {  
      gpio_acknowledge_irq(_RST, events);
      reset = true;
      MODE_CHANGED
      setResetIRQEnabled(false); // Debouncing.
  }
}

// Before the virtual CPU starts. Do what the RESET line does to the CIAs: the C64 isn't hardware reset when we take
// over, and a CIA2 interrupt left pending (from the real 6510's boot or our start-up tests) holds _NMI LOW. The CPU
// core sees that as an NMI edge on its first instruction and jumps through $0318, which still holds the RAM test's
// $20 fill: JSR $2020 forever (grey screen). Mask all CIA interrupt sources, stop the timers, then read ICR to
// acknowledge anything pending. Returns _NMI's level (true: LOW): the CPU takes that as its last NMI level, so it
// isn't an edge.
// The bus work in flash (vicFeed.cpp ciaQuiesce(); this runs once, after settingsLoad(): flash code is safe), then
// nops: emulator.cpp's code keeps its size (section_copy_to_ram_text.incl: .time_critical must not move) as the I/O
// paths grow (the 80 column mode's $D6xx hook). QUIESCE_PAD: the nops.
#define QUIESCE_PAD "148"
bool quiesceCIAs() {
  asm volatile(".rept " QUIESCE_PAD "\n\tnop\n\t.endr");
  ciaQuiesce();
  const bool nmiLow = sampledNMI();
  LOG("CIAs quiesced, _NMI %s at the acknowledge, _IRQ %s.\n", nmiLow ? "LOW" : "high", sampledIRQ() ? "LOW" : "high");
  return nmiLow;
}

void doResetSwitchProcess() {
  cartReset();  // A bank switched cart goes back to its power-on state with the C64.
  if (REU_ENABLED) {
    // The REU has the RESET line too: otherwise an interrupt left pending holds IRQ LOW through the reboot
    // and the KERNAL's IRQ handler runs endlessly (no cursor).
    resetREURegisters();
  }

  LOG("RESET held...");
  while (!gpio_get(_RST)); // pause whilst held.
  reset = false;
  turboControlReset();  // a C128's RESET clears $D030: 1MHz (C128, U64BIT); U64REG: the speed set again
  MODE_CHANGED
  LOG("RESET released...initiated!\n");

  // Restart the ISR handler.
  gpio_acknowledge_irq(_RST, GPIO_IRQ_EDGE_FALL);
  setResetIRQEnabled(true);
}

// Never actually used.
void cleanupEmulator() {
  LOG("Destroying virtual CPU...\n");

  // Real Interrupts for the C64 Interrupts! This speeds the emulation over polling.
  gpio_set_irq_enabled(_RST, GPIO_IRQ_EDGE_FALL, false);
  gpio_set_irq_enabled(_NMI, GPIO_IRQ_EDGE_FALL, false);
  gpio_set_irq_enabled(_IRQ, GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE, false);

  // Reset and clear timer IRQs
  //writeIOByte(IO0xDC00, 0x7F);
  //waitWriteCompleted();
  //writeIOByte(0xDC0D, 0x7F);
  //waitWriteCompleted();
  //readIOByte(0xDC0D);

  freeBuses();
  LOG("Buses freed.\n");  
}

/* optional port IO output callback (only on m6510) */
// void m6510_out_cb(uint8_t data, void* user_data) {
//   writeToC64(0x01, data);
// }

// /* optional port IO input callback (only on m6510) */
// uint8_t m6510_in_cb(void* user_data) {
//   return readFromC64(0x01);
// }

void initIRQs() {
  DISABLE_INTS

  // Real Interrupts for the C64 Interrupts! This speeds the emulation over polling.
  if (!irqHandlerInstalled) {
    irq_add_shared_handler(IO_IRQ_BANK0, c64_ints_gpio_callback, 255);
    // NOTE This panics if the shared handler is already in use by SD Card SPI lib or PSRAM support?
    //irq_set_exclusive_handler(IO_IRQ_BANK0, c64_ints_gpio_callback);
    irqHandlerInstalled = true;
  }

  gpio_set_irq_enabled(_RST, GPIO_IRQ_EDGE_FALL, true);
  irq_set_enabled(IO_IRQ_BANK0, true);

  // Only RST uses a GPIO interrupt. IRQ/NMI are sampled by the PIO.
  ENABLE_INTS
}

bool reuOK = false;

// ---- Core 0 lateness, measured from core 1 (read-only: nothing here touches core 0's path) ----
// Just before IRQ_RW_BEGIN in each cycle, if the rd_wr SM is idle at its PULL with an empty TX FIFO
// (and BA is HIGH, so it isn't a VIC-II stall or the REU waiting for one), core 0 hasn't queued this
// cycle's bus op in time: the cycle is lost to the emulated CPU.
// Counted per PAL frame (19656 cycles, not raster aligned). Frames with more than LATE_FRAME_THRESHOLD
// lost cycles are logged with a timestamp, to see their period.
#define PAL_FRAME_CYCLES      (312 * 63)
#define LATE_FRAME_THRESHOLD  10
#define LATE_SAMPLE_NS        440   // After PHI2 HIGH->LOW. IRQ_RW_BEGIN is ~490ns.

extern int bmPioOffsetSM0;
extern volatile bool reuDMAActive;
extern uint16_t currentPCForStats();  // emulator6510.cpp (0 without ENABLE_TRACING)
extern volatile uint32_t w65ProfWhere;  // emulator65816.cpp (W65_PROFILE_LATE): bus cycle << 16 | PC
extern volatile uint32_t w65ProfGap[2][16];
extern volatile uint32_t w65IrqCount, w65NmiCount;
extern volatile uint32_t w65CorePCs[32][2];
static uint32_t lastIrqCount = 0, lastNmiCount = 0, lastIntrUs = 0;
static uint32_t lateByCycle[8];

// Lost cycles by the PC of the instruction running at the time (small open-addressed table).
#define LATE_PC_SLOTS 64
struct LatePC { uint32_t pc; uint32_t count; };  // 65816 profiling: bits 16+ = the bus cycle in the instruction
static LatePC latePCs[LATE_PC_SLOTS];
static uint32_t latePCOther = 0, lateInDMA = 0;
extern volatile uint8_t reuPhase;
static uint32_t lateByPhase[4] = {0};
static uint32_t lateSinceDMAEnd[10] = {0};  // Cycles after the last DMA end: 0..8, 9+.

static inline void countLatePC(uint32_t pc) {
  uint32_t h = (pc * 40503u) >> 10;
  for (int i = 0; i < 8; i++, h++) {
    LatePC& e = latePCs[h & (LATE_PC_SLOTS - 1)];
    if (e.count == 0) { e.pc = pc; e.count = 1; return; }
    if (e.pc == pc) { e.count++; return; }
  }
  latePCOther++;
}

static void dumpRamAround(uint16_t pc) {
  const uint16_t from = (uint16_t)((pc & 0xFFF0) - 0x20);
  for (uint16_t i = 0; i < 0x50; i++) {
    if ((i & 15) == 0) printf("\n  %04X:", (uint16_t)(from + i));
    printf(" %02X", ram[(uint16_t)(from + i)]);
  }
  printf("\n");
}

static void printStackUse();  // below (Stacks)

static void printLatePCs() {
  uint32_t topPC[2] = {0, 0};
  printf("lost cycles during REU DMA: %lu. By PC (top 12):", (unsigned long)lateInDMA);
  for (int n = 0; n < 12; n++) {
    int best = -1;
    for (int i = 0; i < LATE_PC_SLOTS; i++) {
      if (latePCs[i].count && (best < 0 || latePCs[i].count > latePCs[best].count)) best = i;
    }
    if (best < 0) break;
    const uint16_t pc = (uint16_t)latePCs[best].pc;  // Opcode bytes from the RAM cache (ROM areas show RAM).
    const uint32_t cyc = latePCs[best].pc >> 16;     // 65816 profiling: the bus cycle of the instruction
    if (n < 2) topPC[n] = pc;
    printf("%s%04X/%lu[%02X %02X %02X]:%lu", (n % 4) ? "  " : "\n  ", pc, (unsigned long)cyc,
      ram[pc], ram[(uint16_t)(pc + 1)], ram[(uint16_t)(pc + 2)], (unsigned long)latePCs[best].count);
    latePCs[best].count = 0;
  }
  printf("\n  (other PCs: %lu)\n", (unsigned long)latePCOther);
  for (int i = 0; i < 2; i++) {
    if (topPC[i]) { printf("  code around %04X:", topPC[i]); dumpRamAround(topPC[i]); }
  }
  if (USE_65816) {
    const uint32_t now = time_us_32(), irqs = w65IrqCount, nmis = w65NmiCount;
    // Integers only: float printf on core 1 once wedged the console.
    const uint32_t ms = (now - lastIntrUs) / 1000, n = irqs - lastIrqCount;
    const uint32_t centiPerSec = ms ? (uint32_t)((uint64_t)n * 100000u / ms) : 0;
    printf("  65816 interrupts taken at 1MHz since the last 't': IRQ %lu, NMI %lu in %lu ms (%lu.%02lu IRQ/s)\n",
      (unsigned long)n, (unsigned long)(nmis - lastNmiCount), (unsigned long)ms,
      (unsigned long)(centiPerSec / 100), (unsigned long)(centiPerSec % 100));
    lastIrqCount = irqs; lastNmiCount = nmis; lastIntrUs = now;
    printf("  65816 instructions run by the full core at 1MHz, by PC:");
    for (int i = 0; i < 32; i++) {
      if (w65CorePCs[i][1]) printf(" %04lX:%lu", (unsigned long)w65CorePCs[i][0], (unsigned long)w65CorePCs[i][1]);
      w65CorePCs[i][1] = 0;
    }
    printf("\n");
    printf("  65816 lost cycles by bus cycle of the instruction (1 = opcode fetch):");
    for (int i = 1; i < 8; i++) { printf(" %d%s:%lu", i, i == 7 ? "+" : "", (unsigned long)lateByCycle[i]); lateByCycle[i] = 0; }
    printf("\n  read result to next op queued, Pico clocks (x50):\n");
    for (int k = 0; k < 2; k++) {
      printf("    %s:", k ? "other cycles " : "opcode fetch ");
      for (int i = 0; i < 16; i++) { printf(" %lu", (unsigned long)w65ProfGap[k][i]); w65ProfGap[k][i] = 0; }
      printf("\n");
    }
  }
  printStackUse();
  printf("  by phase: none %lu, reg write %lu, DMA %lu, after reg write %lu\n",
    (unsigned long)lateByPhase[0], (unsigned long)lateByPhase[1], (unsigned long)lateByPhase[2], (unsigned long)lateByPhase[3]);
  printf("  cycles after last DMA end:");
  for (int i = 0; i < 10; i++) printf(" %d%s:%lu", i, i == 9 ? "+" : "", (unsigned long)lateSinceDMAEnd[i]);
  printf("\n");
  for (int i = 0; i < 4; i++) lateByPhase[i] = 0;
  for (int i = 0; i < 10; i++) lateSinceDMAEnd[i] = 0;
  for (int i = 0; i < LATE_PC_SLOTS; i++) latePCs[i].count = 0;
  latePCOther = 0; lateInDMA = 0;
}

struct LateFrame { uint32_t ms; uint32_t late; };
static LateFrame lateFrames[16];
static uint32_t lateFrameCount = 0;
static uint32_t lateCycles = 0, lateTotalCycles = 0, lateWorstFrame = 0;

static void printLateStats() {
  printf("\ncore 0 late: %lu of %lu cycles (%lu ppm), worst frame %lu lost cycles, %lu frames > %d\n",
    (unsigned long)lateCycles, (unsigned long)lateTotalCycles,
    (unsigned long)(lateTotalCycles ? (uint64_t)lateCycles * 1000000ULL / lateTotalCycles : 0),
    (unsigned long)lateWorstFrame, (unsigned long)lateFrameCount, LATE_FRAME_THRESHOLD);
  const uint32_t n = lateFrameCount < 16 ? lateFrameCount : 16;
  uint32_t prevMs = 0;
  for (uint32_t i = lateFrameCount - n; i != lateFrameCount; i++) {
    const LateFrame& f = lateFrames[i & 15];
    printf("  at %lu ms (+%lu): %lu lost\n", (unsigned long)f.ms,
      (unsigned long)(prevMs ? f.ms - prevMs : 0), (unsigned long)f.late);
    prevMs = f.ms;
  }
  printf("VIC-II $D030 writes: %lu, $D031: %lu (turbo control %u)\n", (unsigned long)d030Writes,
         (unsigned long)d031Writes, turboControl);
  lateCycles = 0; lateTotalCycles = 0; lateWorstFrame = 0; lateFrameCount = 0;
  printLatePCs();
}

// Core 1: the RESET switch interrupt, the serial console and the lateness measurement above.
// Cycle pacing is the PIO FIFO and IRQ/NMI are sampled by the PIO (see emulator.h).
volatile bool usbIRQsOnCore1 = false;

// ---- Core 1 watch ----
// Core 1 (the USB console, the RESET switch) sometimes stopped while core 0 kept the C64 running: no console
// until a RESET. A HardFault records where (either core), core 0 checks core 1's heartbeat between instruction
// batches (core1Watch(), 65816), and if it has stopped for a second: records it in C64 RAM at CORE1_RECORD (the
// KERNAL's RAM test stops at $A000, so it survives a reset: the next boot logs it) and restarts core 1.
volatile uint32_t core1Heartbeat = 0;
volatile uint32_t faultPC = 0, faultLR = 0, faultSP = 0, faultCFSR = 0, faultHFSR = 0, faultBFAR = 0;
volatile uint32_t faultXPSR = 0, faultExcReturn = 0, faultMMFAR = 0;
static uint32_t core1Stack[4096];  // 16KB (below: Stacks)
volatile uint32_t faultCore = 0xFF, faultCount = 0;
extern "C" void __attribute__((used)) __not_in_flash_func(hardFaultRecord)(const uint32_t* frame, uint32_t excReturn) {
  faultXPSR = frame[7];        // its exception number: 0 = thread mode, 16 + n = IRQ n
  faultExcReturn = excReturn;  // which stack, and whether a floating point frame was stacked
  faultPC = frame[6];
  faultLR = frame[5];
  faultSP = (uint32_t)frame;
  faultCFSR = *(volatile uint32_t*)0xE000ED28;  // the M33's fault status registers: what kind of fault
  faultHFSR = *(volatile uint32_t*)0xE000ED2C;
  faultBFAR = *(volatile uint32_t*)0xE000ED38;
  faultMMFAR = *(volatile uint32_t*)0xE000ED34;
  faultCore = get_core_num();
  faultCount++;
  while (true) { }
}
extern "C" void __attribute__((naked)) __not_in_flash_func(hardFaultHandler)() {
  __asm volatile("mov r1, lr\n tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n b hardFaultRecord\n");
}

void core1_entry();

// ---- Stacks ----
// Core 1 had the SDK's 2KB in scratch X, which core 0's stack can also grow into (__StackLimit is the bottom of
// scratch X): a HardFault at a .bss address with PC = LR (a trashed return address) after the console grew. Core 1
// now has its own 16KB in main RAM, and core 0 all of scratch X + Y. Both are painted to see how deep they went
// (console 't').
#define STACK_PAINT 0xDEADBEEFu
extern "C" char __StackLimit, __StackTop;
static void paintStack(uint32_t* from, uint32_t* to) { for (uint32_t* p = from; p < to; p++) *p = STACK_PAINT; }
static uint32_t stackUsedBytes(const uint32_t* bottom, const uint32_t* top) {
  const uint32_t* p = bottom;
  while (p < top && *p == STACK_PAINT) p++;
  return (uint32_t)((const char*)top - (const char*)p);
}
static void launchCore1() {
  paintStack(core1Stack, core1Stack + sizeof(core1Stack) / 4);
  multicore_launch_core1_with_stack(core1_entry, core1Stack, sizeof(core1Stack));
}
static void printStackUse() {
  printf("  stacks used: core 0 %lu of %lu bytes, core 1 %lu of %lu bytes\n",
    (unsigned long)stackUsedBytes((uint32_t*)&__StackLimit, (uint32_t*)&__StackTop),
    (unsigned long)(&__StackTop - &__StackLimit),
    (unsigned long)stackUsedBytes(core1Stack, core1Stack + sizeof(core1Stack) / 4), (unsigned long)sizeof(core1Stack));
}

void __not_in_flash_func(core1Watch)() {
  static uint32_t lastBeat = 0, lastChangeUs = 0;
  const uint32_t now = timer_hw->timerawl, beat = core1Heartbeat;
  if (beat != lastBeat) { lastBeat = beat; lastChangeUs = now; return; }
  if (now - lastChangeUs < 1000000) return;
  // Only after a HardFault: a stall (e.g. printing) mustn't be cut short, it may hold the stdio lock.
  if (!(faultCount != 0 && faultCore == 1)) { lastChangeUs = now; return; }
  const uint32_t words[6] = { faultPC, faultLR, faultSP, faultCFSR, faultHFSR, faultBFAR };
  uint8_t rec[CORE1_RECORD_SIZE] = { 'C', '1', 'S', 'F' };
  for (int w = 0; w < 6; w++) for (int b = 0; b < 4; b++) rec[4 + w * 4 + b] = (uint8_t)(words[w] >> (8 * b));
  for (int i = 0; i < CORE1_RECORD_SIZE; i++) { writeByte(CORE1_RECORD + i, rec[i]); waitWriteCompleted(); }
  LOG("Core 1 HardFault: PC %08lx LR %08lx SP %08lx CFSR %08lx HFSR %08lx BFAR %08lx xPSR %08lx EXC_RETURN %08lx."
      " Restarting it.\n", (unsigned long)faultPC, (unsigned long)faultLR, (unsigned long)faultSP,
      (unsigned long)faultCFSR, (unsigned long)faultHFSR, (unsigned long)faultBFAR, (unsigned long)faultXPSR,
      (unsigned long)faultExcReturn);
  faultCount = 0;
  multicore_reset_core1();
  launchCore1();
  lastBeat = core1Heartbeat;
  lastChangeUs = timer_hw->timerawl;
}

// Turbo speed meter (turbo.h), console 'm'. Counted on core 0, published at its boundaries.
volatile uint32_t w65StatCycles = 0, w65StatBusWrites = 0, w65StatBusReads = 0;
volatile bool w65Turbo = false;
volatile uint32_t w65StatPC = 0, w65StatFastBatches = 0, w65StatCoreInsns = 0;  // where it is
static bool speedMeasuring = false;
static uint32_t speedStartUs, speedStartCycles, speedStartWrites, speedStartReads;

// Console input, buffered every ~1ms (core 1's loop) and handled every ~66ms: the UART's receive FIFO is only 32
// bytes, so without this a '!load' line had to be sent 16 bytes at a time with 80ms pauses (~200 bytes/s).
static char conBuf[2048];
static uint16_t conHead = 0, conTail = 0;
static void conFill() {
  int c;
  while (((conHead + 1) & 2047) != conTail && (c = getchar_timeout_us(0)) >= 0) {
    conBuf[conHead] = (char)c;
    conHead = (conHead + 1) & 2047;
  }
}
static int conPeek() {
  conFill();
  return conTail == conHead ? -1 : (uint8_t)conBuf[conTail];
}
static int conGetc() {
  conFill();
  if (conTail == conHead) return -1;
  const int c = (uint8_t)conBuf[conTail];
  conTail = (conTail + 1) & 2047;
  return c;
}

void __not_in_flash_func(core1_entry)() {
  // Padding (run once): core1_entry() keeps the size it had before the copper's hook went in (it, and the dumps
  // moved to flash, changed it), so the time critical code after it (core1Watch(), ...) stays where it was.
  asm volatile(".rept 46\n\tnop\n\t.endr");
  // IMPORTANT
  irq_ctrl_base = get_core_num() ? &io_bank0_hw->proc1_irq_ctrl : &io_bank0_hw->proc0_irq_ctrl;
  initIRQs();

  // USB stdio's interrupts run here instead of on core 0. The handlers are already installed
  // (the cores share the vector table): just enable them in this core's NVIC. runEmulator() then
  // disables them on core 0.
  irq_set_enabled(USBCTRL_IRQ, true);  // it queues events; tud_task() is called from the loop below
  usbIRQsOnCore1 = true;
  ensureSysTickRunning();

  const uint pullPC = (uint)bmPioOffsetSM0; // .wrap_target: PULL BLOCK
  uint32_t frameCycle = 0, frameLate = 0, cycles = 0;
  uint32_t dmaEndCycle = 0;
  bool dmaWasActive = false;

  while (true) {
    core1Heartbeat++;  // core1Watch()
    if ((cycles & 1023) == 0) {  // USB (~1ms): no background task (CMakeLists.txt); only core 1 touches it
      tud_task();
      logDrainCore0();
      conFill();
    }
    waitPHI2High();
    sleepUntilNsSince(getSysTick(), 200); // Debounce PHI2 before looking for LOW.
    waitPHI2Low();
    const uint32_t lowAt = getSysTick();

    // The console, every 65536 cycles (~66ms). Printing loses cycles here, but only here.
    if ((++cycles & 0xFFFF) == 0) {
      // The cartridge freeze button (GPIO 4 to GND). Polled every ~66ms, which also debounces it.
      static bool freezeWasDown = false;
      const bool freezeDown = !gpio_get(FREEZE_BUTTON);
      if (freezeDown && !freezeWasDown) {
        cartFreezeRequest = true;
        printf("\nFreeze button%s\n", cartHasFreeze ? "" : ": no cart with a freeze button attached");
      }
      freezeWasDown = freezeDown;

      iecSlowExpire();  // back to turbo after disk access (superCPU.hpp)

      if (speedMeasuring && time_us_32() - speedStartUs >= 1000000) {
        speedMeasuring = false;
        const uint32_t us = time_us_32() - speedStartUs;
        // Integers only (float printf needs a lot of core 1's stack). Per us = M/s; x1000 for 3 decimals.
        const uint32_t mhz1000 = (uint32_t)((uint64_t)(w65StatCycles - speedStartCycles) * 1000u / us);
        const uint32_t wr1000 = (uint32_t)((uint64_t)(w65StatBusWrites - speedStartWrites) * 1000u / us);
        const uint32_t rd1000 = (uint32_t)((uint64_t)(w65StatBusReads - speedStartReads) * 1000u / us);
        const uint32_t x10 = (uint32_t)((uint64_t)mhz1000 * 10u / 985u);  // x a PAL C64 (0.985248MHz), 1 decimal
        printf("%s %s: %lu.%02lu MHz (%lu.%lux a PAL C64), bus writes %lu.%03lu M/s, bus reads %lu.%03lu M/s\n",
          USE_65816 ? "65816" : "6510", w65Turbo ? "TURBO" : "1MHz", (unsigned long)(mhz1000 / 1000), (unsigned long)(mhz1000 % 1000 / 10),
          (unsigned long)(x10 / 10), (unsigned long)(x10 % 10), (unsigned long)(wr1000 / 1000),
          (unsigned long)(wr1000 % 1000), (unsigned long)(rd1000 / 1000), (unsigned long)(rd1000 % 1000));
        printf("  PC %06lX, fast batches %lu, full core instructions %lu\n", (unsigned long)w65StatPC,
          (unsigned long)w65StatFastBatches, (unsigned long)w65StatCoreInsns);
        frameCycle = 0; frameLate = 0;
      }

      // A reboot asked for over the console is done by core 0 at a boundary; if it hasn't in a second, core 0 is stuck
      // (e.g. in a program's JAM): core 1 does it.
      {
        static uint32_t rebootAskedUs = 0;
        if (remoteReboot == REMOTE_REBOOT_NONE) rebootAskedUs = 0;
        else if (!rebootAskedUs) rebootAskedUs = timer_hw->timerawl | 1;
        else if (timer_hw->timerawl - rebootAskedUs > 1000000) {
          picoRebootFromCore1(remoteReboot);
          rebootAskedUs = timer_hw->timerawl | 1;  // another second for core 0 before the next step
        }
      }

      // A '!' command line (remote.h): everything waiting is taken at once. A reboot is done by core 0.
      if (remoteInLine()) {
        int t;
        // Every complete '!' line that's waiting (a !load stream), not one per ~66ms.
        while (true) {
          while (remoteInLine() && (t = conGetc()) >= 0) remoteConsoleChar(t);
          if (remoteInLine() || conPeek() != '!') break;
          remoteConsoleChar(conGetc());
        }
        if (remoteReboot != REMOTE_REBOOT_NONE) { softResetRequest = true; w65Attention = true; }
        frameCycle = 0; frameLate = 0;
        continue;
      }

      // Typing ('>' to the end of the line): everything waiting is queued for the C64 at once.
      if (typing) {
        int t;
        while (typing && (t = conGetc()) >= 0) typeChar(t);
        frameCycle = 0; frameLate = 0;
        continue;
      }

      int ch = conGetc();        // never blocks
      if (ch == '!') {
        remoteConsoleChar(ch);
        continue;
      }
      if (ch == '>') {
        typing = true;
        escLen = -1;
        continue;
      }
      if (ch == 'v') {
        printScreenText();
        frameCycle = 0; frameLate = 0;
        continue;
      }
      if (ch == 'd') {
        // Hex dump of $2000-$9FFF from the RAM cache (every CPU write is mirrored there), e.g. the
        // results of a VICE test's record*.prg, to diff against its reference dump.
        consoleDumpRam(0x2000, 0xA000, "\nDUMP 2000-9FFF", "%04lX:", " %02X", "END DUMP");  // (vicFeed.cpp: flash)
        frameCycle = 0; frameLate = 0;
        continue;
      }
      if (ch == 's') {
        // Screen RAM $0400-$07FF from the RAM cache, e.g. VICE test results drawn to the screen.
        consoleDumpRam(0x0400, 0x0800, "\nDUMP 0400-07FF", "%04lX:", " %02X", "END DUMP");
        frameCycle = 0; frameLate = 0;
        continue;
      }
      if (ch == 'l') {
        // The log since boot: the start of it is missed when a Pico reset drops the USB connection.
        logPrintBuffer();
        frameCycle = 0; frameLate = 0;
        continue;
      }
      if (ch == 'f') {
        // The cartridge freeze button (Final Cartridge III).
        cartFreezeRequest = true;
        printf("\nFreeze button%s\n", cartHasFreeze ? "" : ": no cart with a freeze button attached");
        continue;
      }
      if (ch == 'm' && !w65Turbo) {
        printf("\nAt 1MHz: cycle exact on the C64's bus (the speed meter is turbo only)\n");
        continue;
      }
      if (ch == 'm') {
        // Turbo speed meter: measures for a second, printed below.
        speedStartUs = time_us_32();
        speedStartCycles = w65StatCycles;
        speedStartWrites = w65StatBusWrites;
        speedStartReads = w65StatBusReads;
        speedMeasuring = true;
        printf("\nMeasuring %s speed...\n", USE_65816 ? "65816" : "6510");
        continue;
      }
      if (ch == 't') {
        printLateStats();
        if (dumpCore != NULL) {
          (*dumpCore)();
        }
        frameCycle = 0; frameLate = 0;
        continue;
      }
    }

    sleepUntilNsSince(lowAt, LATE_SAMPLE_NS);
    if (__builtin_expect(sidOn, 0)) sidDrainRam();  // the SID writes core 0 queued (sidCapture.cpp)
    if (__builtin_expect(copperOn, 0)) copperCycle();  // VIC-II writes at a raster position (vicFeed.cpp)
    {
      const bool dmaNow = reuDMAActive;
      if (dmaWasActive && !dmaNow) dmaEndCycle = cycles;
      dmaWasActive = dmaNow;
    }
    if (pio_sm_get_pc(emulatorPIO, sm) == pullPC && pio_sm_is_tx_fifo_empty(emulatorPIO, sm) && gpio_get(BA)) {
      frameLate++;
      if (reuDMAActive) lateInDMA++;
      countLatePC(USE_65816 ? w65ProfWhere : currentPCForStats());
      if (USE_65816) lateByCycle[(w65ProfWhere >> 16) < 7 ? (w65ProfWhere >> 16) : 7]++;
      lateByPhase[reuPhase & 3]++;
      const uint32_t since = cycles - dmaEndCycle;
      lateSinceDMAEnd[since < 9 ? since : 9]++;
    }

    if (++frameCycle == PAL_FRAME_CYCLES) {
      lateCycles += frameLate;
      lateTotalCycles += PAL_FRAME_CYCLES;
      if (frameLate > lateWorstFrame) lateWorstFrame = frameLate;
      if (frameLate > LATE_FRAME_THRESHOLD) {
        lateFrames[lateFrameCount++ & 15] = { time_us_32() / 1000, frameLate };
      }
      frameCycle = 0; frameLate = 0;
    }
  }
}

// main() calls runEmulator() (boot.cpp), which calls this.
void __not_in_flash_func(runEmulatorCore)() {
    // First: core 1 (launched below) calls into it too (currentPCForStats(), the lost cycle stats).
    loadCpuOverlay(USE_65816);

    LOG("C64 booted - we own the bus.\n");
    bootStartTime = millis();

    LOG("NOTE Pico is running at clk_sys = %d KHz\n", frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_SYS));
    if (REU_ENABLED) {
      LOG("Init REU...\n");
      reuOK = initREU(&writeToC64, &readFromC64, &readByteResult, &reuIntTriggeredEmulatorMode);
    } else {
      psramInit();  // the SuperCPU's memory (emulator65816.cpp); before core 1 runs (psram.h)
    }

    // Test (and wake) the bus and be a signature flash to indicate Accelerator enabled.
    if (ACCELERATOR_MODE) {
      uint8_t startCol = readIOByte(53280);
      writeIOByte(53280, startCol - 2);  // white (boot.cpp's Settings) to light grey: + 1 was red, the RAM fault's colour
      waitWriteCompleted();
      sleep_ms(333);
      writeIOByte(53280, startCol);
      waitWriteCompleted();
    }

  //LOGRAM = true;
  
  exception_set_exclusive_handler(HARDFAULT_EXCEPTION, hardFaultHandler);  // records where (core1Watch())
  // Core 0's stack: paint what's left of it below here (scratch X + Y), to see how deep it goes.
  paintStack((uint32_t*)&__StackLimit, (uint32_t*)__builtin_frame_address(0) - 64);
  launchCore1();
  while (!usbIRQsOnCore1);
  logCore1OwnsUSB = true;  // from here core 0 must not touch USB: its LOGs are printed by core 1

  // No interrupts at all on core 0 from here: one costs the CPU emulation a bus cycle now and then,
  // which is enough to break cycle-exact code (e.g. VICE REU reutiming2/c.prg flashed every few seconds).
  // USB stdio and the RESET switch are handled on core 1. SysTick is polled, not interrupt driven.
  irq_set_enabled(USBCTRL_IRQ, false);
  (void)save_and_disable_interrupts();

  menuMhz = TURBO_MHZ;
  turboControlReset();  // slowToNormal: OFF / U64REG the speed set; C128 / U64BIT 1MHz until $D030 bit 0 is set
  lockAllExtraRegs = !USE_65816;  // the SuperCPU registers only exist with the 65816
  
  // 65816 is about 80% slower in 6502 emulation mode. Works though! Chosen in the options menu.
  if (USE_65816) {
    emulatorRunLoop65816();
  } else {
    emulatorRunLoop6510();
  }

  LOG("Emulator terminated!\n");
}