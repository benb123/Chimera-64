// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SETTINGS_H_
#define SETTINGS_H_

// Options chosen in the boot options menu (hold C= at power on), saved in their own flash sector
// (SETTINGS_FLASH_OFFSET, see romConfig.h). Neither the firmware UF2 nor the ROM UF2s overwrite it.

#include <stdint.h>
#include "romConfig.h"

enum BootMode : uint8_t {
  BOOT_VANILLA      = 0,  // Chimera-64 inactive: the C64 runs as normal.
  BOOT_PASSIVE      = 1,  // FUTURE: real 6510 + REU.
  BOOT_VIRTUAL_6510 = 2,  // REU, virtual 6510 (the default).
  BOOT_VIRTUAL_65816 = 3, // REU, virtual 65816 (SuperCPU registers).
};

// The virtual 6510 / 65816's speed. Above 1MHz: SuperCPU style turbo (turbo.h), held to the speed, or unthrottled.
// Disk access always runs at 1MHz.
enum SpeedMode : uint8_t {
  SPEED_1MHZ  = 0,        // cycle exact on the C64's bus
  SPEED_MAX   = 1,        // unthrottled
  SPEED_20MHZ = 2,        // as a real SuperCPU
  SPEED_2MHZ  = 3,
  SPEED_4MHZ  = 4,
  SPEED_8MHZ  = 5,
  SPEED_24MHZ = 6,        // (added after the others: saved settings keep their meaning)
  SPEED_32MHZ = 7,
  SPEED_40MHZ = 8,        // 40 and up: beyond the 6510's interpreter (~35MHz flat out): the JIT, when there is one
  SPEED_48MHZ = 9,
  SPEED_64MHZ = 10,
  SPEED_COUNT
};
// How software can change the speed (turbo above 1MHz only).
enum TurboControl : uint8_t {
  TURBO_CTL_OFF  = 0,     // the speed, always
  TURBO_CTL_C128 = 1,     // as a C128 in C64 mode: 1MHz until $D030 bit 0 is set, then the speed (2MHz: a C128's)
  TURBO_CTL_U64REG = 2,   // the Ultimate 64's $D031 speed index (its "U64 Turbo Registers")
  TURBO_CTL_U64BIT = 3,   // $D031, and $D030 bit 0 turns turbo on (its "Turbo Enable Bit")
  TURBO_CTL_COUNT
};
// The virtual 6510 uses its JIT (6502/m65jit.h) at this speed and up, and at MAX; below it, the interpreter.
#define JIT_MIN_MHZ 40
// A SpeedMode's MHz: 0 = unthrottled.
inline uint8_t speedMHz(uint8_t s) {
  static const uint8_t mhz[] = { 1, 0, 20, 2, 4, 8, 24, 32, 40, 48, 64 };
  static_assert(sizeof mhz == SPEED_COUNT, "a MHz per SpeedMode");
  return s < sizeof mhz ? mhz[s] : 1;
}

// The speed to set for `boot` when `s` is asked for: the 65816 has no JIT and doesn't get to 64MHz (~32MHz in BASIC, most
// native code up to ~46MHz), so it has no 64MHz: MAX. For the menu and the console (in main() it would move the SRAM code).
inline uint8_t speedFor(uint8_t boot, uint8_t s) {
  return boot == BOOT_VIRTUAL_65816 && s == SPEED_64MHZ ? (uint8_t)SPEED_MAX : s;
}

#define SETTINGS_MAGIC   0x53343643u  // "C64S"
#define SETTINGS_VERSION 1

