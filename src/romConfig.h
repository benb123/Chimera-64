// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef ROMCONFIG_H_
#define ROMCONFIG_H_

// The ROM library: alternative KERNALs, BASICs and cartridges held in the RP2350's flash, chosen in the options
// menu (saved in settings). Built with tools/romscan.py / tools/romcfg.py as rom_library.uf2, independent of
// the firmware.
//
// Flash layout (offsets from the start of flash; the firmware itself must stay below ROMCFG_FLASH_OFFSET).
// MUST match tools/romcfg.py.
//
//   SETTINGS_FLASH_OFFSET                  saved options (4KB, settings.cpp; not touched by the UF2s)
//   ROMCFG_FLASH_OFFSET                    unused (4KB; was the boot key table)
//   ROMLIB_FLASH_OFFSET + n * ROMLIB_SLOT  library slot n (n < ROMLIB_SLOTS): 256 byte header, then the image.
//                                          An image bigger than a slot continues into the next slots
//                                          (romLibrarySlotsUsed()); only its first slot has a header.
//   SIDMAPS_FLASH_OFFSET                   the SID drums' maps (midi/sidMaps.h; in the firmware's UF2)
//   SIDKEPT_FLASH_OFFSET                   what the SID drums learned of tunes with no map (midi/sidMemory.h; in no UF2): 512KB
//
// All multi-byte values are little endian. CRCs are CRC-32 (zlib/IEEE, as Python's zlib.crc32).

#include <stdint.h>

#define ROMCFG_FLASH_OFFSET  0x00100000u                           // 1MB
#define SETTINGS_FLASH_OFFSET (ROMCFG_FLASH_OFFSET - 0x1000u)          // saved options (settings.cpp)
#define ROMFLASH_FIRST_OFFSET SETTINGS_FLASH_OFFSET                     // firmware must end below this
#define ROMLIB_FLASH_OFFSET  (ROMCFG_FLASH_OFFSET + 0x1000u)
#define ROMLIB_SLOT_SIZE     0xA000u                               // 40KB: header + up to 40KB-256 image (bigger: consecutive slots)
#define ROMLIB_SLOTS         250                                   // ends at 0xAC5000, inside 16MB flash
                                                                   // (RomRef::slot is 8 bits, 0xFF = none)
#define ROMLIB_HEADER_SIZE   256u
#define SIDMAPS_FLASH_OFFSET (ROMLIB_FLASH_OFFSET + ROMLIB_SLOTS * ROMLIB_SLOT_SIZE)   // 0xAC5000
#define SIDKEPT_FLASH_OFFSET 0x00E00000u                           // (not the flash's last sector: every UF2 erases it, RP2350-E10)

#define ROMLIB_MAGIC         0x52343643u  // "C64R"
#define ROMCFG_VERSION       1

enum RomImageType : uint8_t {
  ROM_TYPE_KERNAL  = 1,  // 8KB at $E000
  ROM_TYPE_BASIC   = 2,  // 8KB at $A000
  ROM_TYPE_CART8K  = 3,  // 8KB at $8000 (8K cart mode, BASIC stays visible)
  ROM_TYPE_CART16K = 4,  // 16KB at $8000-$BFFF (16K cart mode)
  ROM_TYPE_ULTIMAX = 5,  // 16KB: $8000 + $E000, or 8KB: $E000 only (Ultimax mode, no KERNAL)
  ROM_TYPE_CRT     = 6,  // Bank switched cartridge (crtHwType): bankCount banks of bankStride bytes, each
                         // ROML (8KB) then ROMH (8KB) when bankStride is 16KB, else ROML only.
};

// CRT hardware types (as in .crt files and VICE) the emulator supports. Keep in step with tools/romcfg.py.
#define CRT_HW_ACTION_REPLAY  1
#define CRT_HW_FINAL_III      3
#define CRT_HW_SIMONS_BASIC   4
#define CRT_HW_EASYFLASH     32   // read only (cart/easyflash.cpp)
#define CRT_HW_MIDI      0xFFFF   // not a CRT: a MIDI interface's registers (midi/midi.cpp)
#define CRT_MAX_IMAGE         (1024u * 1024u)   // EasyFlash: 64 x 16KB

#define ROM_FLAG_DF00_REU 1   // EasyFlash: the REU at $DF00 unless chosen otherwise on the board (cart/df00.h)

struct __attribute__((packed)) RomImageHeader {   // at the start of a library slot
  uint32_t magic;       // ROMLIB_MAGIC
  uint16_t version;     // ROMCFG_VERSION
  uint8_t  type;        // RomImageType
  uint8_t  flags;       // ROM_FLAG_*
  uint32_t length;      // image bytes (at slot + ROMLIB_HEADER_SIZE)
  uint32_t crc32;       // of the image bytes
  char     name[32];    // NUL padded
  // ROM_TYPE_CRT only (0 otherwise):
  uint16_t crtHwType;   // CRT_HW_*
  uint8_t  crtExrom;    // _EXROM/_GAME from the CRT header (0 = asserted)
  uint8_t  crtGame;
  uint16_t bankCount;
  uint16_t bankStride;  // 8192 or 16384
};

#define ROMCFG_NO_SLOT 0xFF

struct __attribute__((packed)) RomRef {           // 8 bytes
  uint8_t  slot;        // library slot, or ROMCFG_NO_SLOT (= use the C64's own)
  uint8_t  reserved[3];
  uint32_t crc32;       // expected image CRC: catches a slot since overwritten by another ROM
};

// Load the chosen library images (slot ROMCFG_NO_SLOT = the C64's own) over the ROM copies taken from the C64,
// and set the cartridge mode. All or nothing: false (nothing changed, reason logged) if any reference is
// invalid (at boot bootRomFault() then loads those that are not). Call after detectCartsExRomAndGameModes() and before the emulator starts. `name` is for the log.
bool applyRomRefs(const RomRef& kernal, const RomRef& basic, const RomRef& cart, const char* name);

// The ROM library, for the options menu.
bool romIsKernal(uint8_t type);
bool romIsBasic(uint8_t type);
bool romIsCart(uint8_t type);
int  romLibraryList(bool (*wanted)(uint8_t type), uint8_t* slots, int max);  // valid slots of wanted types
bool romLibraryInfo(uint8_t slot, char* name32, uint8_t* type, uint32_t* crc);
uint32_t romLibrarySlotsUsed(uint32_t imageLength);  // consecutive slots an image (plus header) occupies
const char* romTypeName(uint8_t type);
// The CRT hardware type of a slot romLibraryInfo() said is a ROM_TYPE_CRT.
inline const RomImageHeader* romLibraryHeader(uint8_t slot) { return (const RomImageHeader*)(0x10000000u + ROMLIB_FLASH_OFFSET + slot * ROMLIB_SLOT_SIZE); }   // (XIP_BASE)
inline uint16_t romCrtType(uint8_t slot) { return romLibraryHeader(slot)->crtHwType; }
// Its header asks for the REU at $DF00 (cart/df00.h; an EasyFlash one's slot).
inline bool romDf00Reu(uint8_t slot) {
  return slot < ROMLIB_SLOTS &&
         (((const RomImageHeader*)(0x10000000u + ROMLIB_FLASH_OFFSET + slot * ROMLIB_SLOT_SIZE))->flags & ROM_FLAG_DF00_REU);
}
uint32_t romCrc32(const uint8_t* p, uint32_t len);
bool romAreaUsable();  // false if the firmware has grown into the ROM/settings area
void romFlashSafeTiming();  // flash clock safe for XIP reads at our clk_sys (called by romAreaUsable)

#endif
