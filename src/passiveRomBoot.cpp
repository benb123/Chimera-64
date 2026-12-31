// SPDX-License-Identifier: GPL-3.0-or-later
// Passive mode with replaced ROMs: the set up and the console (passiveRom.h). Cold code: runs from flash
// (ld/section_copy_to_ram_rodata.incl, -mlong-calls). Core 1's loop is passiveRom.cpp.

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include "sidCapture.h"
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/uart.h"
#include "interface/busAccess.h"
#include "util/logging.h"
#include "settings.h"
#include "romConfig.h"
#include "resources.h"
#include "pio_sniff_bus.pio.h"
#include "pio_ba_monitor.pio.h"
#include "passiveRom.h"
#include "midi/midi.h"
#include "passiveRomShared.h"
#include "cart.h"
#include "cart/df00.h"
#include "remote.h"
#include "diag.h"
#include "psram.h"

extern int sbPioOffsetSM0;              // busAccess.cpp: freeBuses() restarts the sniffer at this + offset_start
extern bool pioPassiveInitialised;
extern uint8_t exRomAndGameUpperBits;
extern uint8_t romKernal[8 * 1024], romBASIC[8 * 1024];
extern uint8_t ram[64 * 1024];                // resources.cpp: the RAM cache (passiveRom.cpp copies the writes)
extern "C" uint8_t __cpu_overlay_start__[], __load_start_ovlpassive[], __load_stop_ovlpassive[];

static const PIO ROM_PIO = pio2;        // sniffBusPIO: freeBuses() / ownBuses() start and stop its SM 0
static const PIO BA_PIO = pio1;         // its flags read by pio_sniff_rom through 'irq prev'
static const uint ROM_SM = 0, BA_SM = 0;

// As initInput() / initOutput() / initInputOutput() (pio_rd_wr_byte.pio): calling those from here would keep
// their out of line copies in busAccess.cpp's pinned SRAM code (0x84 bytes: readByteResult() would move).
static void pinIn(uint pin) { pio_gpio_init(ROM_PIO, pin); gpio_set_input_hysteresis_enabled(pin, true); }
static void pinOut(uint pin, gpio_drive_strength mA) {
  pio_gpio_init(ROM_PIO, pin);
  gpio_set_slew_rate(pin, GPIO_SLEW_RATE_SLOW);
  gpio_set_drive_strength(pin, mA);
}

// pio_sniff_rom, as pio_sniff_bus_program_init() plus _GAME (OUT and SET pins). Left stopped: freeBuses() starts it.
static void sniffRomInit() {
  pinOut(IOD_DIR, GPIO_DRIVE_STRENGTH_2MA);
  pinOut(_BUS_EN, GPIO_DRIVE_STRENGTH_2MA);
  pinIn(PHI2);
  pinIn(BA);
  pinIn(RD);
  for (uint i = ADDR_LSB; i < ADDR_LSB + 16; i++) pinIn(i);
  for (uint i = DATA_LSB; i < DATA_LSB + 8; i++) { pinIn(i); pinOut(i, GPIO_DRIVE_STRENGTH_2MA); }
  // _GAME: wired straight to the cart port, pulled up by the C64 (sinking it needs more than 2mA): LOW (pindir
  // out, value 0) or let go.
  pinOut(_GAME, GPIO_DRIVE_STRENGTH_12MA);

  const uint64_t outs = BIT(IOD_DIR) | BIT(_BUS_EN);
  pio_sm_set_pins_with_mask64(ROM_PIO, ROM_SM, outs, outs | BIT(_GAME));    // IOD_DIR, _BUS_EN HIGH; _GAME's value 0
  pio_sm_set_pindirs_with_mask64(ROM_PIO, ROM_SM, outs, outs | BIT(_GAME) | BIT(PHI2) | BIT(BA) | BIT(RD) |
                                 (0xFFFFULL << ADDR_LSB) | (0xFFULL << DATA_LSB));

  pio_sm_config c = pio_sniff_rom_program_get_default_config(0);
  sm_config_set_set_pins(&c, _BUS_EN, 1);         // (for the exec below; then _GAME)
  sm_config_set_sideset_pins(&c, IOD_DIR);
  sm_config_set_in_pins(&c, RD);                  // RD .. A15 (29)
  sm_config_set_out_pins(&c, _GAME, 9);           // _GAME, D0-D7
  sm_config_set_jmp_pin(&c, RD);
  sm_config_set_in_shift(&c, false, true, 29);
  sm_config_set_out_shift(&c, true, false, 32);
  sm_config_set_clkdiv(&c, clkdiv);
  pio_sm_init(ROM_PIO, ROM_SM, pio_sniff_rom_offset_rom_start, &c);
  pio_sm_exec(ROM_PIO, ROM_SM, pio_encode_set(pio_pins, BUS_ENABLED));   // the transceivers on for good
  pio_sm_set_set_pins(ROM_PIO, ROM_SM, _GAME, 1);
  pio_sm_exec(ROM_PIO, ROM_SM, pio_encode_mov(pio_x, pio_null));
  pio_sm_set_enabled(ROM_PIO, ROM_SM, false);
}

