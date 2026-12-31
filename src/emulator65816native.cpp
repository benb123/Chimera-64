// SPDX-License-Identifier: GPL-3.0-or-later
// The 65816's native mode in turbo (65816/w65fnative.h). Its own file, so that emulator65816.cpp's code stays as it was:
// the compiler inlines more or less in a file by how big it is, and the 1MHz core there is sensitive to its code and
// to where it is. Everything here is in sections of its own (.ovl816_native*), which ld/section_copy_to_ram_text.incl
// puts in the 65816's overlay where the 80 columns' fixed addresses leave gaps.
#include <stdint.h>
#include <stdbool.h>
#include "pico/stdlib.h"
#include "hardware/structs/sio.h"
#include "interface/PicoHardware.h"   // _IRQ, _NMI
#include "resources.h"                // extraRam

extern uint8_t ram[64 * 1024];
extern volatile bool reuIRQ;          // emulator.cpp
extern bool cartNMI;                  // cart.cpp
extern volatile bool copperDue;       // vicFeed.cpp
extern volatile uint32_t w80TurboRate;

// w65_t and decimal mode's sums (w65816.h; its core isn't used here): as emulator65816.cpp has it.
#define W65_NO_CYCLE_COUNT
#define W65_VOL
static inline void readRequest(uint8_t, uint16_t) {}
static inline void writeData(uint8_t, uint16_t, uint8_t) {}
static inline void internalCycle(uint8_t, uint16_t) {}
static inline bool isIRQ() { return false; }
static inline bool isNMI() { return false; }
static inline bool isReset() { return false; }
#define W65_FETCH_RESPONSE()
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "65816/w65816.h"

// emulator65816.cpp's (SHARE() there)
extern "C" {
extern const uint8_t* rdPage816[256];
extern uint8_t wrPage816[256];
extern uint32_t statCycles816;
extern volatile uint8_t* scpuMem816;
extern uint32_t scpuSimmSize816;
extern w65_t cpu816;
uint8_t f_rdl816(uint32_t a, uint32_t c);
bool f_wrl816(uint32_t a, uint8_t v, uint32_t c);
bool f_irqConfirm816();
}
bool w65fnGeneral816(uint32_t budget);

#define FN_FUNC(name)  __attribute__((section(".ovl816_native." #name))) name
#define FN_CONST(name) __attribute__((section(".ovl816_native_const." #name))) name
#define FN_CPU         (&cpu816)
#define statCycles     statCycles816
#define f_rdl          f_rdl816
#define f_wrl          f_wrl816
#define f_irqConfirm   f_irqConfirm816
#define f_general      w65fnGeneral816
#define F_LINES()      (sio_hw->gpio_in)
#define F_IRQ_LOW(g)   (!((g) & (1u << _IRQ)))
#define F_NMI_LOW(g)   (!((g) & (1u << _NMI)))
#define F_DUE()        (copperDue && w80TurboRate)
#define FN_INLINE      static inline __attribute__((always_inline))
FN_INLINE bool f_extIrq() { return reuIRQ; }
FN_INLINE bool f_extNmi() { return cartNMI; }
FN_INLINE const uint8_t* f_codePage(uint32_t p) { return rdPage816[p]; }
// As emulator65816.cpp's scpuBankByte().
FN_INLINE volatile uint8_t* f_bankPtr(uint32_t a) {
  const uint32_t bank = a >> 16;
  if (__builtin_expect(bank == 1, 0)) {
    const uint32_t b = a & 0xFFFF;
    if ((b >> 9) == (0xD200 >> 9)) return (volatile uint8_t*)&extraRam[b - 0xD200];
    return scpuMem816 ? scpuMem816 + b : nullptr;
  }
  if (__builtin_expect(bank >= 0xF6, 0)) {
    if (bank >= 0xF8) return nullptr;
    a &= 0x1FFFF;
  }
  return a < scpuSimmSize816 ? scpuMem816 + a : nullptr;
}
enum { WR_CACHE = 1 };   // turbo.h: ram[] only. Mirrored to the C64 or slow: f_wrl().
FN_INLINE volatile uint8_t* f_wrPage(uint32_t p) { return wrPage816[p] == WR_CACHE ? ram + (p << 8) : nullptr; }
FN_INLINE bool f_wr8(uint16_t a, uint8_t v) {
  if (wrPage816[a >> 8] != WR_CACHE || (a & 0xFFFE) == 0) return false;
  ram[a] = v;
  return true;
}
FN_INLINE bool f_wr16(uint16_t a, uint16_t v) {
  if (wrPage816[a >> 8] != WR_CACHE || (a & 0xFF) == 0xFF || (a & 0xFFFE) == 0) return false;
  *(uint16_t __attribute__((aligned(1), may_alias))*)(ram + a) = v;
  return true;
}

#include "65816/w65fnative.h"
#pragma GCC diagnostic pop
