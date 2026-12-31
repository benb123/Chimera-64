// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PSRAM_H_
#define PSRAM_H_

// The WeAct RP2350B board's QSPI PSRAM (APS6404L, 8MB) on the QMI's second chip select (GPIO 0). After psramInit()
// it is memory: PSRAM[0 .. psramSize - 1], cached by the XIP cache (shared by both cores, so no locking).

#include <stdint.h>

#define PSRAM ((volatile uint8_t*)0x11000000)  // XIP_BASE + 16MB: chip select 1, cached

// Finds the PSRAM and sets it up as memory for the current clk_sys. Call with core 1 not running (it uses the QMI's
// direct mode, which stops flash access). Returns its size in bytes, 0 if there is none (and again on later calls).
uint32_t psramInit();

extern uint32_t psramFound;   // what psramInit() found: 0 before it, or with no PSRAM. Safe to look at with core 1 running

#endif
