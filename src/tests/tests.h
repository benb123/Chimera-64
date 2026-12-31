// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef TESTS_H_
#define TESTS_H_

#include <ctype.h>
#include <stdint.h>
#include "REU/reu.h"

//typedef void    (*reuWriteFunction)(uint16_t addr, uint8_t val);
//typedef uint8_t (*reuReadFunctionAsync)(uint16_t addr);

extern void testKernalROMAndCartReadsVirtual(bool test8KCart = false);
extern void testReadRAM();
extern void testReadAllRAMTest();
extern void testWriteRAM();
extern void testWriteAllRAMTest();
typedef enum { nop, read, write, readwrite } BENCHMARK_OP;
extern void benchmarkReadWriteRAM(BENCHMARK_OP op);
extern void testReadWriteRAMTest(bool report);
extern void testReadWriteAllRAMTest();
extern void testCIA(uint16_t ddra = 0xDD03, bool reporting = true);
extern void testCIAVirtual(uint16_t ddra = 0xDD02, bool reporting = true);
extern void testVICII(bool blankScreen = true, uint8_t rasterSkip = 1);
extern void testLoop();

#endif