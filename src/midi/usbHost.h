// SPDX-License-Identifier: GPL-3.0-or-later
// USB MIDI keyboards and synths on the board's USB-C port, with or without a hub: the board is the USB host.
// usbHost.c is TinyUSB's host part and a MIDI driver; midiUsb.cpp uses it. All on core 1, from tud_task(); the code is in flash.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define HOST_FLASH __attribute__((long_call))
HOST_FLASH void usbHostStart(void);                       // takes the port over from TinyUSB's device part
// Everything there is to do. QUEUE: a ring of SIZE (a power of 2) USB MIDI packets; those up to HEAD go to every device.
// Returns the new tail: what all of them have had.
HOST_FLASH uint32_t usbHostPump(const uint32_t* queue, uint32_t size, uint32_t tail, uint32_t head);
HOST_FLASH bool usbHostListens(void);                       // a device that takes MIDI is there
HOST_FLASH void usbHostShow(void);                        // a line of text for !midi
// midiUsb.cpp:
HOST_FLASH void usbHostKick(void);                        // (also from the interrupt) have usbHostPump() called soon
HOST_FLASH void usbHostDelay(uint32_t ms);                // waits, with core 1's other work going on
HOST_FLASH uint32_t usbHostRoom(void);                    // MIDI bytes there is room for
HOST_FLASH void usbHostReceived(const uint8_t* packets, uint32_t bytes);
HOST_FLASH void usbHostDevice(bool there, uint32_t address, uint32_t vid, uint32_t pid, bool keys, bool synth);
HOST_FLASH void usbHostFault(const char* what);           // (also from the interrupt)
#ifdef __cplusplus
}
#endif
