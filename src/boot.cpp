// SPDX-License-Identifier: GPL-3.0-or-later
// Entry points main() (main_active.cpp) calls at boot, here so that main() doesn't change: the code after it is
// pinned (ld/section_copy_to_ram_text.incl) and main() is the last function of its file. This file sits in the
// room left where optionsMenu.cpp's code was (it runs from flash now).

#include <string.h>
#include "pico/stdlib.h"
#include "interface/busAccess.h"
#include "boot.h"
#include "C64Prg/boot_sid.h"
#include "settings.h"
#include "romConfig.h"
#include "vicFeed.h"
#include "diag.h"
#include "midi/midi.h"
#include "midi/midiUsb.h"
#include "hardware/structs/powman.h"

extern void runEmulatorCore();  // emulator.cpp

extern void detectCartsExRomAndGameModes();
extern bool charROMValid();
extern void scanKeyMatrix(uint8_t matrix[8]);   // main_active.cpp

// VIC-II border codes during boot. Only write with the bus owned and XIP timing set.
enum class BootColour : uint8_t {
  Detect = 0, Bootstrap = 11, Settings = 1,
  RAMFault = 2,       // red: RAM probe, bootstrap install or repeated readback mismatch
  CharFault = 5,      // green: character ROM copy did not validate
  ChecksumFault = 7,  // yellow: physical ROM checksum
  ResetFault = 6,     // blue: CIA1 DDRA did not reset
  ImageFault = 9      // brown: cartridge or selected ROM unavailable, using fallback
};

// Boot border while the VIC is blank. Faults override the stage until recovery advances.
//   0 black       physical ROM detection and checksums
//  11 dark grey   real 6510 reset and character ROM copy (copy_char_rom.s)
//  12 grey        bootstrap parked, character ROM readback and RAM test
//  15 light grey  boot key scan in main_active.cpp
//   1 white       settings and ROM selection, until the menu or KERNAL takes over
// No extra delay. A retry goes back to the stage colour and recovery still runs.
static __attribute__((section(".flashdata.bootBorder"), noinline, long_call))
void bootBorder(BootColour colour) {
  writeIOByte(0xD020, static_cast<uint8_t>(colour));
  waitWriteCompleted();
  // F1 held: Chimera-64 is off for this boot, and core 0 answers USB (main()), not core 1
  if (colour == BootColour::Settings) {
    uint8_t keys[8];
    scanKeyMatrix(keys);
    if (keys[0] & 0x10) midiUsbJoin();
  }
}

// main()'s stdio_init_all(), wrapped by the linker (CMakeLists.txt) so that main() keeps its size: the clock and the
// console are up, and nothing has waited for the C64 yet. The freeze button held (20ms), or !diag before this reset:
// the diagnostic, which never returns.
extern "C" bool __real_stdio_init_all();
// (.hook_text: linked after the other files here, so that it moves none of their code.)
extern "C" __attribute__((section(".hook_text"), noinline)) bool __wrap_stdio_init_all() {
  romFlashSafeTiming();
  const bool ok = midiStdioInit();   // (the SDK's; first the USB device's descriptors)
  const uint32_t asked = powman_hw->scratch[DIAG_SCRATCH];
  bool diag = asked == DIAG_MAGIC;
  if (asked == DIAG_SKIP) {
    powman_hw->scratch[DIAG_SCRATCH] = 0;
  } else if (!diag) {
    diag = true;
    for (int i = 0; i < 20 && diag; i++) { diag = !gpio_get(FREEZE_BUTTON); busy_wait_us(1000); }
  }
  if (diag) {
    romFlashSafeTiming();
    diagRun();
  }
  midiConsoleEarly();   // MIDI on: the boot log mustn't go out of the MIDI OUT
  return ok;
}

// multicore_launch_core1_with_stack(), wrapped as well: core 1 enables the MIDI's interrupts before its loop
// (emulator.cpp's core1_entry(), which keeps its size). Only core 0 comes in here, once per launch.
extern "C" void __real_multicore_launch_core1_with_stack(void (*entry)(void), uint32_t* stack, size_t size);
extern void core1_entry();                                          // emulator.cpp
static __attribute__((section(".hook_text"), noinline)) void core1WithMidi() {
  midiCore1Start();
  core1_entry();
}
extern "C" __attribute__((section(".hook_text"), noinline))
void __wrap_multicore_launch_core1_with_stack(void (*entry)(void), uint32_t* stack, size_t size) {
  __real_multicore_launch_core1_with_stack(entry == core1_entry ? core1WithMidi : entry, stack, size);
}

