// SPDX-License-Identifier: GPL-3.0-or-later
// Remote control over the USB console. See remote.h.

#include "hardware/structs/scb.h"
#include "interface/busAccess.h"
#include "hardware/watchdog.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/bootrom.h"
#include "boot/picoboot_constants.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "settings.h"
#include "romConfig.h"
#include "remote.h"
#include "vicFeed.h"
#include "passiveRom.h"

volatile uint8_t remoteReboot = REMOTE_REBOOT_NONE;

static char line[300];
static int lineLen = -1;  // >= 0 while a '!' line is being read

bool remoteInLine() { return lineLen >= 0; }

static bool containsNoCase(const char* hay, const char* needle) {
  const size_t n = strlen(needle);
  for (; *hay; hay++) if (strncasecmp(hay, needle, n) == 0) return true;
  return n == 0;
}

static const char* bootName(uint8_t b) {
  switch (b) {
    case BOOT_VANILLA: return "vanilla";
    case BOOT_PASSIVE: return "passive";
    case BOOT_VIRTUAL_6510: return "6510";
    case BOOT_VIRTUAL_65816: return "65816";
    default: return "?";
  }
}

static const char* speedName(uint8_t s) {
  static const char* const names[] = { "1", "max", "20", "2", "4", "8", "24", "32", "40", "48", "64" };
  return s < sizeof names / sizeof names[0] ? names[s] : "?";
}

static void romName(const RomRef& r, char* out32) {
  uint8_t type;
  uint32_t crc;
  if (r.slot == ROMCFG_NO_SLOT) strcpy(out32, "(the C64's own)");
  else if (!romLibraryInfo(r.slot, out32, &type, &crc)) strcpy(out32, "(invalid slot)");
  else out32[32] = 0;
}

static const char* turboName(uint8_t t) {
  static const char* const names[] = { "off", "c128", "u64reg", "u64bit" };
  return t < TURBO_CTL_COUNT ? names[t] : "?";
}

static void show() {
  char k[33], b[33], c[33];
  romName(settings.kernal, k);
  romName(settings.basic, b);
  romName(settings.cart, c);
  printf("OK boot=%s speed=%s turbo=%s reu=%u kernal=\"%s\" basic=\"%s\" cart=\"%s\"\n", bootName(settings.bootMode),
         speedName(settings.speed), turboName(settings.turboControl), settings.reuSizeKB, k, b, c);
}

static void list() {
  static uint8_t slots[256];
  const int n = romLibraryList([](uint8_t) { return true; }, slots, 256);
  for (int i = 0; i < n; i++) {
    char name[33];
    uint8_t type;
    uint32_t crc;
    if (!romLibraryInfo(slots[i], name, &type, &crc)) continue;
    name[32] = 0;
    printf("  #%u %-8s %s\n", slots[i], romTypeName(type), name);
  }
  printf("OK %d ROMs\n", n);
}

// !kernal / !basic / !cart: none, #slot, or the first ROM of that kind whose name contains the text.
// The C64's keyboard matrix: row (the $DC00 bit pulled LOW) by column (the $DC01 bit read LOW).
static const char* const KEYS[8][8] = {
  { "del", "return", "right", "f7", "f1", "f3", "f5", "down" },
  { "3", "w", "a", "4", "z", "s", "e", "lshift" },
  { "5", "r", "d", "6", "c", "f", "t", "x" },
  { "7", "y", "g", "8", "b", "h", "u", "v" },
  { "9", "i", "j", "0", "m", "k", "o", "n" },
  { "+", "p", "l", "-", ".", ":", "@", "," },
  { "pound", "*", ";", "home", "rshift", "=", "^", "/" },
  { "1", "larrow", "ctrl", "2", "space", "cbm", "q", "runstop" },
};
extern void kbdVirtualPress(const uint8_t rowCols[8], uint32_t ms);  // emulator.cpp