bool passiveRomSetup(bool reuEnabled, bool reuOK) {
  bool k = settings.kernal.slot != ROMCFG_NO_SLOT, b = settings.basic.slot != ROMCFG_NO_SLOT;
  bool c = settings.cart.slot != ROMCFG_NO_SLOT;
  uint8_t cartType = 0;
  if (c) {
    char name[32];
    if (!romLibraryInfo(settings.cart.slot, name, &cartType, nullptr)) {
      c = false;
    } else if (cartType != ROM_TYPE_CART8K && cartType != ROM_TYPE_CART16K && cartType != ROM_TYPE_CRT) {
      LOG("Passive: \"%.32s\" is an Ultimax cart: not in passive mode (RAM $1000-$7FFF would go)\n", name);
      c = false;
    }
  }
  if ((k || b || c) && exRomAndGameUpperBits != MODE_NORMAL) {
    LOG("Passive ROMs: a cartridge is fitted: the C64's own ROMs, no emulated cart\n");
    k = b = c = false;
  }
  if (pio_sm_is_claimed(ROM_PIO, ROM_SM) || pio_sm_is_claimed(BA_PIO, BA_SM) ||
      !pio_can_add_program_at_offset(ROM_PIO, &pio_sniff_rom_program, 0) ||
      !pio_can_add_program(BA_PIO, &ba_monitor_program) ||
      pio_set_gpio_base(ROM_PIO, 16) != PICO_OK || pio_set_gpio_base(BA_PIO, 0) != PICO_OK) {
    LOG("Passive: pio1/pio2 in use (the VIC feed?): the C64's own ROMs, no SHIFT+SHIFT+INST/DEL\n");
    return false;
  }
  RomRef noCart;
  memset(&noCart, 0, sizeof noCart);
  noCart.slot = ROMCFG_NO_SLOT;
  if ((k || b || c) && !applyRomRefs(settings.kernal, settings.basic, c ? settings.cart : noCart, "passive")) {
    LOG("Passive ROMs: the saved ROM choice isn't available: the C64's own ROMs, no cart\n");
    k = b = c = false;
  }
  // Of the bank switched carts only Simons' BASIC (its 8K/16K switch is on the bus); the FC3 needs NMI and Ultimax.
  const bool simons = c && cartType == ROM_TYPE_CRT && cartBanked && !cartHasFreeze && !cartOwnsIO2;   // (EasyFlash: IO2)
  if (c && cartType == ROM_TYPE_CRT && !simons) {
    LOG("Passive: of the bank switched carts only Simons' BASIC (not the FC3)\n");
    c = false;
  }

  // Core 1's code (the CPU overlay's region: no virtual CPU runs in passive mode).
  memcpy(__cpu_overlay_start__, __load_start_ovlpassive, (size_t)(__load_stop_ovlpassive - __load_start_ovlpassive));
  __dsb();
  __isb();

  PassiveRomShared& sh = passiveRomShared;
  memset(&sh, 0, sizeof sh);
  sh.kernal = k ? romKernal : nullptr;
  // No library KERNAL: romKernal holds the C64's own, copied at boot (resources.cpp detectCartsExRomAndGameModes()),
  // served for typing. Not with a cartridge fitted (Ultimax would bring its ROMH in) or Simons' BASIC (core 1
  // changes the bank table too).
  sh.basic = b ? romBASIC : nullptr;
  if (c) {   // cart.cpp's ROML / ROMH: romCartLow / romCartHi (= romBASIC: 16K mode hides BASIC) or Simons' bank
    sh.cartLo = cartLo;
    sh.cartHi = cartHi;
    sh.cartMode = cartType == ROM_TYPE_CART8K ? 8 : 16;
    sh.simons = simons;
  }
  sh.ownKernal = !k && !simons && exRomAndGameUpperBits == MODE_NORMAL ? romKernal : nullptr;
  sh.mapM = 0xFF;                                  // (none yet: the shadow's first map fills the bank table)
  sh.jmpDecided = pio_sniff_rom_program_instructions[0];                    // jmp rom_decided  side 1
  sh.setGame = (uint16_t)(pio_encode_set(pio_pindirs, 1) | (1u << 12));     // set pindirs, 1   side 1
  for (uint pc = 0; pc <= pio_sniff_rom_offset_rom_decided + 1; pc++) sh.okPCs |= 1u << pc;
  for (uint pc = pio_sniff_rom_offset_rom_read_window; pc < pio_sniff_rom_offset_rom_read_window + 4; pc++)
    sh.okPCs |= 1u << pc;
  sh.reu = reuEnabled;
  sh.reuOK = reuOK;
  sh.welcomePending = true;

  pio_sm_claim(ROM_PIO, ROM_SM);
  pio_sm_claim(BA_PIO, BA_SM);
  pio_add_program_at_offset(ROM_PIO, &pio_sniff_rom_program, 0);   // the bank table must be instructions 0-7
  const uint baOffset = (uint)pio_add_program(BA_PIO, &ba_monitor_program);
  {   // ba_monitor_program_init() without its initInput() calls (see pinIn()): PHI2 and BA are inputs already
    pio_sm_set_pindirs_with_mask64(BA_PIO, BA_SM, 0, BIT(PHI2) | BIT(BA));
    pio_sm_config c = ba_monitor_program_get_default_config(baOffset);
    sm_config_set_jmp_pin(&c, BA);
    sm_config_set_clkdiv(&c, clkdiv);
    pio_sm_init(BA_PIO, BA_SM, baOffset, &c);
    pio_sm_set_enabled(BA_PIO, BA_SM, true);                      // runs from now on
  }
  sniffRomInit();

  // freeBuses() starts the sniffer (sbPioOffsetSM0 + pio_sniff_bus_offset_start): at pio_sniff_rom's start.
  sbPioOffsetSM0 = (int)pio_sniff_rom_offset_rom_start - (int)pio_sniff_bus_offset_start;
  pioPassiveInitialised = true;

  if (k || b || c) {
    LOG("Passive ROMs: replacing%s%s%s (Ultimax, the shadow 6510 on core 0)\n", k ? " KERNAL" : "",
        b ? " BASIC" : "",
        c ? (simons ? " +Simons' BASIC" : cartType == ROM_TYPE_CART8K ? " +8K cart" : " +16K cart") : "");
  } else {
    LOG("Passive: the bus service on core 1 (no ROMs replaced)\n");
  }
  return true;
}

