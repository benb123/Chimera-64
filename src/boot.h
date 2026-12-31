// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdint.h>

void bootDetectROMs();
void bootFinishChecks();
void installBootstrap(const char* name, uint16_t address, const uint8_t* silent, uint16_t size, uint16_t skip);

// Match the existing LOG calls so the code before cartIORead stays the same size.
void bootRamFault(const char* format, int address, int actual, int expected);
void bootRamProbeFault(const char* format, int ok, int address, int first, int second);
void bootChecksumFault(const char* format, int address, int sum, int withCarry, int expected);
void bootBootstrapFault(const char* format, int attempt);
void bootImageFault(const char* format);
void bootRomFault(const char* format);     // the same, then loads each of the saved ROMs that can be used
