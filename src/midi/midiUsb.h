// SPDX-License-Identifier: GPL-3.0-or-later
// MIDI on the USB-C port: the board as a class compliant USB MIDI device, Chimera-64, beside its console.
//
// The C64's program still sees a cartridge's 6850 (midi_model.h), at MIDI's 31250 baud: UART1, looped back in the chip
// and on no pin, takes each byte the program sends and gives it back when its 320us are over. Then it goes into a USB
// MIDI packet, and core 1's next tud_task() (~1ms) sends them. What the computer sends goes into the 6850's ring.
//
// TinyUSB is in the frozen SRAM layout, without its own MIDI class (code and buffers there is no room for). So:
//   - the class is a driver of ours, in flash, that TinyUSB asks the application for (usbd_app_driver_get_cb());
//   - its functions that give it the descriptors and that list are SDK code of a few instructions: their constants are
//     changed at boot (midiUsbUpdate()), before USB starts. tools/midicheck.py checks they are what's expected;
//   - its state and buffers are in the cart's memory with the rest of MIDI's, so nothing happens until midiBoot().
//
// Or the SwiftLink's serial port (acia6551.h): a second CDC function beside the console's, by the same driver. The
// computer opening the port (its DTR) is the 6551's carrier. (On the UART header it is midi.cpp's slUart(), without USB.)
//
// Used by midi.cpp only: the queue's filling is in its .midihot code.
#ifndef MIDI_USB_H_
#define MIDI_USB_H_

#include <stdint.h>
#include "device/dcd.h"
#include "hardware/uart.h"
#include "midi/midi.h"

#define MIDI_PORT_STATE_OFFSET 0xB220u     // in cartSram, after MidiState
#define MIDI_USB_QUEUE 256u                // packets waiting to go: 320us or more each

struct MidiPortState {
  uart_hw_t* uart;                         // the serial port's, or USB's pacer
  uint8_t usb;                             // MIDI is on the USB-C port
  uint8_t serial;                          // and it isn't MIDI: the SwiftLink. Then head, tail and queue are bytes
  volatile uint8_t open;                   // the computer has that port open (on the UART: always)
  uint8_t host;                            // the board is the host (usbHost.h); USB too
  union {
    uint8_t coding[8];                     // the baud rate it asks for (it changes nothing)
    uint32_t hostMoved;                    // the board is the host: how far from its place in flash that code runs (hostCopy())
  };
  // The program's bytes to packets (core 1's UART interrupt)
  uint8_t status, need, have, sysex, msg[3];
  uint8_t rate;                            // the SwiftLink's UART's now: the 6551's control register's low 4 bits
  volatile uint32_t head, tail;            // the interrupt adds at the head, the pump takes at the tail
  volatile uint32_t dropped;               // nobody took them
  // The pump (midiUsbPump(), in tud_task())
  volatile uint8_t armed, sending;         // the endpoints have a transfer
  volatile uint8_t kicked;                 // asked for
  volatile uint32_t kickedAt;
  volatile uint32_t packetsOut, packetsIn;
  dcd_event_t kick;                        // what asks for it
  // (the SwiftLink on the UART: outBuf has its 16 rates' divisors)
  uint8_t outBuf[64] __attribute__((aligned(4))), inBuf[64] __attribute__((aligned(4)));
  uint32_t queue[MIDI_USB_QUEUE];
};

enum UsbKind : uint8_t { USB_PLAIN, USB_WITH_MIDI, USB_WITH_SERIAL };

MIDI_FLASH void midiSerialOpen(bool open);             // midi.cpp: core 1
MIDI_FLASH MidiPortState* midiPortState();             // midi.cpp; null unless MIDI is attached
MIDI_FLASH uint32_t midiRingFree();                    // midi.cpp: room in the 6850's ring

MIDI_FLASH void midiUsbEarly(UsbKind kind);                 // before stdio_init_all(): our driver, and the descriptors
MIDI_FLASH bool midiUsbUpdate(UsbKind kind);                // the descriptors with MIDI or without. True: changed
MIDI_FLASH void midiUsbReconnect();                    // so that the computer reads them again
MIDI_FLASH void midiUsbLeave();                        // core 0, before core 1 starts: off the bus...
MIDI_FLASH void midiUsbJoin();                         // ...core 1, which answers USB from now on: on again
MIDI_FLASH void midiHostStart();                       // core 1: the board is the USB host from now on
MIDI_FLASH void midiUsbPump(void*);                    // core 1, from tud_task()
#endif