// Printed a little at a time with the shadow run in between: the UART takes ~87us a character, and core 0 held up
// for longer than the ring (16ms) loses the shadow (an overrun).
// The console's output while the shadow keeps up: 16 characters at a time into the UART's empty FIFO (32 deep), so
// printf never waits on it; the shadow runs while it drains. Held up (a whole chunk, ~1.4ms at 115200 baud) the
// shadow fell behind the C64's port writes and its ROM answers came from the old map (the C64 crashed).
static void printFollowing(const char* t, size_t n) {
  while (n) {
    const int k = n < 16 ? (int)n : 16;
    while (!(uart_get_hw(uart0)->fr & UART_UARTFR_TXFE_BITS)) passiveRomShadow(20);
    printf("%.*s", k, t);
    t += k; n -= (size_t)k;
  }
  while (!(uart_get_hw(uart0)->fr & UART_UARTFR_TXFE_BITS)) passiveRomShadow(20);
}
static void printFollowing(const char* t) { printFollowing(t, strlen(t)); }

void passiveRomStats() {
  const PassiveRomStats& s = passiveRomShared.stats;
  const PassiveRomShared& sh = passiveRomShared;
  char b[200];
  snprintf(b, sizeof b, "\nPassive ROMs: %lu instructions followed; ROM reads answered %lu, too late %lu; REU reads %lu"
           " (late %lu), writes %lu\n", (unsigned long)s.instructions, (unsigned long)s.romReads,
           (unsigned long)s.romLate, (unsigned long)s.reuReads, (unsigned long)s.reuLate, (unsigned long)s.reuWrites);
  printFollowing(b);
  snprintf(b, sizeof b, "  port writes %lu (learned %lu), map changes %lu; resets %lu, synced on an interrupt %lu, interrupt decisions"
           " put right %lu\n", (unsigned long)s.portWrites, (unsigned long)s.portLearned, (unsigned long)s.mapChanges, (unsigned long)s.resets,
           (unsigned long)s.syncs, (unsigned long)s.reconciled);
  printFollowing(b);
  snprintf(b, sizeof b, "  lost %lu (last at PC %04X), stall duplicates %lu, address glitches %lu, ring overruns %lu; reads answered before the shadow had applied a"
           " port write %lu\n", (unsigned long)s.lostCount, sh.lastLostPC, (unsigned long)s.stallDups, (unsigned long)s.addrGlitches, (unsigned long)s.overruns,
           (unsigned long)s.portRace);
  printFollowing(b);
  const PassiveRomLoss& L = sh.loss;
  if (L.valid) {
    snprintf(b, sizeof b, "  last loss: PC %04X A %02X%s X %02X%s Y %02X%s S %02X P %02X pend %02X; the bus (> = the instruction):\n",
             L.pc, L.a, L.taint[0] ? "?" : "", L.x, L.taint[1] ? "?" : "", L.y, L.taint[2] ? "?" : "", L.s, L.p, L.pend);
    printFollowing(b);
    for (int k = 0; k < LOSS_CYCLES; k += 4) {
      char* o = b;
      for (int j = k; j < k + 4 && j < LOSS_CYCLES; j++) {
        const uint32_t c = L.cyc[j];
        o += snprintf(o, 40, "  %c%04lX %c %02lX%s%s", j == LOSS_BEFORE ? '>' : ' ', (unsigned long)(c >> 16),
                      (c & 1) ? 'W' : 'R', (unsigned long)((c >> 8) & 0xFF), (c & 2) ? " i" : "  ", (c & 4) ? "n" : " ");
      }
      *o++ = '\n'; *o = 0;
      printFollowing(b);
    }
    passiveRomShared.loss.valid = false;               // the next loss is kept
  }
  snprintf(b, sizeof b, "  behind on return from the console: most %lu cycles, over 8 %lu times\n",
           (unsigned long)s.gapMax, (unsigned long)s.gapsOver8);
  printFollowing(b);
  snprintf(b, sizeof b, "  away from the shadow: most %lu us (then a %lu us slice)\n",
           (unsigned long)s.awayUsMax, (unsigned long)s.awayBudget);
  printFollowing(b);
  passiveRomShared.stats.awayUsMax = 0;
  passiveRomShared.stats.gapMax = 0;
  const PassiveRomLoss& R = sh.race;
  if (R.valid) {
    snprintf(b, sizeof b, "  last race: the shadow %u cycles behind; the bus (> = the read answered):\n", R.pc);
    printFollowing(b);
    for (int k = 0; k < LOSS_CYCLES; k += 4) {
      char* o = b;
      for (int j = k; j < k + 4 && j < LOSS_CYCLES; j++) {
        const uint32_t c = R.cyc[j];
        o += snprintf(o, 40, "  %c%04lX %c %02lX%s%s", j == RACE_BEFORE ? '>' : ' ', (unsigned long)(c >> 16),
                      (c & 1) ? 'W' : 'R', (unsigned long)((c >> 8) & 0xFF), (c & 2) ? " i" : "  ", (c & 4) ? "n" : " ");
      }
      *o++ = '\n'; *o = 0;
      printFollowing(b);
    }
    passiveRomShared.race.valid = false;               // the next race is kept
  }
  snprintf(b, sizeof b, "  replaced now:%s%s%s%s; Simons' BASIC 8K/16K switches %lu\n",
           sh.bankRom[4] ? " ROML" : "", sh.bankRom[5] == sh.cartHi && sh.cartMode == 16 ? " ROMH" : "",
           sh.bankRom[5] && sh.bankRom[5] == sh.basic ? " BASIC" : "", sh.bankRom[7] ? " KERNAL" : "",
           (unsigned long)s.cartSwitches);
  printFollowing(b);
}

