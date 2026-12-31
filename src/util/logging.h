// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef LOGGING_H
#define LOGGING_H

extern void LOG(const char* format, ...);  // General log. No timestamp.
extern void DLOG(const char* format, ...); // Debug only. Has timestamp.
extern void logPrintBuffer();              // print everything LOGged since boot (console 'l')
extern volatile bool logCore1OwnsUSB;      // set once core 1 runs the console: core 0's LOGs are queued...
extern void logDrainCore0();               // ... and core 1 prints them

#endif