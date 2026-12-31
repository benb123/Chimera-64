// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The C64 diagnostic (diag.cpp): hold the freeze button at power on, or !diag on the console.
#define DIAG_SCRATCH 2                  // POWMAN scratch register (0: the menu's marker, 1: the boot stage, 3: midi/lastTune.h)
#define DIAG_MAGIC   0x47414944u        // "DIAG"
#define DIAG_SKIP 0x50494B53u   // "SKIP": a normal boot, though the freeze button may still be down
__attribute__((long_call)) void diagRun();                                     // never returns
__attribute__((long_call)) bool diagCommand(const char* cmd, const char* arg);  // !diag
