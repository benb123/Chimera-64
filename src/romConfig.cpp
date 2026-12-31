// SPDX-License-Identifier: GPL-3.0-or-later
// The ROM library in flash (tools/romcfg.py), chosen in the options menu. See romConfig.h.

#include <string.h>
#include "pico/stdlib.h"
#include "hardware/regs/addressmap.h"
#include "hardware/structs/qmi.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "util/logging.h"
#include "resources.h"
#include "romConfig.h"
#include "cart.h"

extern uint8_t romCartLow[8 * 1024]; // $8000-$9FFF
extern uint8_t romBASIC[8 * 1024];   // Or cart high ($A000, or $E000 in Ultimax mode).
#define romCartHi romBASIC
extern uint8_t romKernal[8 * 1024];
extern uint8_t exRomAndGameUpperBits;

static_assert(sizeof(RomImageHeader) == 56, "layout must match tools/romcfg.py");
static_assert(sizeof(RomRef) == 8, "layout must match tools/romcfg.py");
static_assert(ROMLIB_SLOTS < ROMCFG_NO_SLOT, "slot numbers are 8 bits, 0xFF = none");
static_assert(ROMLIB_FLASH_OFFSET + ROMLIB_SLOTS * ROMLIB_SLOT_SIZE <= PICO_FLASH_SIZE_BYTES, "ROM area > flash");

extern char __flash_binary_end;  // linker: end of the firmware image in flash


static const uint8_t* flashAt(uint32_t offset) {
  return (const uint8_t*)(XIP_BASE + offset);
}

