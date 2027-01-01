// SPDX-License-Identifier: GPL-3.0-or-later
// The MIDI interfaces' numbers and constants (plain: also for the host test). See midi.h.
#ifndef MIDI_TYPES_H_
#define MIDI_TYPES_H_

#include <stdint.h>

#define MIDI_INLINE static inline __attribute__((always_inline))

// Saved in the settings (settings.h `midi`): add new ones at the end.
enum MidiInterface : uint8_t {
  MIDI_OFF = 0,
  MIDI_SEQUENTIAL,
  MIDI_PASSPORT,
  MIDI_DATEL,
  MIDI_NAMESOFT,
  MIDI_MAPLIN,
  MIDI_MOOG,
  MIDI_KERBEROS,
  MIDI_SID_DRUMS,                          // no interface: the SID music's drums as notes (sidDrums.h)
  MIDI_SWIFTLINK,                          // not MIDI: a SwiftLink, a modem's serial port (acia6551.h)
  MIDI_COUNT
};

// Where the MIDI goes, one at a time. Saved too (settings.h `midiPort`): add new ones at the end.
enum MidiPort : uint8_t {
  MIDI_PORT_OFF = 0,
  MIDI_PORT_SERIAL,                        // the UART header: 5-pin DIN plugs, with a MIDI circuit; or a modem
  MIDI_PORT_USB,                           // USB-C to a computer: a USB MIDI device (midiUsb.h)
  MIDI_PORT_HOST,                          // USB-C to keyboards and synths: the board is the USB host (usbHost.h)
  MIDI_PORT_COUNT
};

enum { MIDI_INT_IRQ = 1, MIDI_INT_NMI = 2 };
enum { MIDI_CHIP_6840 = 1, MIDI_CHIP_MOOG = 2, MIDI_CHIP_KERBEROS = 4, MIDI_CHIP_6551 = 8 };
enum { MIDI_NO_REG = 0x100 };              // a register no interface has

struct MidiInterfaceInfo {
  const char* name;                        // !midi's
  const char* label;                       // the options menu's page's (24 characters at most)
  const char* onSerial;                    // and its line, by the port (24 too)
  const char* onUsb;
  uint8_t page, rCtrl, rStat, rTx, rRx;    // $DE or $DF, and the 6850's registers in it
  uint8_t ints, chips;                     // MIDI_INT_*, MIDI_CHIP_*
  const char* notes[4];                    // the options menu's page (38 characters a line)
};

#endif
