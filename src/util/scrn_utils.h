// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SCRN_UTILS_H
#define SCRN_UTILS_H

// All assumed to be in the default UPPER case mode of the C64.
extern uint8_t ascii_to_screencode(char c);

// Note you must own the bus!
extern void writeC64ScreenMemory(uint8_t x, uint8_t y, const char* str);

// Convert C64 screen code to ASCII (default uppercase mode).
extern char screencode_to_ascii(uint8_t c);

// Note you must own the bus!
extern bool checkC64ScreenMemory(uint8_t x, uint8_t y, const char* expectedStr, int len);

// This is a diagnostic and a welcome banner.
// checks own/free bus (in passive mode only).
// checks reads and writes are consistent.
extern void welcome(bool reuOK, bool reuEnabled, bool is65816, bool passiveMode);

#endif