void passiveRomMenuReboot() {
  LOG("\nSHIFT+SHIFT+INST/DEL: options menu\n");
  setMenuRebootMarker(true);
  busy_wait_ms(50);                                // lets the console send the message
  picoReboot(REMOTE_REBOOT_MENU);
}

// ---- Typing ('>' lines) and the screen ('v') from the console ----
// As the active modes (emulator.cpp typeChar()): ASCII to PETSCII, letters typing the unshifted key, escapes
// {CLR} {HOME} {UP} {DOWN} {LEFT} {RIGHT} {DEL} {INST} {F1}..{F8} {RVSON} {RVSOFF} {RET} {n}. The keys go in through
// the served KERNAL (passiveRomShared.h KEY_*): a library KERNAL, or the C64's own (its copy from boot, served only
// while typing), one key per IRQ (60 a second).
#define SHK passiveRomShared
static const uint8_t KEY_ROUTINE_CODE[] = {
  0xA6, 0xC6, 0xEC, 0x89, 0x02, 0xB0, 0x07, 0xA9, 0x00, 0x9D, 0x77, 0x02, 0xE6, 0xC6, 0x6C, 0x14, 0x03 };
static_assert(sizeof KEY_ROUTINE_CODE + 2 == sizeof passiveRomShared.keySaved, "keySaved");