// CRC-32 (IEEE, reflected, as zlib.crc32). Boot time only, so no table.
uint32_t romCrc32(const uint8_t* p, uint32_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  while (len--) {
    crc ^= *p++;
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

// The firmware runs from RAM with clk_sys overclocked and never touched flash after boot, so the QMI
// (flash interface) divider left by the boot code for ~150MHz would now clock the flash several times too
// fast: XIP reads return garbage (no ROM library, no saved settings). Slow it to <= ~66MHz before reading
// flash. Nothing else here uses flash, so this costs nothing. Also needed after flash writes, which hand
// XIP back to the boot ROM's read mode.
void romFlashSafeTiming() {
  const uint32_t sys = clock_get_hz(clk_sys);
  uint32_t div = (sys + 65999999u) / 66000000u;
  if (div < 2) div = 2;
  if (div > 255) div = 255;
  qmi_hw->m[0].timing = (qmi_hw->m[0].timing & ~(QMI_M0_TIMING_CLKDIV_BITS | QMI_M0_TIMING_RXDELAY_BITS)) |
                        (div << QMI_M0_TIMING_CLKDIV_LSB) | (2u << QMI_M0_TIMING_RXDELAY_LSB);
  __dsb();
  __isb();
}

bool romAreaUsable() {
  romFlashSafeTiming();
  if ((uint32_t)(uintptr_t)&__flash_binary_end - XIP_BASE > ROMFLASH_FIRST_OFFSET) {
    LOG("ROM config: firmware (%lu bytes) overlaps the ROM/settings area at 0x%lx: disabled\n",
        (unsigned long)((uintptr_t)&__flash_binary_end - XIP_BASE), (unsigned long)ROMFLASH_FIRST_OFFSET);
    return false;
  }
  return true;
}

const char* romTypeName(uint8_t type) {
  switch (type) {
    case ROM_TYPE_KERNAL:  return "KERNAL";
    case ROM_TYPE_BASIC:   return "BASIC";
    case ROM_TYPE_CART8K:  return "CART8K";
    case ROM_TYPE_CART16K: return "CART16K";
    case ROM_TYPE_ULTIMAX: return "ULTIMAX";
    case ROM_TYPE_CRT:     return "CRT";
    default:               return "?";
  }
}

uint32_t romLibrarySlotsUsed(uint32_t imageLength) {
  return (ROMLIB_HEADER_SIZE + imageLength + ROMLIB_SLOT_SIZE - 1) / ROMLIB_SLOT_SIZE;
}

static bool crtLayoutOk(const RomImageHeader* h) {
  return (h->crtHwType == CRT_HW_ACTION_REPLAY || h->crtHwType == CRT_HW_FINAL_III ||
          h->crtHwType == CRT_HW_SIMONS_BASIC || h->crtHwType == CRT_HW_EASYFLASH) &&
         (h->bankStride == 8192 || h->bankStride == 16384) && h->bankCount > 0 &&
         h->length == (uint32_t)h->bankCount * h->bankStride && h->length <= CRT_MAX_IMAGE;
}

static bool typeLengthOk(uint8_t type, uint32_t length) {
  switch (type) {
    case ROM_TYPE_KERNAL:
    case ROM_TYPE_BASIC:
    case ROM_TYPE_CART8K:  return length == 8192;
    case ROM_TYPE_CART16K: return length == 16384;
    case ROM_TYPE_ULTIMAX: return length == 8192 || length == 16384;
    case ROM_TYPE_CRT:     return length > 0 && length <= CRT_MAX_IMAGE;  // and crtLayoutOk()
    default:               return false;
  }
}

// A valid library image in `slot`, or nullptr (`why` says what's wrong, if not null).
static const RomImageHeader* slotHeader(uint8_t slot, const char** why) {
  if (slot >= ROMLIB_SLOTS) { if (why) *why = "no such slot"; return nullptr; }
  const uint32_t off = ROMLIB_FLASH_OFFSET + slot * ROMLIB_SLOT_SIZE;
  const RomImageHeader* h = (const RomImageHeader*)flashAt(off);
  if (h->magic != ROMLIB_MAGIC || h->version != ROMCFG_VERSION) { if (why) *why = "empty"; return nullptr; }
  if (!typeLengthOk(h->type, h->length) || (h->type == ROM_TYPE_CRT && !crtLayoutOk(h))) {
    if (why) *why = "bad type/length";
    return nullptr;
  }
  if (slot + romLibrarySlotsUsed(h->length) > ROMLIB_SLOTS) { if (why) *why = "runs past the library"; return nullptr; }
  if (romCrc32(flashAt(off + ROMLIB_HEADER_SIZE), h->length) != h->crc32) { if (why) *why = "corrupt"; return nullptr; }
  return h;
}

static const uint8_t* slotImage(uint8_t slot) {
  return flashAt(ROMLIB_FLASH_OFFSET + slot * ROMLIB_SLOT_SIZE + ROMLIB_HEADER_SIZE);
}

int romLibraryList(bool (*wanted)(uint8_t type), uint8_t* slots, int max) {
  int n = 0;
  if (!romAreaUsable()) return 0;
  for (uint32_t s = 0; s < ROMLIB_SLOTS && n < max; s++) {
    const RomImageHeader* h = slotHeader((uint8_t)s, nullptr);
    if (!h) continue;
    if (wanted(h->type)) slots[n++] = (uint8_t)s;
    s += romLibrarySlotsUsed(h->length) - 1;  // skip the slots the image continues into
  }
  if (n == 0) {
    // Diagnosis: what is actually at the start of library slot 0.
    const uint32_t* l = (const uint32_t*)flashAt(ROMLIB_FLASH_OFFSET);
    LOG("ROM library: none found. Flash +0x%lx: %08lx %08lx (expect 52343643)\n",
        (unsigned long)ROMLIB_FLASH_OFFSET, (unsigned long)l[0], (unsigned long)l[1]);
  }
  return n;
}

bool romLibraryInfo(uint8_t slot, char* name, uint8_t* type, uint32_t* crc) {
  const RomImageHeader* h = slotHeader(slot, nullptr);
  if (!h) return false;
  if (name) { memcpy(name, h->name, 32); name[31] = 0; }
  if (type) *type = h->type;
  if (crc) *crc = h->crc32;
  return true;
}

// Check one reference: true if unused, or a valid image of an allowed type with the expected CRC.
static bool checkRef(const char* what, const RomRef& ref, bool (*allowed)(uint8_t), const RomImageHeader** out) {
  *out = nullptr;
  if (ref.slot == ROMCFG_NO_SLOT) return true;
  const char* why = nullptr;
  const RomImageHeader* h = slotHeader(ref.slot, &why);
  if (!h) {
    LOG("ROM config: %s slot %u is %s (upload rom_library.uf2)\n", what, ref.slot, why);
    return false;
  }
  if (h->crc32 != ref.crc32) {
    LOG("ROM config: %s slot %u now holds a different ROM (\"%.32s\") than expected\n", what, ref.slot, h->name);
    return false;
  }
  if (!allowed(h->type)) {
    LOG("ROM config: %s slot %u is a %s\n", what, ref.slot, romTypeName(h->type));
    return false;
  }
  *out = h;
  return true;
}

bool romIsKernal(uint8_t t) { return t == ROM_TYPE_KERNAL; }
bool romIsBasic(uint8_t t)  { return t == ROM_TYPE_BASIC; }
bool romIsCart(uint8_t t)   {
  return t == ROM_TYPE_CART8K || t == ROM_TYPE_CART16K || t == ROM_TYPE_ULTIMAX || t == ROM_TYPE_CRT;
}

bool applyRomRefs(const RomRef& kref, const RomRef& bref, const RomRef& cref, const char* name) {
  if (!romAreaUsable()) return false;

  // Check everything first: all or nothing.
  const RomImageHeader *hk, *hb, *hc;
  if (!checkRef("KERNAL", kref, romIsKernal, &hk) || !checkRef("BASIC", bref, romIsBasic, &hb) ||
      !checkRef("cart", cref, romIsCart, &hc)) {
    return false;
  }
  if (!hk && !hb && !hc) return true;  // Nothing to change: the C64's own ROMs.
  if (hc && hc->type == ROM_TYPE_CRT) {
    const char* why = nullptr;
    if (!cartSupported(hc, &why)) {
      LOG("ROM config: cart \"%.32s\" (CRT type %u, %u x %uKB banks): %s\n",
          hc->name, hc->crtHwType, hc->bankCount, hc->bankStride / 1024, why);
      return false;
    }
  }

  // romCartHi is the same buffer as romBASIC: a 16K or Ultimax cart replaces BASIC (not visible in those
  // modes anyway).
  if (hk) memcpy(romKernal, slotImage(kref.slot), 8192);
  if (hb) memcpy(romBASIC, slotImage(bref.slot), 8192);
  if (hc) {
    const uint8_t* cart = slotImage(cref.slot);
    switch (hc->type) {
      case ROM_TYPE_CRT:
        cartAttach(hc, cart);  // sets the memory map itself (power-on mode)
        break;
      case ROM_TYPE_CART8K:
        memcpy(romCartLow, cart, 8192);
        exRomAndGameUpperBits = MODE_8KCART;
        break;
      case ROM_TYPE_CART16K:
        memcpy(romCartLow, cart, 8192);
        memcpy(romCartHi, cart + 8192, 8192);
        exRomAndGameUpperBits = MODE_16KCART;
        break;
      case ROM_TYPE_ULTIMAX:
        if (hc->length == 16384) {
          memcpy(romCartLow, cart, 8192);
          memcpy(romCartHi, cart + 8192, 8192);
        } else {
          memset(romCartLow, 0xFF, 8192);
          memcpy(romCartHi, cart, 8192);
        }
        exRomAndGameUpperBits = MODE_UMAX;
        cartHi = romCartHi;    // (cart.cpp) for the VIC-II's ROMH fetches below
        break;
    }
  }
  pla = PLA[exRomAndGameUpperBits | (virtualPort[1] & 0x07)];
  if (hc && hc->type == ROM_TYPE_ULTIMAX) cartVICShadowSync();  // the real VIC-II can't see our ROMH

  LOG("ROMs%s%s:%s%.32s%s%.32s%s%.32s PLA mode 0x%02x\n", name ? " " : "", name ? name : "",
      hk ? " KERNAL=" : "", hk ? hk->name : "", hb ? " BASIC=" : "", hb ? hb->name : "",
      hc ? " CART=" : "", hc ? hc->name : "", exRomAndGameUpperBits);
  return true;
}
