// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#ifdef __arm__
  #include "pico/stdlib.h"
  #include "pico/critical_section.h"
#endif
#include "logging.h"
#include <string.h>
#include <stdarg.h>

// Everything LOGged is also kept here (from boot until it is full), so the boot log can be seen after a reset
// that dropped the USB connection: console 'l' (logPrintBuffer()).
#define LOG_BUFFER_SIZE (4 * 1024)  // was 16K: SRAM for the 6510's threaded interpreter
static char logBuffer[LOG_BUFFER_SIZE];
static uint32_t logLength = 0;
static bool logFull = false;

#ifdef __arm__
static critical_section_t logLock;   // LOG is used by both cores
static bool logLockInit = false;     // first LOG is on core 0 before core 1 starts
#endif

static void logKeep(const char* s, int n) {
  if (logFull || n <= 0) return;
#ifdef __arm__
  if (!logLockInit) {
    critical_section_init(&logLock);
    logLockInit = true;
  }
  critical_section_enter_blocking(&logLock);
#endif
  const char* full = "\n... (log buffer full)\n";
  const uint32_t room = LOG_BUFFER_SIZE - 1 - strlen(full) - logLength;
  if ((uint32_t)n > room) {
    memcpy(logBuffer + logLength, full, strlen(full));
    logLength += strlen(full);
    logFull = true;
  } else {
    memcpy(logBuffer + logLength, s, n);
    logLength += n;
  }
  logBuffer[logLength] = 0;
#ifdef __arm__
  critical_section_exit(&logLock);
#endif
}

// ---- USB belongs to core 1 once it runs the console (logCore1OwnsUSB) ----
// Writing to stdout runs TinyUSB (tud_task()) on the calling core. With core 0 doing it while core 1 runs USB
// (its IRQ, the console), TinyUSB's state got corrupted: a HardFault calling a null pointer in its USB IRQ, and a
// dead console. So then core 0's LOG lines only queue here, and core 1 prints them (logDrainCore0()).
volatile bool logCore1OwnsUSB = false;
#define CORE0_PENDING_SIZE 4096
static char core0Pending[CORE0_PENDING_SIZE];
static volatile uint32_t core0Head = 0, core0Tail = 0;  // core 0 writes head, core 1 tail

static void core0Queue(const char* s, int n) {
  for (int i = 0; i < n; i++) {
    const uint32_t next = (core0Head + 1) % CORE0_PENDING_SIZE;
    if (next == core0Tail) return;  // full: the rest is still in the log buffer ('l')
    core0Pending[core0Head] = s[i];
    core0Head = next;
  }
}

// Core 1: print what core 0 has LOGged.
void logDrainCore0() {
  while (core0Tail != core0Head) {
    const uint32_t head = core0Head;
    const uint32_t end = head > core0Tail ? head : CORE0_PENDING_SIZE;
    fwrite(core0Pending + core0Tail, 1, end - core0Tail, stdout);
    core0Tail = end % CORE0_PENDING_SIZE;
  }
  fflush(stdout);
}

// General LOG.
void LOG(const char* format, ...)
{
  char line[256];
  va_list args;
  va_start (args, format);
  const int n = vsnprintf(line, sizeof(line), format, args);
  va_end (args);
  const int len = n < (int)sizeof(line) ? n : (int)sizeof(line) - 1;
  logKeep(line, len);
#ifdef __arm__
  if (logCore1OwnsUSB && get_core_num() == 0) {
    core0Queue(line, len);
    return;
  }
#endif
  fputs(line, stdout);
  fflush(stdout);
}

void logPrintBuffer() {
  printf("\n--- LOG since boot (%lu bytes) ---\n", (unsigned long)logLength);
  for (uint32_t i = 0; i < logLength; i += 256) {   // in pieces: the USB stdio buffer is small
    printf("%.256s", logBuffer + i);
    fflush(stdout);
  }
  printf("\n--- END LOG ---\n");
}