static void keyQueue(uint8_t petscii) {
  PassiveRomShared& sh = passiveRomShared;
  if ((uint8_t)(sh.keyHead + 1) == sh.keyTail) return;     // 255 waiting: dropped
  sh.keyQ[sh.keyHead] = petscii;
  __dmb();
  sh.keyHead = (uint8_t)(sh.keyHead + 1);
}

static void typeChar(int ch) {
  if (SHK.escLen) {
    if (ch == '}') {
      SHK.escBuf[SHK.escLen - 1] = 0;
      SHK.escLen = 0;
      static const struct { const char* name; uint8_t code; } ESC[] = {
        {"CLR", 147}, {"HOME", 19}, {"UP", 145}, {"DOWN", 17}, {"LEFT", 157}, {"RIGHT", 29}, {"DEL", 20},
        {"INST", 148}, {"F1", 133}, {"F3", 134}, {"F5", 135}, {"F7", 136}, {"F2", 137}, {"F4", 138},
        {"F6", 139}, {"F8", 140}, {"RVSON", 18}, {"RVSOFF", 146}, {"RET", 13},
      };
      for (auto& e : ESC) if (strcasecmp(SHK.escBuf, e.name) == 0) { keyQueue(e.code); return; }
      if (SHK.escBuf[0] >= '0' && SHK.escBuf[0] <= '9') keyQueue((uint8_t)atoi(SHK.escBuf));
    } else if (SHK.escLen < (int)sizeof(SHK.escBuf)) {
      SHK.escBuf[SHK.escLen++ - 1] = (char)ch;
    }
    return;
  }
  if (ch == '\r' || ch == '\n') { keyQueue(13); SHK.typing = false; return; }
  if (ch == '{') { SHK.escLen = 1; return; }
  if (ch >= 'a' && ch <= 'z') ch -= 32;
  if (ch >= 0x20 && ch <= 0x5F) keyQueue((uint8_t)ch);
}

// The KERNAL has the stock bytes where the hook and the routine go (JiffyDOS does).
static bool keyKernalFits() {
  static const uint8_t PTR[2] = { 0x00, 0x85 };
  static const uint8_t ROUTINE[] = {
    0xA6, 0xA9, 0xD0, 0x33, 0xC6, 0xA8, 0xF0, 0x36, 0x30, 0x0D, 0xA5, 0xA7, 0x45, 0xAB, 0x85, 0xAB, 0x46 };
  return memcmp(&romKernal[KEY_HOOK_HI - 2], "\x6C\x14\x03", 3) == 0 && memcmp(&romKernal[KEY_PTR], PTR, 2) == 0 &&
         memcmp(&romKernal[KEY_ROUTINE], ROUTINE, sizeof ROUTINE) == 0;
}

