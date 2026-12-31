// SPDX-License-Identifier: GPL-3.0-or-later
// Host side of bench816.py: runs its program on the full 65816 core (src/65816/w65816.h) and prints each pattern's
// CPU cycles a pass, and what a pass leaves in memory (the program works: a wrong branch would show here).
//   cc -O2 -o bench816_host bench816_host.c && ./bench816_host prog.bin loadaddress start select counter patterns
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char mem[1 << 24];
static void readRequest(unsigned char bank, unsigned short a);
static void writeData(unsigned char bank, unsigned short a, unsigned char d) { mem[bank << 16 | a] = d; }
static void internalCycle(unsigned char bank, unsigned short a) { (void)bank; (void)a; }
#include <stdbool.h>
static bool isIRQ(void) { return false; }
static bool isNMI(void) { return false; }
static bool isReset(void) { return false; }
#define W65_FETCH_RESPONSE()
#include "../src/65816/w65816.h"
static w65_t c;
static void readRequest(unsigned char bank, unsigned short a) { c.din = mem[bank << 16 | a]; }

int main(int argc, char** argv) {
  if (argc != 7) return 2;
  const unsigned load = strtoul(argv[2], 0, 0), start = strtoul(argv[3], 0, 0), sel = strtoul(argv[4], 0, 0),
                 count = strtoul(argv[5], 0, 0), n = strtoul(argv[6], 0, 0);
  for (unsigned p = 0; p < n; p++) {
    memset(mem, 0, sizeof mem);
    FILE* f = fopen(argv[1], "rb");
    if (!f) return 2;
    const size_t got = fread(mem + load, 1, 0x9000 - load, f);
    fclose(f);
    if (!got) return 2;
    mem[sel] = (unsigned char)p;
    memset(&c, 0, sizeof c);
    c.e = true; c.p = 0x34; c.s = 0x1F0; c.pc = (unsigned short)start;
    unsigned was = 0; unsigned long long at[4] = {0}, native = 0;
    int k = 0;
    while (k < 4 && c.cycles < 2000000) {
      const unsigned long long b = c.cycles;
      w65_exec(&c);
      if (!c.e && k == 3) native += c.cycles - b;
      const unsigned v = mem[count] | mem[count + 1] << 8;
      if (v != was) { if (v != was + 1) { printf("%u bad counter\n", p); return 1; } was = v; at[k++] = c.cycles; }
    }
    if (k < 4 || c.s != 0x1F0 || c.d || c.dbr) { printf("%u didn't come back: pc %02X:%04X s %04X d %04X dbr %02X\n", p, c.pbr, c.pc, c.s, c.d, c.dbr); return 1; }
    if (at[3] - at[2] != at[2] - at[1]) { printf("%u passes differ: %llu %llu\n", p, at[2] - at[1], at[3] - at[2]); return 1; }
    printf("%u %llu %llu\n", p, at[3] - at[2], native);
  }
  return 0;
}
