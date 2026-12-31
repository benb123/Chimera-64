// SPDX-License-Identifier: GPL-3.0-or-later
// Saved options (see settings.h).

#include <string.h>
#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/regs/addressmap.h"
#include "hardware/structs/watchdog.h"
#include "hardware/structs/powman.h"
#include "util/logging.h"
#include "settings.h"
#include "cart/df00.h"

static_assert(sizeof(ChimeraSettings) <= DF00_PAGE_OFFSET && DF00_PAGE_OFFSET + DF00_BYTES <= FLASH_PAGE_SIZE, "settings fit one flash page");
static_assert(SETTINGS_FLASH_OFFSET % FLASH_SECTOR_SIZE == 0, "settings sector aligned");

ChimeraSettings settings;

void setMenuRebootMarker(bool set) {
  const uint32_t v = set ? MENU_REBOOT_MAGIC : 0;
  watchdog_hw->scratch[MENU_REBOOT_SCRATCH] = v;
  powman_hw->scratch[MENU_REBOOT_SCRATCH] = v;
}

bool menuRebootMarker() {
  return watchdog_hw->scratch[MENU_REBOOT_SCRATCH] == MENU_REBOOT_MAGIC ||
         powman_hw->scratch[MENU_REBOOT_SCRATCH] == MENU_REBOOT_MAGIC;
}

static uint32_t settingsCrc(const ChimeraSettings& s) {
  return romCrc32((const uint8_t*)&s, offsetof(ChimeraSettings, crc32));
}

void settingsDefaults(ChimeraSettings& s) {
  memset(&s, 0, sizeof(s));
  s.magic = SETTINGS_MAGIC;
  s.version = SETTINGS_VERSION;
  s.bootMode = BOOT_VIRTUAL_6510;
  s.speed = SPEED_1MHZ;                // a C64's own speed (turbo: the options menu)
  s.reuSizeKB = 8192;
  s.kernal.slot = s.basic.slot = s.cart.slot = ROMCFG_NO_SLOT;
}

bool settingsLoad() {
  settingsDefaults(settings);
  if (!romAreaUsable()) return false;
  const ChimeraSettings* f = (const ChimeraSettings*)(XIP_BASE + SETTINGS_FLASH_OFFSET);
  if (f->magic != SETTINGS_MAGIC || f->version != SETTINGS_VERSION || settingsCrc(*f) != f->crc32) {
    LOG("Settings: none saved (defaults)\n");
    return false;
  }
  memcpy(&settings, f, sizeof(settings));
  LOG("Settings: boot mode %u, speed %u, REU %uKB, KERNAL slot %d, BASIC slot %d, cart slot %d\n",
      settings.bootMode, settings.speed, settings.reuSizeKB,
      settings.kernal.slot == ROMCFG_NO_SLOT ? -1 : settings.kernal.slot,
      settings.basic.slot == ROMCFG_NO_SLOT ? -1 : settings.basic.slot,
      settings.cart.slot == ROMCFG_NO_SLOT ? -1 : settings.cart.slot);
  return true;
}

bool settingsSave() {
  if (!romAreaUsable()) return false;

  static uint8_t page[FLASH_PAGE_SIZE];
  settingsPage(page);   // (optionsMenu.cpp, in flash: before the erase)
  __asm volatile("b 1f\n .space 38\n1:");   // skipped: the code after this function stays where it was (SRAM)

  // The firmware runs from RAM (copy_to_ram) and core 1 isn't running yet, so nothing executes from flash
  // while it is being written; interrupts are off for the duration anyway.
  const uint32_t ints = save_and_disable_interrupts();
  flash_range_erase(SETTINGS_FLASH_OFFSET, FLASH_SECTOR_SIZE);
  flash_range_program(SETTINGS_FLASH_OFFSET, page, FLASH_PAGE_SIZE);
  romFlashSafeTiming();   // the flash ops hand XIP back to the boot ROM's read mode
  restore_interrupts(ints);

  const bool ok = memcmp((const void*)(XIP_BASE + SETTINGS_FLASH_OFFSET), &settings, sizeof(settings)) == 0;
  LOG("Settings: %s\n", ok ? "saved" : "SAVE FAILED (verify)");
  return ok;
}