void bootDetectROMs() {
  romFlashSafeTiming();  // First flash call after overclocking, before settingsLoad().
  bootBorder(BootColour::Detect);
  settingsLoad();  // The real 6510 needs the saved sound choice before the menu.
  midiConsoleUpdate();
  detectCartsExRomAndGameModes();
  bootBorder(BootColour::Bootstrap);
}

static __attribute__((section(".flashdata.silenceBootSid"), noinline, long_call))
void silenceBootSid() {
  for (int reg = 24; reg >= 0; --reg) {
    writeIOByte(0xD400 + reg, 0);
    waitWriteCompleted();
  }
}

void bootFinishChecks() {
  if (!settings.muteBootSid) silenceBootSid();
  bootBorder(BootColour::Settings);
}

bool runOptionsMenu() {
  const bool save = optionsMenuRun();
  midiAfterMenu();       // the serial port: the console's or the MIDI's; USB
  return save;
}

void runEmulator() {
  midiBoot();         // a MIDI interface, if set (before the feed: it has the bank switched cart's memory)
  vicFeedBoot();      // the Ultimax feed's PIO programs, if set
  runEmulatorCore();
}

void bootRamFault(const char* format, int address, int actual, int expected) {
  bootBorder(BootColour::RAMFault);
  LOG(format, address, actual, expected);
}

void bootRamProbeFault(const char* format, int ok, int address, int first, int second) {
  bootBorder(BootColour::RAMFault);
  LOG(format, ok, address, first, second);
}

void bootChecksumFault(const char* format, int address, int sum, int withCarry, int expected) {
  bootBorder(BootColour::ChecksumFault);
  LOG(format, address, sum, withCarry, expected);
}

void bootBootstrapFault(const char* format, int attempt) {
  // The copy has already been read into Pico RAM. If valid, only DDRA failed.
  bootBorder(charROMValid() ? BootColour::ResetFault : BootColour::CharFault);
  LOG(format, attempt);
}

void bootImageFault(const char* format) {
  bootBorder(BootColour::ImageFault);
  LOG(format);
}

// A saved ROM can't be used (applyRomRefs() then loads none of them): the others are loaded, one by one. (An Action Replay
// as the cartridge took JiffyDOS with it.)
static __attribute__((section(".flashdata.loadUsableROMs"), noinline, long_call))
void loadUsableROMs() {
  RomRef none;
  memset(&none, 0, sizeof none);
  none.slot = ROMCFG_NO_SLOT;
  applyRomRefs(settings.kernal, none, none, nullptr);
  applyRomRefs(none, settings.basic, none, nullptr);
  applyRomRefs(none, none, settings.cart, nullptr);
}
void bootRomFault(const char* format) {
  bootImageFault(format);
  loadUsableROMs();
}

extern void installProgram(const char*, uint16_t, const uint8_t*, uint16_t, uint16_t);

// The jingle's volume is the one LDA #$0F, STA $D418 of its program.
static constexpr unsigned jingleVolumeAt() {
  unsigned at = 0, found = 0;
  for (unsigned i = 0; i + 4 < sizeof BOOT_SID; i++)
    if (BOOT_SID[i] == 0xA9 && BOOT_SID[i + 1] == 0x0F && BOOT_SID[i + 2] == 0x8D && BOOT_SID[i + 3] == 0x18 && BOOT_SID[i + 4] == 0xD4) { at = i + 1; found++; }
  return found == 1 ? at : 0;
}
static_assert(jingleVolumeAt());
static __attribute__((section(".flashdata.installJingle"), noinline, long_call))
void installJingle(const char* name, uint16_t address) {
  uint8_t image[sizeof BOOT_SID];
  const auto* from = (const volatile uint8_t*)((uintptr_t)BOOT_SID - XIP_BASE + XIP_NOCACHE_NOALLOC_BASE);
  for (unsigned i = 0; i < sizeof image; i++) image[i] = from[i];
  image[jingleVolumeAt()] = jingleSidVolume(settings.jingleVolume, 15);
  // installProgram verifies each write and uses an 8-bit index. Keep each part below 256.
  constexpr uint16_t split = 128;
  static_assert(sizeof BOOT_SID > split && sizeof BOOT_SID - split < 256);
  installProgram(name, address, image, split, 0);
  installProgram(name, address + split, image + split, sizeof BOOT_SID - split, 0);
}

void installBootstrap(const char* name, uint16_t address, const uint8_t* silent, uint16_t size, uint16_t skip) {
  if (settings.muteBootSid) {
    installProgram(name, address, silent, size, skip);
    return;
  }
  installJingle(name, address);
}