// !key name [name ...] [ms]: hold the keys together for ms (default 100).
static void pressKeys(char* arg) {
  uint8_t rowCols[8] = { 0 };
  uint32_t ms = 100;
  bool any = false;
  for (char* w = strtok(arg, " "); w; w = strtok(nullptr, " ")) {
    if (w[0] >= '0' && w[0] <= '9' && w[1]) { ms = (uint32_t)atoi(w); continue; }  // a number (not the key "0".."9")
    bool found = false;
    for (int r = 0; r < 8 && !found; r++) {
      for (int c = 0; c < 8; c++) {
        if (!strcasecmp(w, KEYS[r][c])) { rowCols[r] |= (uint8_t)(1u << c); found = true; break; }
      }
    }
    if (!found) { printf("ERR no key \"%s\" (C64 matrix names, e.g. space return f1 runstop a lshift cbm)\n", w); return; }
    any = true;
  }
  if (!any) { printf("ERR key name [name ...] [ms]\n"); return; }
  kbdVirtualPress(rowCols, ms);
  printf("OK key held %lums\n", (unsigned long)ms);
}

static void chooseRom(RomRef& ref, bool (*wanted)(uint8_t), const char* arg) {
  if (!arg[0]) { show(); return; }   // no name: just shown (an empty name matched the first ROM, and chose it)
  if (strcasecmp(arg, "none") == 0) {
    ref.slot = ROMCFG_NO_SLOT;
    ref.crc32 = 0;
    show();
    return;
  }
  static uint8_t slots[256];
  const int n = romLibraryList(wanted, slots, 256);
  const int wantSlot = (arg[0] == '#') ? atoi(arg + 1) : -1;
  for (int i = 0; i < n; i++) {
    char name[33];
    uint8_t type;
    uint32_t crc;
    if (!romLibraryInfo(slots[i], name, &type, &crc)) continue;
    name[32] = 0;
    if (wantSlot >= 0 ? slots[i] == wantSlot : containsNoCase(name, arg)) {
      ref.slot = slots[i];
      ref.crc32 = crc;
      show();
      return;
    }
  }
  printf("ERR no such ROM of that kind: %s (see !list)\n", arg);
}

