// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "../src/cart/easyflash_model.h"

static uint8_t image[EF_BANKS * EF_BANK_SIZE];
static int failures;

static void check(const char* name, bool ok) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) failures++;
}

static bool lines(const ef_t* e, bool exrom, bool game) {
  bool x, g;
  ef_lines(e, &x, &g);
  return x == exrom && g == game;
}

static void test_model(void) {
  ef_t e;
  ef_power_on(&e, image);
  check("power on Ultimax", lines(&e, false, true) && !e.bank && !e.control);
  ef_io_write(&e, 0xDE02, 7);
  check("16K", lines(&e, true, true));
  ef_io_write(&e, 0xDE02, 6);
  check("8K", lines(&e, true, false));
  ef_io_write(&e, 0xDE02, 5);
  check("Ultimax", lines(&e, false, true));
  ef_io_write(&e, 0xDE02, 4);
  check("off", lines(&e, false, false));
  ef_io_write(&e, 0xDEFF, 0x82);
  check("control mirror, LED and jumper", e.control == 0x82 && lines(&e, true, true));
  ef_io_write(&e, 0xDEFD, 0xFF);
  check("bank mirror and mask", e.bank == 63 && e.control == 0x82);
  check("bank 63 ROML and ROMH", ef_roml(&e) == image + 63*16384 &&
        ef_romh(&e) == image + 63*16384 + 8192);
  check("register reads", ef_io_read(&e, 0xDE00) == 255 && ef_io_read(&e, 0xDEFF) == 255);
  ef_io_write(&e, 0xDF00, 42);
  ef_io_write(&e, 0xDFFF, 99);
  ef_reset(&e);
  check("reset keeps RAM", !e.bank && !e.control && ef_roml(&e) == image &&
        ef_io_read(&e, 0xDF00) == 42 && ef_io_read(&e, 0xDFFF) == 99);
  ef_power_on(&e, image);
  check("power on clears RAM", !ef_io_read(&e, 0xDF00) && !ef_io_read(&e, 0xDFFF));
}

static bool filled(const uint8_t* p, size_t len, uint8_t value) {
  for (size_t i = 0; i < len; i++) if (p[i] != value) return false;
  return true;
}

static void test_crt(void) {
  enum { header = 80, packet = 16 + 8192, capacity = 3 * 16384 };
  static uint8_t crt[header + 4 * packet];
  memcpy(crt, "C64 CARTRIDGE   ", 16);
  crt[0x13] = header;
  crt[0x17] = 32;
  // Bank 2 comes first to check that the last packet needn't be the highest bank.
  for (int i = 0; i < 4; i++) {
    uint8_t* p = crt + header + i * packet;
    memcpy(p, "CHIP", 4);
    p[6] = 0x20;
    p[7] = 0x10;
    p[9] = 2;
    p[11] = i < 2 ? 2 : 0;
    p[12] = i == 1 ? 0xE0 : i == 3 ? 0xA0 : 0x80;
    p[14] = 0x20;
    memset(p + 16, i + 1, 8192);
  }
  check("extended header and bank count", ef_load_crt(crt, sizeof crt, image, capacity) == 3);
  check("bank 0 ROML and A000", filled(image, 8192, 3) && filled(image + 8192, 8192, 4));
  check("missing bank 1", filled(image + 16384, 16384, 255));
  check("bank 2 ROML and E000", filled(image + 32768, 8192, 1) && filled(image + 40960, 8192, 2));
  check("short output", ef_load_crt(crt, sizeof crt, image, capacity - 1) == -1);
  check("truncated data", ef_load_crt(crt, sizeof crt - 1, image, capacity) == -1);
  check("short CHIP header", ef_load_crt(crt, header + 15, image, capacity) == -1);
  check("empty cartridge", ef_load_crt(crt, header, image, capacity) == -1);
  const struct { const char* name; size_t offset; uint8_t value; } bad[] = {
    {"signature", 0, 0}, {"type 3", 0x17, 3}, {"short header", 0x13, 63},
    {"oversized header", 0x10, 1}, {"CHIP tag", header, 0},
    {"packet length", header + 7, 0}, {"bank 64", header + 11, 64},
    {"load address", header + 12, 0x90}, {"chip size", header + 14, 0x10}
  };
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    uint8_t* byte = crt + bad[i].offset;
    const uint8_t saved = *byte;
    *byte = bad[i].value;
    check(bad[i].name, ef_load_crt(crt, sizeof crt, image, sizeof image) == -1);
    *byte = saved;
  }
}

int main(void) {
  test_crt();
  test_model();
  if (failures) return 1;
  puts("ALL PASS");
  return 0;
}
