// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "interface/busAccess.h"
#include "vicFeed.h"

#ifdef PICOBOARD
    #include "pico/cyw43_arch.h"
#endif


// All assumed to be in the default UPPER case mode of the C64.
uint8_t ascii_to_screencode(char c) {
    if (c >= 'a' && c <= 'z') return c - 96;
    if (c >= 'A' && c <= 'Z') return c - 64;
    if (c >= ' ' && c <= '@') return c;
    return (uint8_t)c;
}

// Note you must own the bus!
void writeC64ScreenMemory(uint8_t x, uint8_t y, const char* str) {
    uint16_t a = 0x400 + x + (y * 40);
    for (const char* s = str; *s; s++) writeByte(a++, ascii_to_screencode(*s));
    w80WelcomeText(x, y, str);   // the 80 columns' screen too, when they're on (vicFeed.cpp)
}

// Convert C64 screen code to ASCII (default uppercase mode).
char screencode_to_ascii(uint8_t c) {
    if (c >= 1 && c <= 26) return c + 64;
    if (c >= ' ' && c <= '@') return c;
    return (char)c;
}

// Note you must own the bus!
bool checkC64ScreenMemory(uint8_t x, uint8_t y, const char* expectedStr, int len) {
    const uint16_t a = 0x400 + x + (y * 40);
    for (uint16_t i = 0; i < len; i++) {
        uint8_t b = readByte(a + i);
        if (expectedStr[i] != screencode_to_ascii(b)) {
            writeByte(a + 40 + i, 30); // Write an up arrow under error.
            writeByte(a + 80 + i, b);  // The byte that was READ (often ' '/SPACE).
            return false;
        }
    }
    return true;
}

// This is a diagnostic and a welcome banner.
// checks own/free bus.
// checks reads and writes are consistent.
void welcome(bool reuOK, bool reuEnabled, bool is65816, bool passiveMode) {
    const char* welcome     = "CHIMERA-64";
    const char* welcomeWipe = "          ";
    uint8_t welcomeLen = strlen(welcome);
    uint8_t msgWelcomeCol = 20 - (welcomeLen / 2) - 1;
    uint8_t msgRow = 4;
    uint8_t lhsMessage = 0;
    uint8_t rhsMessage = 26;
    const uint MEM_CHECK_TRIES = 1024;

    // Welcome messages plus C64 RAM Read/Write check. A simple visual check for corruption.
    bool memCheckPass = true;
    uint pass = 0;

    // Blank screen to test
    //writeByte(53265, 27 & ~16);

    // Passive mode: take the bus once, here (called on the 6510's opcode fetch at $E444: its next cycle is a read,
    // where _DMA stops it cleanly). Taking it for every pass caught the 6510 in the middle of writes (lost KERNAL
    // writes: the keyboard went haywire).
    if (passiveMode) {
        ownBuses();
    }
    for (; pass < MEM_CHECK_TRIES; pass++) {

        writeC64ScreenMemory(msgWelcomeCol, msgRow, welcome);
        // "v" = the virtual (emulated) CPU; passive mode runs the C64's own 6510.
        writeC64ScreenMemory(msgWelcomeCol + 2, msgRow + 1, passiveMode ? "  6510" : is65816 ? "v65816" : " v6510");
        
        if (reuEnabled) {
            if (!reuOK) {
                writeC64ScreenMemory(rhsMessage, msgRow, "REU RAM FAIL!");
            }
        } else {
            writeC64ScreenMemory(rhsMessage, msgRow, "REU DISABLED");     
        }
        // Verify string matches
        memCheckPass = memCheckPass && 
            checkC64ScreenMemory(msgWelcomeCol, msgRow, welcome, welcomeLen);
        if (!memCheckPass) break;

        writeC64ScreenMemory(msgWelcomeCol, msgRow, welcomeWipe);
    }

    if (memCheckPass) {
        // Put the last message back.
        writeC64ScreenMemory(msgWelcomeCol, msgRow, welcome);
    } else {
        writeC64ScreenMemory(lhsMessage, msgRow, "C64 R/W FAIL?");     
        char str[32];
        sprintf(str, "Pass %d", pass);
        writeC64ScreenMemory(rhsMessage, msgRow + 1, str);     
    }

    // Un-blank screen to test
    //writeByte(53265, 27 | 16);

    if (passiveMode) {
        freeBuses();
    }
}
