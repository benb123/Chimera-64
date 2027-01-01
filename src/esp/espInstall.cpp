// SPDX-License-Identifier: GPL-3.0-or-later
// See espInstall.h. All of it runs from flash, on core 0, before the C64 starts: the Pico has the bus, and the screen is off.

#include <string.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/uart.h"
#include "hardware/structs/powman.h"
#include "interface/busAccess.h"
#include "interface/PicoHardware.h"
#include "util/logging.h"
#include "resources.h"
#include "optionsMenu.h"
#include "esp/espRom.h"
#include "esp/espInstall.h"

enum { ESP_GPIO0 = 7, ESP_EN = _SD_CS, BAUD = 115200 };

// GPIO0 is never driven HIGH, only LOW or let go: the pull-up does that
static void gpio0(bool low) {
  gpio_put(ESP_GPIO0, false);
  gpio_set_dir(ESP_GPIO0, low);
}
static void restart(bool install) {
  gpio0(install);
  gpio_put(ESP_EN, false);
  sleep_ms(5);
  gpio_put(ESP_EN, true);
  sleep_ms(install ? 100 : 20);                // (it looks at GPIO0 in the first few)
  gpio0(false);
}

void espEarly(bool modem) {
  gpio_init(ESP_GPIO0);
  gpio_set_pulls(ESP_GPIO0, true, false);      // (the chip's own after a reset is a pull-down: an ESP-01 would start in install mode)
  // At power on that was so for a moment: start it again, now that it is HIGH. Not at our own resets: its WiFi stays up.
  if (!modem || !(powman_hw->chip_reset & (POWMAN_CHIP_RESET_HAD_POR_BITS | POWMAN_CHIP_RESET_HAD_BOR_BITS))) return;
  gpio_init(ESP_EN);
  gpio_put(ESP_EN, false);
  gpio_set_dir(ESP_EN, true);
  sleep_ms(2);
  gpio_put(ESP_EN, true);
}

struct Uart {
  void put(uint8_t b) { uart_putc_raw(uart0, (char)b); }
  int get(uint32_t us) {                       // (not the SDK's: new functions of it would move the frozen SRAM layout)
    for (const uint32_t since = time_us_32(); !uart_is_readable(uart0); ) if (time_us_32() - since >= us) return -1;
    return (uint8_t)uart_get_hw(uart0)->dr;
  }
  void restart(bool install) { ::restart(install); drain(); }
  void speed(uint32_t baud) {
    while (uart_get_hw(uart0)->fr & UART_UARTFR_BUSY_BITS) tight_loop_contents();
    uart_set_baudrate(uart0, baud);
  }
  void wait(uint32_t ms) { sleep_ms(ms); }
  void drain() { while (uart_is_readable(uart0)) (void)uart_get_hw(uart0)->dr; }
};

// ---- the screen: the C64's own characters, as the boot left it ----
enum { SCREEN = 0x0400, COLOUR = 0xD800, WHITE = 1, CYAN = 3, GREEN = 5, YELLOW = 7, GREY = 15 };
static void text(int row, const char* s, uint8_t colour) {
  for (int x = 0; x < 40; x++) {
    const char c = *s ? *s++ : ' ';
    const uint16_t a = (uint16_t)(row * 40 + x);
    const uint8_t code = (uint8_t)(c >= 'a' && c <= 'z' ? c - 96 : c >= 'A' && c <= 'Z' ? c - 64 : c);
    writeIOByte((uint16_t)(COLOUR + a), colour);
    if (ram[SCREEN + a] != code) { ram[SCREEN + a] = code; writeByte((uint16_t)(SCREEN + a), code); }
  }
}
static void bar(uint32_t done, uint32_t of) {
  const uint32_t n = done * 32u / of;
  for (uint32_t x = 0; x < 32u; x++) {
    const uint16_t a = (uint16_t)(SCREEN + 14 * 40 + 4 + x);
    const uint8_t code = x < n ? 0xA0 : 0x2D;
    if (ram[a] != code) { ram[a] = code; writeByte(a, code); }
  }
  waitWriteCompleted();
}
static void show(bool on) { writeIOByte(0xD011, on ? 0x1B : 0); waitWriteCompleted(); }
static void clear() { for (int r = 0; r < 25; r++) text(r, "", GREY); }
// Waits for one of KEYS; the menu's RETURN is let go of first
static int ask(const char* keys) {
  while (optInput() != NONE) sleep_ms(20);
  for (;;) {
    const int in = optInput();
    if (in == BOOT) return 'N';
    if (in > F1 && strchr(keys, in)) return in;
    sleep_ms(20);
  }
}