struct __attribute__((packed)) ChimeraSettings {
  uint32_t magic;          // SETTINGS_MAGIC
  uint16_t version;        // SETTINGS_VERSION
  uint8_t  bootMode;       // BootMode
  uint8_t  speed;          // SpeedMode
  uint16_t reuSizeKB;      // 0 = REU off
  uint16_t reserved;
  RomRef   kernal;         // ROMCFG_NO_SLOT = the C64's own
  RomRef   basic;
  RomRef   cart;           // ROMCFG_NO_SLOT = none (a real cartridge plugged in is still used)
  uint8_t  turboControl;   // TurboControl
  uint8_t  vicFeed;        // 1 = the Ultimax feed's PIO programs at boot (vicFeed.cpp); 0 = off
  uint8_t  col80;          // 1 = the 80 column mode at boot, once BASIC is at READY (vicFeed.cpp; ESC X: 40/80)
  uint8_t  col80Cells;     // 1 = the 80 column screen in colour: each 8 x 8 cell its characters' (badlines; vicFeed.cpp)
  uint8_t  col80Colour;    // 1 = the 80 column text in its characters' colours; 0 = white on black (vicFeed.cpp)
  uint8_t  col80Border;    // 1 = the 80 columns' top and bottom border BASIC's own colour; 0 = the paper's (vicFeed.cpp)
  uint8_t  col80Ink;       // the 80 columns' default colours (the options menu): bit 7 set = chosen, bits 0-3 the
  uint8_t  col80Paper;     //   colour. Ink: the text (with !w80 colour off; else white); paper: the background
  uint8_t  col80Frame;     //   (R26 at start; not black: the colour cells); frame: the top and bottom border
  uint8_t  muteBootSid;    // 0 = play the boot jingle, 1 = silent from the next reset
  // What each mode had last (the options menu): passive forces 1MHz, turbo control off, no 80 columns and an
  // 8K/16K cart or none; choosing a virtual CPU again brings back its own. Each value + 1; 0 = not set yet.
  uint8_t  speed6510;      // SpeedMode + 1
  uint8_t  speed65816;     //   (not set: 20MHz, as a SuperCPU)
  uint8_t  turbo6510;      // TurboControl + 1
  uint8_t  turbo65816;
  uint8_t  virtualCol80;   // col80 + 1, last chosen with a virtual CPU
  uint8_t  virtualCartSet; // 1 = virtualCart is set
  RomRef   virtualCart;    // the cart last chosen with a virtual CPU
  uint8_t  midi;           // MidiInterface (midi/midi_types.h); 0 = none. Virtual CPUs only; kept in the other modes
  uint8_t  midiPort;       // MidiPort: where its MIDI goes; 0 = off
  uint8_t  sidUnknown;     // 1 = the SID drums of tunes with no map too, learned while they play (midi/sidLearn.h); 0 = off
  uint8_t  sidDrumsOnly;   // 1 = the SID drums the MIDI plays are silent on the SID (midi/sidMute.h); 0 = both play them
  uint8_t  drumCheckOff;   // 0 = a tom fill on the SID drums' MIDI port at the start (midi/drumCheck.h), 1 = not
  uint8_t  jingleVolume;   // the boot jingle and the menu's sounds: 0 = 100%, 1 = 75%, 2 = 50%, 3 = 25% (muteBootSid: off)
  uint8_t  drumCheckVolume; // the drum check, the same (drumCheckOff: off)
  uint8_t  future[1];      // room for new options; 0 = default
  uint32_t crc32;          // of everything above
};

extern ChimeraSettings settings;

// The SID's volume (0-15) at one of the jingle's volumes, where 100% is FULL
__attribute__((always_inline)) static inline uint8_t jingleSidVolume(uint8_t volume, unsigned full) {
  return (uint8_t)((full * (4u - (volume > 3 ? 0u : volume)) + 2u) / 4u);
}

void settingsDefaults(ChimeraSettings& s);
bool settingsLoad();   // into `settings`; false (and defaults) if none saved or invalid
bool settingsSave();   // erase + program the settings sector. Call only before core 1/the emulator start.

// Rebooting into the options menu (SHIFT+SHIFT+INST/DEL): the marker is kept in watchdog scratch 0 and in
// POWMAN scratch 0 (which keeps its value through everything but power loss); either one counts.
#define MENU_REBOOT_SCRATCH 0
#define MENU_REBOOT_MAGIC   0x554E454Du  // "MENU"
// And in C64 RAM (written by core 0 before the reboot; read once the Pico owns the bus again).
#define MENU_REBOOT_RAM 0xCFF0
static const uint8_t MENU_REBOOT_RAM_SIG[4] = { 'M', 'E', 'N', 'U' };
// Core 1 HardFault last session (emulator.cpp core1Watch()): 'C1SF', then PC LR SP CFSR HFSR BFAR (little endian).
#define CORE1_RECORD 0xCFC0
#define CORE1_RECORD_SIZE 28
void setMenuRebootMarker(bool set);
bool menuRebootMarker();

// The options menu, drawn on the C64 screen by the Pico (bus owned, keyboard set up). Edits `settings`;
// returns true if they should be saved.
// (boot.cpp: optionsMenuRun(), optionsMenu.cpp, runs from flash: ld/section_copy_to_ram_rodata.incl.)
bool runOptionsMenu();
__attribute__((long_call)) bool optionsMenuRun();

#endif
