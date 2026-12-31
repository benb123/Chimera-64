// SPDX-License-Identifier: GPL-3.0-or-later
// MIDI: the C64 MIDI interfaces' registers, on the board's own serial port or as a USB MIDI device (settings.midiPort).
//
// A program written for one of the 1980s cartridges (or the Kerberos) finds its chip at $DExx or $DFxx, with its
// interrupt; the bytes go out and come in on the UART header, GPIO 14 (TX: MIDI OUT) and 15 (RX: MIDI IN), at 31250
// baud. The header is 3.3V logic: it needs a MIDI circuit (an optocoupler on the IN, a driver on the OUT).
//
// Active modes only (virtual 6510 and 65816, any speed). Chosen in the options menu (MIDI; SPACE for the page), or
// with !midi. Off by default, and then nothing here runs.
//
//   - It is attached as a bank switched cartridge is (cart.h): it answers $DE00-$DEFF (the Maplin $DF00-$DFFF), so
//     not together with the Final Cartridge III, EasyFlash or Simons' BASIC. 8K/16K cartridges are fine. The Maplin
//     and the REU both live at $DF00: the REU is off with it.
//   - The interrupt pulls the C64's real _IRQ or _NMI LOW, as the cartridge would: every CPU core sees it.
//   - The serial port is also the console's (the debug probe): with MIDI on it the console is on USB only. With MIDI on
//     USB-C the console is on both, as without MIDI.
//
// Or the SID drums (MIDI_SID_DRUMS, SID_ANALYSER.md): no interface for the C64, but the drums of the music it plays, for the tunes the
// board knows. Nothing at $DExx; not with the 80 columns, nor with a bank switched cartridge (their memory).
//
// midi_types.h: the interfaces. midi_model.h: the chips. midi.cpp: the port, interrupts, boot and console.
// midiUsb.h, midiUsb.cpp: the USB-C port. midiMenu.cpp: the options menu's page. sidDrums.h, sidDrumMaps.h: the SID drums. Host test: tests/test_midi.cpp.

#ifndef MIDI_H_
#define MIDI_H_

#include "midi/midi_types.h"

#define MIDI_FLASH __attribute__((long_call))   // runs from flash: after romFlashSafeTiming() only

// ---- the interfaces ----
MIDI_FLASH const MidiInterfaceInfo& midiInterface(uint8_t id);   // MIDI_OFF's for an unknown one
MIDI_FLASH int midiFind(const char* name);                       // by !midi's name, any case; -1: none

// ---- boot (boot.cpp) ----
// Do the settings ask for MIDI: an interface, and a boot mode with it?
MIDI_FLASH bool midiWanted();
// The SDK's stdio_init_all(), after the USB device's descriptors: with MIDI or without (midiUsb.h).
MIDI_FLASH bool midiStdioInit();
// The console on the serial port or not, as midiWanted(). Early: at 31250 baud a synth would hear the boot log.
MIDI_FLASH void midiConsoleUpdate();
MIDI_FLASH void midiAfterMenu();                                  // the same after the options menu; USB connects anew
// The same before the settings are loaded.
MIDI_FLASH void midiConsoleEarly();
// Attach the chosen interface. Before the feed and core 1 start. False: off, or not possible (logged).
MIDI_FLASH bool midiBoot();
// On core 1, before its loop: its interrupts.
MIDI_FLASH void midiCore1Start();

// ---- running ----
MIDI_FLASH bool midiActive();
MIDI_FLASH bool midiOnSerial();                                  // and the serial port is its own
MIDI_FLASH uint8_t midiCurrent();                                // the interface attached, or MIDI_OFF
MIDI_FLASH void midiReset();                                     // the C64's reset (core 0)
// The board's own use of the port, beside the C64's program (core 1, e.g. console commands):
MIDI_FLASH bool midiSendByte(uint8_t b);                         // to the MIDI OUT; false: still busy after 1ms
MIDI_FLASH bool midiInjectByte(uint8_t b);                       // to the C64, as if it came from the MIDI IN
struct MidiStats { uint32_t received, sent, overruns, badFrames; uint8_t waiting, control; };
MIDI_FLASH bool midiStats(MidiStats& st);
// !midi (see there). False: not this command.
MIDI_FLASH bool midiCommand(const char* cmd, const char* arg);

// ---- the options menu (midiMenu.cpp) ----
MIDI_FLASH const char* midiMenuLabel();
MIDI_FLASH const char* midiMenuValue(bool available);
MIDI_FLASH void midiMenuChange(bool back);                       // left / right on the menu's line

// ---- cart.cpp's way in: the running code's entry points, at cartSram + MIDI_STATE_OFFSET ----
#define MIDI_STATE_OFFSET 0xB000u          // (a multiple of 0x1000, not 0: else cart.cpp's functions, in the frozen SRAM layout, change size)
// The SID drums' mute (sidMute.h): with bit 7 of ioWriteOr[4] emulator.cpp asks, for an armed control register, what to send.
// (It gets the address of its answers too, SidMute's ask: there is no time to load it.)
#define SID_MUTE_ASK    0xB720u          // (cartSram + this is a multiple of 0x100, for hotSidMute(): tools/midicheck.py)
#define SID_MUTE_OFFSET (SID_MUTE_ASK - 48u)
#define SID_MUTE_ARM(ask, a)      ((ask)[(int)((a) & 31u) - 48])
typedef uint8_t (*SidMuteEntry)(uint32_t addr, uint32_t val, const void* ask);
#define SID_MUTE_ENTRY(ask, a, v) (((const SidMuteEntry*)(ask))[-4]((a), (v), (ask)))
extern uint8_t cartSram[];
static inline __attribute__((always_inline)) const uint8_t* sidMuteAskAt() {
  const uint8_t* ask = cartSram + SID_MUTE_ASK;
  __asm volatile("" : "+r"(ask));          // in one register: the compiler folds it into longer code
  return ask;
}
struct MidiEntry {
  uint8_t (*ioRead)(uint16_t addr);
  void (*ioWrite)(uint16_t addr, uint8_t value);
};
MIDI_FLASH void cartAttachMidi(bool io2);                        // cart.cpp

#endif
