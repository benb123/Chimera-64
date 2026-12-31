// SPDX-License-Identifier: GPL-3.0-or-later
// The 6510's JIT (m65jit.cpp, m65jit.h) and the 6510's file (emulator6510.cpp). The JIT is its own file so changing
// it doesn't change how emulator6510.cpp compiles: GCC's inlining limits grow with a file's size, and with the JIT in
// that file w65_exec() (the 1MHz core, sensitive to its code and where it is) compiled differently. What the JIT
// needs of that file's statics it gets here, once (jitHostGet()): keep this stable.
#ifndef M65JIT_HOST_H
#define M65JIT_HOST_H
#include <stdint.h>
#include <stdbool.h>

struct w65;
typedef struct {
  const uint8_t* const* rdPage;                            // turbo.h's page map
  const uint8_t* wrPage;
  uint32_t* statCycles;
  const uint32_t* statBusWrites;
  bool (*run)(struct w65* c, uint32_t budget);             // w65f_run()
  uint32_t (*rd)(uint32_t a, uint32_t cyc);                // f_rd()
  uint32_t (*wr)(uint32_t a, uint32_t v, uint32_t cyc);    // f_wr(): true if the batch ends (I/O)
  bool (*irqConfirm)(void);                                // f_irqConfirm()
  bool (*ext)(void);                                       // f_extIrq() || f_extNmi()
} JitHost;

void jitHostGet(JitHost* h);                  // emulator6510.cpp
bool jitRun(struct w65* c, uint32_t budget);  // m65jit.cpp: w65f_run()'s contract
#endif