static void runLine(char* cmd) {
  char* arg = strchr(cmd, ' ');
  if (arg) {
    *arg++ = 0;
    while (*arg == ' ') arg++;
  } else {
    arg = cmd + strlen(cmd);
  }

  if (!strcasecmp(cmd, "show")) {
    show();
  } else if (!strcasecmp(cmd, "list")) {
    list();
  } else if (!strcasecmp(cmd, "boot")) {
    const uint8_t modes[] = { BOOT_VANILLA, BOOT_PASSIVE, BOOT_VIRTUAL_6510, BOOT_VIRTUAL_65816 };
    for (uint8_t m : modes) {
      if (!strcasecmp(arg, bootName(m))) { settings.bootMode = m; settings.speed = speedFor(m, settings.speed); show(); return; }
    }
    printf("ERR boot vanilla|passive|6510|65816\n");
  } else if (!strcasecmp(cmd, "speed")) {
    for (uint8_t s = 0; s < SPEED_COUNT; s++) {
      if (!strcasecmp(arg, speedName(s))) { settings.speed = speedFor(settings.bootMode, s); show(); return; }
    }
    printf("ERR speed 1|2|4|8|20|24|32|40|48|64|max\n");
  } else if (!strcasecmp(cmd, "turbo")) {
    for (uint8_t t = 0; t < TURBO_CTL_COUNT; t++) {
      if (!strcasecmp(arg, turboName(t))) { settings.turboControl = t; show(); return; }
    }
    printf("ERR turbo off|c128|u64reg|u64bit\n");
  } else if (!strcasecmp(cmd, "reu")) {
    const int kb = !strcasecmp(arg, "off") ? 0 : atoi(arg);
    if (kb == 0 || kb == 256 || kb == 512 || kb == 8192) { settings.reuSizeKB = (uint16_t)kb; show(); }
    else printf("ERR reu off|256|512|8192\n");
  } else if (!strcasecmp(cmd, "kernal")) {
    chooseRom(settings.kernal, romIsKernal, arg);
  } else if (!strcasecmp(cmd, "basic")) {
    chooseRom(settings.basic, romIsBasic, arg);
  } else if (!strcasecmp(cmd, "cart")) {
    chooseRom(settings.cart, romIsCart, arg);
  } else if (!strcasecmp(cmd, "load")) {
    // !load addr hexbytes: into the RAM cache (what the CPU reads); !sync then writes it to the C64's RAM.
    extern uint8_t ram[];
    extern volatile uint32_t remoteSyncLo, remoteSyncHi;
    extern volatile bool remoteSyncPending;
    char* endp;
    const unsigned long at = strtoul(arg, &endp, 16);
    while (*endp == ' ') endp++;
    unsigned long n = 0;
    for (; endp[0] && endp[1] && at + n <= 0xFFFF; endp += 2, n++) {
      const char hx[3] = { endp[0], endp[1], 0 };
      ram[at + n] = (uint8_t)strtoul(hx, nullptr, 16);
    }
    if (!remoteSyncPending) {
      if (n && (remoteSyncHi < remoteSyncLo || at < remoteSyncLo)) remoteSyncLo = at;
      if (n && at + n - 1 > remoteSyncHi) remoteSyncHi = at + n - 1;
    }
    if (!n) printf("ERR load addr hexbytes\n");  // silent when it worked: a stream of these (check with !sum)
  } else if (!strcasecmp(cmd, "sum")) {
    // !sum lo hi: a 16 bit sum of the RAM cache's bytes (to check a !load stream).
    extern uint8_t ram[];
    char* endp;
    const unsigned long lo = strtoul(arg, &endp, 16), hi = strtoul(endp, nullptr, 16);
    uint32_t sum = 0;
    for (unsigned long a = lo; a <= hi && a <= 0xFFFF; a++) sum += ram[a];
    printf("OK sum %04lX\n", (unsigned long)(sum & 0xFFFF));
  } else if (!strcasecmp(cmd, "sync")) {
    extern volatile uint32_t remoteSyncLo, remoteSyncHi;
    extern volatile bool remoteSyncPending;
    extern volatile bool softResetRequest, w65Attention;
    remoteSyncPending = true;
    softResetRequest = true;  // core 0 picks it up at its next boundary (menuRebootNow())
    w65Attention = true;
    const uint32_t t0 = time_us_32();
    while (remoteSyncPending && time_us_32() - t0 < 2000000) tight_loop_contents();
    printf(remoteSyncPending ? "ERR sync: no answer from core 0\n" : "OK sync %04lX-%04lX\n",
           (unsigned long)remoteSyncLo, (unsigned long)remoteSyncHi);
    remoteSyncLo = 0xFFFF; remoteSyncHi = 0;
  } else if (!strcasecmp(cmd, "exit")) {
    extern volatile int16_t debugCartExit;
    if (!strcasecmp(arg, "clear")) debugCartExit = -1;
    if (debugCartExit < 0) printf("OK exit none\n"); else printf("OK exit %02X\n", debugCartExit);
  } else if (!strcasecmp(cmd, "key")) {
    pressKeys(arg);
  } else if (!strcasecmp(cmd, "mem")) {
    // !mem start [end]: hex dump of C64 RAM from the Pico's copy (active modes; RAM under ROM/I/O as RAM).
    char* endp;
    const unsigned long from = strtoul(arg, &endp, 16);
    unsigned long to = strtoul(endp, nullptr, 16);
    if (to < from || to > 0xFFFF) to = from + 0xFF > 0xFFFF ? 0xFFFF : from + 0xFF;
    extern uint8_t ram[];
    for (unsigned long a = from; a <= to; a += 16) {
      printf("%04lX:", a);
      for (unsigned long i = a; i < a + 16 && i <= to; i++) printf(" %02X", ram[i]);
      printf("\n");
    }
    printf("OK mem %04lX-%04lX\n", from, to);
  } else if (!strcasecmp(cmd, "fault")) {
    // The last HardFault (emulator.cpp): which core, where, and the fault registers.
    extern volatile uint32_t faultPC, faultLR, faultSP, faultCFSR, faultHFSR, faultBFAR, faultMMFAR, faultXPSR,
                             faultExcReturn, faultCore, faultCount;
    printf("OK fault count %lu core %lu PC %08lx LR %08lx SP %08lx CFSR %08lx HFSR %08lx BFAR %08lx MMFAR %08lx "
           "xPSR %08lx EXC_RETURN %08lx\n", (unsigned long)faultCount, (unsigned long)faultCore,
           (unsigned long)faultPC, (unsigned long)faultLR, (unsigned long)faultSP, (unsigned long)faultCFSR,
           (unsigned long)faultHFSR, (unsigned long)faultBFAR, (unsigned long)faultMMFAR, (unsigned long)faultXPSR,
           (unsigned long)faultExcReturn);
  } else if (!strcasecmp(cmd, "save")) {
    printf("OK saving and resetting\n");
    remoteReboot = REMOTE_REBOOT_SAVE;
  } else if (!strcasecmp(cmd, "reset")) {
    printf("OK resetting\n");
    remoteReboot = REMOTE_REBOOT_RESET;
  } else if (!strcasecmp(cmd, "bootsel")) {
    printf("OK rebooting into BOOTSEL (USB drive)\n");
    remoteReboot = REMOTE_REBOOT_BOOTSEL;
  } else if (!strcasecmp(cmd, "menu")) {
    printf("OK rebooting into the options menu\n");
    remoteReboot = REMOTE_REBOOT_MENU;
  } else if (!vicFeedCommand(cmd, arg) && !remoteReuCommand(cmd, arg)) {  // !vicfeed, !feed (vicFeed.cpp, in flash: no strings here, see there)
    printf("ERR unknown command: !%s (show list boot speed turbo reu kernal basic cart key load sync exit mem save reset menu bootsel)\n", cmd);
  }
}

