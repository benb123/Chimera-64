// SPDX-License-Identifier: GPL-3.0-or-later
// The boot options menu's MIDI line and what its section shows (optionsPage.cpp draws it): the port, and which C64 MIDI
// interface the board is (midi.h). Its own file so that its code and constants are in flash
// (ld/section_copy_to_ram_rodata.incl): optionsMenu.cpp's constants are in the frozen SRAM layout.

#include "settings.h"
#include "optionsMenu.h"
#include "midi/midi.h"

static uint8_t chosen() { return settings.midi < MIDI_COUNT ? settings.midi : (uint8_t)MIDI_OFF; }
static uint8_t chosenPort() { return settings.midiPort < MIDI_PORT_COUNT ? settings.midiPort : (uint8_t)MIDI_PORT_OFF; }

const char* midiMenuLabel() { return "MIDI"; }
const char* midiMenuValue(bool available) {
  const bool none = chosenPort() == MIDI_PORT_HOST && chosen() == MIDI_SWIFTLINK;      // (no modem there)
  const uint8_t port = available && !none ? chosenPort() : (uint8_t)MIDI_PORT_OFF;
  const MidiInterfaceInfo& m = midiInterface(port == MIDI_PORT_OFF ? (uint8_t)MIDI_OFF : chosen());
  return port >= MIDI_PORT_USB ? m.onUsb : m.onSerial;
}
uint8_t midiMenuNextPort(uint8_t p, bool back) { return (uint8_t)((p + (back ? MIDI_PORT_COUNT - 1 : 1)) % MIDI_PORT_COUNT); }
// The menu's line changes the port; its section (SPACE) the interface too.
void midiMenuChange(bool back) {
  settings.midiPort = midiMenuNextPort(chosenPort(), back);
  if (!chosen()) settings.midi = MIDI_SEQUENTIAL;
}

uint8_t midiMenuChosenPort() { return chosenPort(); }
uint8_t midiMenuChosen() { return chosen() ? chosen() : (uint8_t)MIDI_SEQUENTIAL; }

const char* midiMenuPort(uint8_t port) {
  static const char* const NAME[MIDI_PORT_COUNT] = { "Off", "Serial (RX/TX pins)", "USB-C to computer", "USB-C MIDI (keyboards, synths)" };
  return NAME[port % MIDI_PORT_COUNT];
}
const char* midiMenuPortHelp(uint8_t port, int line) {
  static const char* const HELP[MIDI_PORT_COUNT][3] = {
    { "No MIDI, no modem.", "", "" },
    { "On the UART header: TX out, RX in.", "3.3V. MIDI needs a circuit for it.", "The console is then on USB only." },
    { "A Mac or PC sees a MIDI port,", "Chimera-64. No other hardware.", "" },
    { "They need a POWERED USB hub: the", "C64 can't power them. No computer", "or modem on USB-C then." },
  };
  return HELP[port % MIDI_PORT_COUNT][line];
}
