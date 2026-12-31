// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef EASYFLASH_MODEL_H
#define EASYFLASH_MODEL_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

enum { EF_CHIP_SIZE = 8192, EF_BANK_SIZE = 2 * EF_CHIP_SIZE, EF_BANKS = 64 };

typedef struct {
  const uint8_t* image;  // Full 1MB image, ROML then ROMH in each bank.
  uint8_t bank, control;
  uint8_t ram[256];
} ef_t;

static inline void ef_reset(ef_t* e) {
  e->bank = 0;
  e->control = 0;
}

static inline void ef_power_on(ef_t* e, const uint8_t* image) {
  e->image = image;
  ef_reset(e);
  memset(e->ram, 0, sizeof e->ram);
}

static inline void ef_lines(const ef_t* e, bool* exrom_low, bool* game_low) {
  *exrom_low = (e->control & 2) != 0;
  // The boot jumper asserts /GAME until bit 2 selects software control.
  *game_low = !(e->control & 4) || (e->control & 1);
}

static inline const uint8_t* ef_roml(const ef_t* e) {
  return e->image + e->bank * EF_BANK_SIZE;
}

static inline const uint8_t* ef_romh(const ef_t* e) {
  return ef_roml(e) + EF_CHIP_SIZE;
}

static inline uint8_t ef_io_read(ef_t* e, uint16_t addr) {
  return (addr >> 8) == 0xDF ? e->ram[addr & 255] : 0xFF;
}

static inline void ef_io_write(ef_t* e, uint16_t addr, uint8_t v) {
  if ((addr >> 8) == 0xDF) e->ram[addr & 255] = v;
  else if ((addr >> 8) == 0xDE) {
    if (addr & 2) e->control = v;
    else e->bank = v & 63;
  }
}

static inline uint16_t ef_be16(const uint8_t* p) {
  return (uint16_t)((p[0] << 8) | p[1]);
}

static inline uint32_t ef_be32(const uint8_t* p) {
  return ((uint32_t)ef_be16(p) << 16) | ef_be16(p + 2);
}

// Use separate input and output buffers. Returns highest bank + 1 or -1 on error.
// Pass a full 1MB output buffer when using the image directly with ef_power_on.
static inline int ef_load_crt(const uint8_t* crt, size_t len, uint8_t* out, size_t out_size) {
  if (!crt || !out || len < 64 || memcmp(crt, "C64 CARTRIDGE   ", 16) ||
      ef_be16(crt + 0x16) != 32) return -1;
  size_t pos = ef_be32(crt + 0x10);
  if (pos < 64 || pos >= len) return -1;

  memset(out, 0xFF, out_size);
  int banks = 0;
  while (pos < len) {
    const uint8_t* chip = crt + pos;
    if (len - pos < 16 || memcmp(chip, "CHIP", 4)) return -1;
    const uint32_t packet = ef_be32(chip + 4);
    const int bank = ef_be16(chip + 10);
    const uint16_t addr = ef_be16(chip + 12);
    if (packet != 16 + EF_CHIP_SIZE || packet > len - pos ||
        ef_be16(chip + 14) != EF_CHIP_SIZE || bank >= EF_BANKS ||
        (size_t)(bank + 1) * EF_BANK_SIZE > out_size) return -1;
    if (addr != 0x8000 && addr != 0xA000 && addr != 0xE000) return -1;
    size_t offset = bank * EF_BANK_SIZE;
    if (addr != 0x8000) offset += EF_CHIP_SIZE;
    memcpy(out + offset, chip + 16, EF_CHIP_SIZE);
    if (bank >= banks) banks = bank + 1;
    pos += packet;
  }
  return banks;
}

#endif