static __attribute__((noinline)) bool install(EspRom<Uart>& rom, const EspImage& m) {
  if (!rom.write(m, [](uint32_t done, uint32_t of) { if (!done) text(14, "", CYAN); bar(done, of); })) return false;
  text(16, "    CHECKING IT...", GREY);
  return rom.compare(m, 32) == rom.SAME;
}

void espAfterMenu() {
  const EspImage& m = *(const EspImage*)(XIP_NOCACHE_NOALLOC_BASE + ESP_IMAGE_FLASH_OFFSET);
  if (!m.ok()) { LOG("ESP-01: no firmware for it in the flash\n"); return; }
  uart_init(uart0, BAUD);                      // (the console is off it: midiAfterMenu(). midiBoot() sets its own rate)
  gpio_set_pulls(PICO_DEFAULT_UART_RX_PIN, true, false);
  Uart io;
  EspRom<Uart> rom(io);
  typedef EspRom<Uart> Rom;
  const bool there = rom.enter();
  const Rom::Found found = there ? rom.compare(m, 5) : Rom::NO_ANSWER;
  LOG("ESP-01: %s\n", !there ? "none answers in install mode" : found == Rom::SAME ? "has our ESP-HushWiFi" :
      found == Rom::OTHER ? "has other firmware" : "its flash can't be read");
  // Ours or newer (it can be updated over WiFi): left alone. Older, or none: offered
  const int has = found == Rom::OTHER ? rom.installed() : -1;
  if (has >= 0) LOG("ESP-01: ESP-HushWiFi %d.%d on it, %d.%d here\n", has / 100, has % 100, m.number() / 100, m.number() % 100);
  if (found == Rom::OTHER && has < m.number()) {
    char t[41];
    clear();
    text(3, "            WIFI MODEM SETUP", WHITE);
    text(6, has < 0 ? "  THE ESP-01 MODULE DOESN'T HAVE" : "  THE ESP-01 MODULE HAS AN OLDER", GREY);
    const char* from = has < 0 ? "  ESP-HUSHWIFI X.Y, THE MODEM FIRMWARE." : "  ESP-HUSHWIFI. THIS IS VERSION X.Y.";
    for (char* to = t; (*to = *from); to++, from++) {}      // (strcpy() would be new in the frozen SRAM layout)
    memcpy(strchr(t, 'X'), m.version, 3);
    text(7, t, GREY);
    text(9, "  INSTALL IT? IT TAKES ABOUT A MINUTE,", GREY);
    text(10, "  AND REPLACES WHAT IS ON THE MODULE.", GREY);
    text(12, "  Y  INSTALL        N  LEAVE IT", YELLOW);
    show(true);
    bool again = ask("YN") == 'Y';
    while (again) {
      text(12, "    INSTALLING. DON'T SWITCH OFF.", YELLOW);
      text(16, "", GREY);
      text(18, "", GREY);
      const bool ok = (rom.enter() || rom.enter()) && install(rom, m);
      LOG("ESP-01: %s\n", ok ? "installed" : "the install failed");
      text(12, "", GREY);
      if (ok) {
        text(16, "  DONE. IN THE TERMINAL, AT$WIFI", GREEN);
        text(17, "  CHOOSES YOUR NETWORK.", GREEN);
        text(19, "  C  CONTINUE", YELLOW);
        ask("CYN");
        break;
      }
      text(16, "  THAT DIDN'T WORK. CHECK THE WIRES.", YELLOW);
      text(18, "  Y  TRY AGAIN      N  LEAVE IT", YELLOW);
      again = ask("YN") == 'Y';
    }
    show(false);
    clear();
  }
  restart(false);
}