bool remoteConsoleChar(int ch) {
  if (lineLen < 0) {
    if (ch != '!') return false;
    lineLen = 0;
    return true;
  }
  if (ch == '\r' || ch == '\n') {
    line[lineLen] = 0;
    lineLen = -1;
    runLine(line);
  } else if (lineLen < (int)sizeof(line) - 1) {
    line[lineLen++] = (char)ch;
  }
  return true;
}

// Core 1, each second core 0 hasn't taken a reboot: it's stuck. A 6510 in a program's JAM waits for the C64's reset
// line (no instruction boundary to see the request at): first pulse _RST, and core 0 then reboots as asked. If even
// that doesn't help, the whole chip by the watchdog (SYSRESETREQ resets only the core that asks: core 1 here).
// Core 0 runs from RAM, so saving the options is safe.
void picoRebootFromCore1(uint8_t kind) {
  static int tries = 0;
  if (tries++ == 0) {
    assertResetLine(true);
    busy_wait_ms(20);
    assertResetLine(false);
    return;
  }
  if (kind == REMOTE_REBOOT_SAVE) settingsSave();
  if (kind == REMOTE_REBOOT_BOOTSEL) rom_reboot(REBOOT2_FLAG_REBOOT_TYPE_BOOTSEL | REBOOT2_FLAG_NO_RETURN_ON_SUCCESS, 10, 0, 0);
  watchdog_reboot(0, 0, 0);
  while (true) { }
}

void picoReboot(uint8_t kind) {
  vicFeedStop();  // while the clocks are still right: ADDR_DIR back to the SIO
  // Reboot the way the boot ROM does after a UF2 upload (which comes back fine), not watchdog_reboot(0,0,0):
  // that never came back (no USB) while the Pico's RESET button does. Leave the chip as the boot ROM expects:
  // core 1 stopped, standard clock and core voltage (a watchdog reset keeps the 1.6V VREG setting), then
  // rom_reboot() with a delay (the SDK works around a boot ROM bug with a 0ms reboot on the RP2350).
  multicore_reset_core1();
  if (kind == REMOTE_REBOOT_SAVE) settingsSave();  // nothing else runs now: safe to write the flash
  set_sys_clock_khz(150000, true);
  busy_wait_ms(2);
  vreg_set_voltage(VREG_VOLTAGE_1_10);
  busy_wait_ms(2);
  if (kind == REMOTE_REBOOT_BOOTSEL) {
    rom_reboot(REBOOT2_FLAG_REBOOT_TYPE_BOOTSEL | REBOOT2_FLAG_NO_RETURN_ON_SUCCESS, 10, 0, 0);
  } else {
    // The system reset an SWD debugger's "reset run" does (SYSRESETREQ): 100+ of those booted cleanly, while about 1 in
    // 5-10 boots after rom_reboot() faulted before main(): the crystal, not steady yet (CMakeLists.txt). This leaves it on.
    scb_hw->aircr = (0x05FAu << M33_AIRCR_VECTKEY_LSB) | M33_AIRCR_SYSRESETREQ_BITS;
  }
  while (true) { }
}