// Core 0, from the console loop: arm the hook for waiting keys; the routine out again once none have come for a while.
void passiveRomKeys() {
  PassiveRomShared& sh = passiveRomShared;
  if ((!sh.kernal && !sh.ownKernal) || sh.keyArmed) { SHK.keyIdleSince = timer_hw->timerawl; return; }
  if (sh.keyHead != sh.keyTail) {
    if (!SHK.keyPatched) {
      if (!sh.kernal) {                                    // the C64's own: its copy served from now
        passiveRomServeOwnKernal(true);
        SHK.kernalOnDemand = true;
      }
      memcpy(SHK.keySaved, &romKernal[KEY_ROUTINE], sizeof KEY_ROUTINE_CODE);
      memcpy(&SHK.keySaved[sizeof KEY_ROUTINE_CODE], &romKernal[KEY_PTR], 2);
      memcpy(&romKernal[KEY_ROUTINE], KEY_ROUTINE_CODE, sizeof KEY_ROUTINE_CODE);
      romKernal[KEY_PTR] = (uint8_t)(0xE000u + KEY_ROUTINE);
      romKernal[KEY_PTR + 1] = (uint8_t)((0xE000u + KEY_ROUTINE) >> 8);
      SHK.keyPatched = true;
    }
    const uint8_t ch = sh.keyQ[sh.keyTail];
    romKernal[KEY_IMM] = ch;
    sh.keyCur = ch;
    __dmb();
    sh.keyArmed = true;                                    // (before the hook: core 1 must see the first key's store)
    __dmb();
    romKernal[KEY_HOOK_HI] = (uint8_t)(KEY_PTR >> 8 | 0xE0);   // JMP ($EF14)
    return;
  }
  if (SHK.keyPatched && timer_hw->timerawl - SHK.keyIdleSince > 200000) {   // the hook out long since: the routine out
    memcpy(&romKernal[KEY_ROUTINE], SHK.keySaved, sizeof KEY_ROUTINE_CODE);
    memcpy(&romKernal[KEY_PTR], &SHK.keySaved[sizeof KEY_ROUTINE_CODE], 2);
    SHK.keyPatched = false;
    if (SHK.kernalOnDemand) {                              // the C64's own chip again
      passiveRomServeOwnKernal(false);
      SHK.kernalOnDemand = false;
    }
  }
}

// The screen ($0400) as text, from the RAM cache (core 1 copies the 6510's writes into it): as emulator.cpp's.
static void printScreen() {
  printFollowing("\nSCREEN\n");
  for (int row = 0; row < 25; row++) {
    char line[42];
    int len = 0;
    for (int col = 0; col < 40; col++) {
      const uint8_t sc = ram[0x400 + row * 40 + col] & 0x7F;
      char ch;
      if (sc == 0x00) ch = '@';
      else if (sc <= 0x1A) ch = (char)('A' + sc - 1);
      else if (sc == 0x1B) ch = '[';
      else if (sc == 0x1C) ch = '\\';
      else if (sc == 0x1D) ch = ']';
      else if (sc >= 0x20 && sc <= 0x3F) ch = (char)sc;
      else ch = '#';
      line[len++] = ch;
    }
    while (len > 0 && line[len - 1] == ' ') len--;
    line[len++] = '\n';
    printFollowing(line, (size_t)len);
  }
  printFollowing("END SCREEN\n");
}

// A console character (not inside a '!' line): true if it was ours ('>' and its line, 'v').
bool passiveRomConsole(int ch, bool romMode) {
  if (SHK.typing) { typeChar(ch); return true; }
  if (ch == '>') {
    if (!romMode || (!passiveRomShared.kernal && !passiveRomShared.ownKernal))
      printf("\nTyping in passive mode needs a library KERNAL, or the C64's own with no cartridge fitted\n");
    else if (!SHK.keyPatched && !keyKernalFits()) printf("\nThis KERNAL doesn't have the stock RS-232 code at $EF14/$EF59: no typing\n");
    else { SHK.typing = true; SHK.escLen = 0; return true; }
    SHK.typing = false;
    return true;
  }
  if (ch == 'v' && romMode) { printScreen(); return true; }
  return false;
}

// ---- !reuload / !reusum: a PRG staged in REU memory (c64term.py load in passive mode) ----
// The board can't write the C64's RAM in passive mode, but its REU can: c64term.py puts the PRG in the REU's top
// bank with these, then types the POKEs of an REU fetch ($DF02-$DF08, $DF01 = $91). Any mode (the REU's memory).
//   !reuload AAAAAA hexbytes   into REU memory at AAAAAA (wraps at its size; silent: check with !reusum)
//   !reusum AAAAAA N           a 16 bit sum of N bytes from AAAAAA
extern bool REU_ENABLED;
extern uint32_t REU_RAM_SIZE, reuAddressMask;
// !df00 [ram|reu]: what the chosen EasyFlash cartridge has at $DF00 (cart/df00.h). In settings.cart until !save. (Arrays,
// not string literals: the linker puts all of those in front of vicFeed.cpp's code, which must stay where it is.)
static bool df00Command(const char* cmd, const char* arg) {
  static const char NAME[] = "df00", RAM_[] = "ram", REU_[] = "reu", OK_[] = "OK df00=%s\n",
                    NOT_EF[] = "ERR df00: the cartridge chosen isn't an EasyFlash one (!cart)\n", USE[] = "ERR df00 ram|reu\n";
  const auto say = [](const char* m) { __asm volatile("" : "+r"(m)); printf(m); };   // (else GCC makes literals of them)
  if (strcasecmp(cmd, NAME)) return false;
  RomRef& c = settings.cart;
  uint8_t type = 0;
  if (c.slot == ROMCFG_NO_SLOT || !romLibraryInfo(c.slot, nullptr, &type, nullptr) || type != ROM_TYPE_CRT ||
      romCrtType(c.slot) != CRT_HW_EASYFLASH) { say(NOT_EF); return true; }
  const bool r = !strcasecmp(arg, REU_);
  if (r || !strcasecmp(arg, RAM_)) { c.reserved[0] = r ? 2 : 1; c.reserved[1] = c.slot; }
  else if (*arg) { say(USE); return true; }
  const bool now = c.reserved[0] && c.reserved[1] == c.slot ? c.reserved[0] == 2 : df00IsReu(c.slot);
  printf(OK_, now ? REU_ : RAM_);
  return true;
}
bool remoteReuCommand(const char* cmd, const char* arg) {
  if (df00Command(cmd, arg)) return true;
  if (sidCommand(cmd, arg)) return true;    // !sid (sidCapture.cpp)
  if (diagCommand(cmd, arg)) return true;   // !diag (diag.cpp)
  if (midiCommand(cmd, arg)) return true;   // !midi (midi/midi.cpp)
  const bool load = !strcasecmp(cmd, "reuload"), sum = !strcasecmp(cmd, "reusum");
  if (!load && !sum) return false;
  if (!REU_ENABLED) { printf("ERR no REU (!reu 512 and !save)\n"); return true; }
  char* end;
  const uint32_t at = (uint32_t)strtoul(arg, &end, 16);
  while (*end == ' ') end++;
  if (load) {
    uint32_t n = 0;
    for (; end[0] && end[1]; end += 2, n++) {
      const char hx[3] = { end[0], end[1], 0 };
      PSRAM[(at + n) & reuAddressMask] = (uint8_t)strtoul(hx, nullptr, 16);
    }
    if (!n) printf("ERR reuload AAAAAA hexbytes\n");
    return true;
  }
  const uint32_t n = (uint32_t)strtoul(end, nullptr, 0);
  uint32_t s = 0;
  for (uint32_t i = 0; i < n; i++) s += PSRAM[(at + i) & reuAddressMask];
  printf("OK reusum %04lX (REU %luKB)\n", (unsigned long)(s & 0xFFFF), (unsigned long)(REU_RAM_SIZE >> 10));
  return true;
}
