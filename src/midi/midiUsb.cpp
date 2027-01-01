// SPDX-License-Identifier: GPL-3.0-or-later
// The USB-C port's MIDI class driver and descriptors. See midiUsb.h. All of it runs from flash.

#include <string.h>
#include "pico/stdlib.h"
#include "hardware/structs/resets.h"
#include "hardware/structs/usb.h"
#include "tusb.h"
#include "class/audio/audio.h"             // (constants only: neither class is in the build)
#include "class/midi/midi.h"
#include "class/cdc/cdc.h"
#include "device/usbd_pvt.h"
#include "midi/midiUsb.h"
#include "midi/usbHost.h"
#include <reent.h>
// The C library's, which stdio has already. Weak: an ordinary reference makes the linker take the library's files in
// another order, and that moves memcpy() and others in the frozen SRAM layout
extern "C" __attribute__((weak)) void* _malloc_r(struct _reent*, size_t);
extern "C" __attribute__((weak)) void _free_r(struct _reent*, void*);
#include "interface/busAccess.h"
#include "util/logging.h"
#include "vicFeed.h"
#include "sidCapture.h"

enum { ITF_CDC = 0, ITF_RESET = 2, ITF_MIDI = 3, ITF_COUNT = 5,
       ITF_SERIAL = 3 };                    // (in MIDI's place: two interfaces as well)
enum { EP_CDC_CMD = 0x81, EP_CDC_OUT = 0x02, EP_CDC_IN = 0x82, EP_MIDI_OUT = 0x03, EP_MIDI_IN = 0x83, EP_SERIAL_CMD = 0x84, EP_SIZE = 64 };
enum { STR_MANUF = 1, STR_PRODUCT, STR_SERIAL, STR_CDC, STR_RESET };    // the SDK's (stdio_usb_descriptors.c)
#define MIDI_IAD_LEN 8
#define MIDI_FUNCTION_LEN (TUD_MIDI_DESC_LEN)

// The SDK's configuration, and with it an audio function: MIDI. (The association gives its two interfaces to one driver.)
#define PLAIN_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + 9)
#define WITH_LEN (PLAIN_LEN + MIDI_IAD_LEN + MIDI_FUNCTION_LEN)
#define CONSOLE_AND_RESET \
  TUD_CDC_DESCRIPTOR(ITF_CDC, STR_CDC, EP_CDC_CMD, 8, EP_CDC_OUT, EP_CDC_IN, 64), \
  9, TUSB_DESC_INTERFACE, ITF_RESET, 0, 0, TUSB_CLASS_VENDOR_SPECIFIC, 0x00, 0x01, STR_RESET
static const uint8_t CONFIG_PLAIN[PLAIN_LEN] = {
  TUD_CONFIG_DESCRIPTOR(1, ITF_MIDI, 0, PLAIN_LEN, 0, 250), CONSOLE_AND_RESET };
static const uint8_t CONFIG_MIDI[WITH_LEN] = {
  TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, WITH_LEN, 0, 250), CONSOLE_AND_RESET,
  MIDI_IAD_LEN, TUSB_DESC_INTERFACE_ASSOCIATION, ITF_MIDI, 2, TUSB_CLASS_AUDIO, 0, 0, 0,
  TUD_MIDI_DESCRIPTOR(ITF_MIDI, 0, EP_MIDI_OUT, EP_MIDI_IN, EP_SIZE) };

// Or with a second serial port: the SwiftLink's (its command interface's length: TUD_CDC_DESC_LEN less the association)
#define SERIAL_FUNCTION_LEN (TUD_CDC_DESC_LEN - 8)
#define SERIAL_LEN (PLAIN_LEN + TUD_CDC_DESC_LEN)
static const uint8_t CONFIG_SERIAL[SERIAL_LEN] = {
  TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, SERIAL_LEN, 0, 250), CONSOLE_AND_RESET,
  TUD_CDC_DESCRIPTOR(ITF_SERIAL, 0, EP_SERIAL_CMD, 8, EP_MIDI_OUT, EP_MIDI_IN, EP_SIZE) };

// A version of its own with MIDI: a computer that remembers this device by its numbers sees another one.
#define DEVICE(version) { sizeof(tusb_desc_device_t), TUSB_DESC_DEVICE, 0x0210, TUSB_CLASS_MISC, MISC_SUBCLASS_COMMON, \
  MISC_PROTOCOL_IAD, CFG_TUD_ENDPOINT0_SIZE, 0x2E8A, 0x0009, (version), STR_MANUF, STR_PRODUCT, STR_SERIAL, 1 }
static const tusb_desc_device_t DEVICE_PLAIN = DEVICE(0x0100), DEVICE_MIDI = DEVICE(0x0110), DEVICE_SERIAL = DEVICE(0x0120);
static const char NAME_PLAIN[] = "Pico", NAME_MIDI[] = "Chimera-64";

// ---- the class driver (core 1, in tud_task()) ----
// Asks for the pump: from outside tud_task(), or where an endpoint isn't ready yet.
static void kick(MidiPortState* p) {
  p->kicked = 1;
  p->kickedAt = timer1_hw->timerawl;
  dcd_event_handler(&p->kick, false);
}

static void drvInit() {}
static bool drvDeinit() { return true; }
static void drvReset(uint8_t) {                       // the bus: nothing is under way any more
  MidiPortState* const p = midiPortState();
  if (!p || !p->usb) return;
  p->armed = p->sending = 0;
  p->tail = p->head;
  if (p->serial) midiSerialOpen(false);
}
static uint16_t drvOpen(uint8_t rhport, const tusb_desc_interface_t* itf, uint16_t room) {
  if (itf->bInterfaceNumber != ITF_MIDI) return 0;
  const uint16_t length = itf->bInterfaceClass == TUSB_CLASS_AUDIO ? MIDI_FUNCTION_LEN :
                          itf->bInterfaceClass == TUSB_CLASS_CDC ? SERIAL_FUNCTION_LEN : 0;
  if (!length || room < length) return 0;
  const uint8_t* d = (const uint8_t*)itf;
  for (const uint8_t* const end = d + length; d < end; d = tu_desc_next(d)) {
    if (tu_desc_type(d) == TUSB_DESC_ENDPOINT && !usbd_edpt_open(rhport, (const tusb_desc_endpoint_t*)d)) return 0;
  }
  MidiPortState* const p = midiPortState();
  if (p && p->usb) kick(p);
  return length;
}
// The serial port's: the baud rate is only remembered; DTR says whether someone has the port open.
static bool drvControl(uint8_t rhport, uint8_t stage, const tusb_control_request_t* r) {
  MidiPortState* const p = midiPortState();
  if (!p || !p->serial || r->bmRequestType_bit.type != TUSB_REQ_TYPE_CLASS || (r->wIndex & 0xFFu) != ITF_SERIAL) return false;
  switch (r->bRequest) {
    case CDC_REQUEST_SET_LINE_CODING:
    case CDC_REQUEST_GET_LINE_CODING:
      return stage != CONTROL_STAGE_SETUP || tud_control_xfer(rhport, r, p->coding, sizeof(cdc_line_coding_t));
    case CDC_REQUEST_SET_CONTROL_LINE_STATE:
      if (stage == CONTROL_STAGE_SETUP) return tud_control_status(rhport, r);
      if (stage == CONTROL_STAGE_ACK) {
        const bool open = r->wValue & 1u;
        if (open != (bool)p->open) p->tail = p->head;    // nothing from before
        midiSerialOpen(open);
        midiUsbPump(nullptr);
      }
      return true;
    case CDC_REQUEST_SEND_BREAK:
      return stage != CONTROL_STAGE_SETUP || tud_control_status(rhport, r);
    default:
      return false;
  }
}

// The bytes in a USB MIDI packet, by its code index number (low 4 bits of the first byte)
static uint packetBytes(uint8_t cin) {
  static const uint8_t n[16] = { 0, 0, 2, 3, 3, 1, 2, 3, 3, 3, 3, 3, 2, 2, 3, 1 };
  return n[cin & 15u];
}
static bool drvXfer(uint8_t, uint8_t ep, xfer_result_t result, uint32_t bytes) {
  MidiPortState* const p = midiPortState();
  if (!p || !p->usb) return true;
  if (ep == EP_MIDI_IN) {
    p->sending = 0;
  } else if (ep == EP_MIDI_OUT) {
    if (result == XFER_RESULT_SUCCESS && p->serial) {
      for (uint i = 0; i < bytes; i++) midiInjectByte(p->outBuf[i]);
    } else if (result == XFER_RESULT_SUCCESS) {
      for (uint i = 0; i + 4u <= bytes; i += 4) {
        const uint n = packetBytes(p->outBuf[i]);
        for (uint k = 0; k < n; k++) midiInjectByte(p->outBuf[i + 1u + k]);
        if (n) p->packetsIn = p->packetsIn + 1u;
      }
    }
    p->armed = 0;
  }
  midiUsbPump(nullptr);
  return true;
}

template <typename F> static inline F hostCode(const MidiPortState* p, F f) { return (F)((uintptr_t)f + p->hostMoved); }

// Both directions on: the waiting packets to the computer, and its next ones once there is room for a full transfer.
void midiUsbPump(void*) {
  MidiPortState* const p = midiPortState();
  if (!p || !p->usb) return;
  p->kicked = 0;
  if (p->host) {
    const uint32_t was = p->tail;
    p->tail = hostCode(p, &usbHostPump)(p->queue, MIDI_USB_QUEUE, was, p->head);
    if (hostCode(p, &usbHostListens)()) p->packetsOut = p->packetsOut + (p->tail - was);
    return;
  }
  if (!tud_mounted()) { p->tail = p->head; return; }  // no computer: nothing is kept for later
  if (!p->sending && p->tail != p->head) {
    __dmb();
    uint32_t t = p->tail, n = 0;
    if (p->serial) {                       // (never a full packet: the computer would wait for more to come)
      for (; t != p->head && n < EP_SIZE - 1u; t++, n++) p->inBuf[n] = ((const volatile uint8_t*)p->queue)[t % sizeof p->queue];
    } else for (; t != p->head && n < EP_SIZE; t++, n += 4) memcpy(p->inBuf + n, &p->queue[t % MIDI_USB_QUEUE], 4);
    __dmb();
    p->tail = t;
    p->packetsOut = p->packetsOut + n / 4u;
    p->sending = 1;
    if (!usbd_edpt_xfer(0, EP_MIDI_IN, p->inBuf, (uint16_t)n)) p->sending = 0;
  }
  if (!p->armed && midiRingFree() >= (p->serial ? EP_SIZE : EP_SIZE / 4u * 3u)) {
    p->armed = 1;
    if (!usbd_edpt_xfer(0, EP_MIDI_OUT, p->outBuf, EP_SIZE)) p->armed = 0;
  }
}

// The SDK's own (pico_usb_reset: picotool, 1200 baud), which this list replaces
extern "C" {
void usb_reset_interface_init(void);
void usb_reset_interface_reset(uint8_t rhport);
uint16_t usb_reset_interface_open(uint8_t rhport, tusb_desc_interface_t const* itf_desc, uint16_t max_len);
bool usb_reset_interface_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const* request);
bool usb_reset_interface_xfer_cb(uint8_t rhport, uint8_t ep_addr, xfer_result_t result, uint32_t xferred_bytes);
}
extern const usbd_class_driver_t MIDI_USB_DRIVERS[2];
const usbd_class_driver_t MIDI_USB_DRIVERS[2] = {
  { "RESET", usb_reset_interface_init, drvDeinit, usb_reset_interface_reset, usb_reset_interface_open,
    usb_reset_interface_control_xfer_cb, usb_reset_interface_xfer_cb, nullptr },
  { "MIDI", drvInit, drvDeinit, drvReset, drvOpen, drvControl, drvXfer, nullptr },
};

// ---- the SDK's constants ----
// (through an empty asm: the compiler mustn't know it is a function's code, or it drops what reads it)
template <typename F> static uint16_t* codeOf(F* f) {
  uintptr_t p = (uintptr_t)f & ~(uintptr_t)1;
  __asm volatile ("" : "+r" (p));
  return (uint16_t*)p;
}

// "ldr r0, [pc, #0]; bx lr; .word X": X's place, or null if the function isn't that
template <typename F> static volatile uint32_t* answerOf(F* f) {
  uint16_t* const c = codeOf(f);
  return c[0] == 0x4800 && c[1] == 0x4770 ? (volatile uint32_t*)(c + 2) : nullptr;
}

// Our driver list for the SDK's: "mov r3, r0; movs r2, #1; ldr r0, [pc, #4]; strb r2, [r3]; bx lr; nop; .word list"
static bool driversIn() {
  uint16_t* const c = codeOf(&usbd_app_driver_get_cb);
  if (c[0] != 0x4603 || (c[1] != 0x2201 && c[1] != 0x2202) || c[2] != 0x4801 || c[3] != 0x701A || c[4] != 0x4770) return false;
  c[1] = 0x2202;
  *(volatile uint32_t*)(c + 6) = (uint32_t)(uintptr_t)MIDI_USB_DRIVERS;
  return true;
}

// (strcmp() would go into the frozen SRAM)
static bool same(const char* a, const char* b) {
  for (; *a == *b; a++, b++) if (!*a) return true;
  return false;
}

// The product's name in the SDK's list of strings: the word in tud_descriptor_string_cb() that is a list whose third
// entry is the one or the other.
static void setName(const char* name) {
  const uint32_t* const c = (const uint32_t*)codeOf(&tud_descriptor_string_cb);
  for (uint i = 0; i < 32; i++) {
    const uint32_t w = c[i];
    if (w < SRAM_BASE || w >= SRAM_BASE + 0x80000u || (w & 3u)) continue;
    const char** const list = (const char**)w;
    const uint32_t s = (uint32_t)(uintptr_t)list[STR_PRODUCT];
    if ((s < SRAM_BASE || s >= SRAM_BASE + 0x80000u) && (s < XIP_BASE || s >= XIP_BASE + 0x200000u)) continue;
    if (!same((const char*)s, NAME_PLAIN) && !same((const char*)s, NAME_MIDI)) continue;
    list[STR_PRODUCT] = name;
    return;
  }
}

// Off the bus for this long, for the computer (or a hub) to notice.
static bool dropOff(uint32_t us) {
  if (!(usb_hw->sie_ctrl & USB_SIE_CTRL_PULLUP_EN_BITS)) return false;
  hw_clear_bits(&usb_hw->sie_ctrl, USB_SIE_CTRL_PULLUP_EN_BITS);
  busy_wait_us(us);
  return true;
}

// A virtual CPU's boot: USB is on from stdio_init_all(), but nothing answers until core 1 runs tud_task(), seconds later.
// By then the computer's requests of several tries are waiting, each answered in place of the next (it logs "pipe stalled",
// and after a few "persistent enumeration failures": no USB until the next reset or for good). So off the bus just before
// core 1 starts, and back when it answers.
void midiUsbLeave() { dropOff(5000); }
void midiUsbJoin() { hw_set_bits(&usb_hw->sie_ctrl, USB_SIE_CTRL_PULLUP_EN_BITS); }

bool midiUsbUpdate(UsbKind kind) {
  volatile uint32_t* const config = answerOf(&tud_descriptor_configuration_cb);
  volatile uint32_t* const device = answerOf(&tud_descriptor_device_cb);
  if (!config || !device || codeOf(&usbd_app_driver_get_cb)[1] != 0x2202) return false;   // (no driver for it)
  const uint32_t want = (uint32_t)(uintptr_t)(kind == USB_WITH_MIDI ? CONFIG_MIDI :
                                                    kind == USB_WITH_SERIAL ? CONFIG_SERIAL : CONFIG_PLAIN);
  if (*config == want) return false;
  const bool changed = kind != USB_PLAIN || *config == (uint32_t)(uintptr_t)CONFIG_MIDI ||
                       *config == (uint32_t)(uintptr_t)CONFIG_SERIAL;   // (off at boot: the SDK's stays)
  if (!changed) return false;
  *device = (uint32_t)(uintptr_t)(kind == USB_WITH_MIDI ? &DEVICE_MIDI :
                                 kind == USB_WITH_SERIAL ? &DEVICE_SERIAL : &DEVICE_PLAIN);
  *config = want;
  setName(kind != USB_PLAIN ? NAME_MIDI : NAME_PLAIN);
  __dsb();
  __isb();
  return true;
}

void midiUsbEarly(UsbKind kind) {
  // After !save and !reset (picoReboot(): the core's own reset, which leaves the USB block running) we are still on the
  // bus, and TinyUSB's start is too short a gap: a hub misses it, and the port is dead until the cable is pulled.
  if (resets_hw->reset_done & RESETS_RESET_DONE_USBCTRL_BITS) dropOff(10000);
  if (driversIn()) midiUsbUpdate(kind);
  __dsb();
  __isb();
}

void midiUsbReconnect() {
  if (dropOff(50000)) hw_set_bits(&usb_hw->sie_ctrl, USB_SIE_CTRL_PULLUP_EN_BITS);
}

// ---- the board as the USB host (usbHost.h) ----
extern volatile uint32_t core1Heartbeat;    // emulator.cpp
extern "C" uint32_t __usbhost_start__[], __usbhost_end__[], __HeapLimit;   // ld/section_extra_post_end.incl

// The host's variables are in the last 2KB before the heap's limit: taken from the heap, for good. False: something has them
static bool hostMemory() {
  if (!_malloc_r || !_free_r) return false;
  char* const first = (char*)_malloc_r(_impure_ptr, 8);      // (malloc() itself would be new in the frozen SRAM layout)
  if (!first) return false;
  const size_t n = (size_t)((char*)&__HeapLimit - first) - 32u;                        // from there to (nearly) the end
  char* const all = (char*)_malloc_r(_impure_ptr, n);
  _free_r(_impure_ptr, first);
  return all && all <= (char*)__usbhost_start__ && all + n >= (char*)__usbhost_end__;
}
// Its code runs every millisecond and is as big as the XIP cache: from flash, it put the 80 columns' line jobs out of the cache
// (76 late in 30s, the 6510 at 1MHz; tools/midi80.py +host). So it runs from SRAM, where the SID drums have their memory: with
// them (40 columns only) it stays in flash. All its addresses are whole words (-mlong-calls): those of itself change by as much
// as it moves. tools/midicheck.py checks that no other word looks like one.
#define HOST_CODE_OFFSET 0x4000u            // in cartSram
extern "C" const uint32_t __usbhost_code_start__[], __usbhost_code_end__[];   // ld/section_copy_to_ram_rodata.incl
static void hostCopy(MidiPortState* p) {
  const uint32_t from = (uint32_t)(uintptr_t)__usbhost_code_start__, size = (uint32_t)(uintptr_t)__usbhost_code_end__ - from;
  if (midiCurrent() == MIDI_SID_DRUMS || HOST_CODE_OFFSET + size > MIDI_STATE_OFFSET) return;
  uint32_t* const to = (uint32_t*)(cartSram + HOST_CODE_OFFSET);
  const uint32_t moved = (uint32_t)(uintptr_t)to - from;
  for (uint32_t i = 0; i < size / 4u; i++) {
    const uint32_t w = __usbhost_code_start__[i];
    to[i] = w - from < size ? w + moved : w;
  }
  __dsb();
  __isb();
  p->hostMoved = moved;
}
void midiHostStart() {
  MidiPortState* const p = midiPortState();
  if (!p || !p->host) return;
  ensureSysTickRunning();                   // before core1_entry()'s: usbHostDelay() waits by it, and so does a LOG (w80UartWait())
  if (!hostMemory()) { p->host = p->usb = 0; LOG("USB MIDI: no memory for it\n"); return; }
  dcd_event_t gone;                         // the console's part: nobody is there any more
  memset(&gone, 0, sizeof gone);
  gone.event_id = DCD_EVENT_UNPLUGGED;
  dcd_event_handler(&gone, false);
  hostCopy(p);
  hostCode(p, &usbHostStart)();
  kick(p);
}

void usbHostKick() {
  MidiPortState* const p = midiPortState();
  if (!p || p->kicked) return;
  p->kicked = 1;
  p->kickedAt = timer1_hw->timerawl;
  dcd_event_handler(&p->kick, true);
}
// A device takes up to half a second to be set up, in waits of 10-450ms. Core 1's loop has work at every cycle (emulator.cpp
// core1_entry(); as vicFeed.cpp's w80UartWait())
void usbHostDelay(uint32_t ms) {
  for (const uint32_t since = timer_hw->timerawl; timer_hw->timerawl - since < ms * 1000u; ) {
    core1Heartbeat = core1Heartbeat + 1u;
    if (!copperOn && !sidOn) continue;
    waitPHI2High();
    sleepUntilNsSince(getSysTick(), 200);
    waitPHI2Low();
    sleepUntilNsSince(getSysTick(), 440);
    if (sidOn) sidDrainRam();
    if (copperOn) copperCycle();
  }
}
uint32_t usbHostRoom() { return midiRingFree(); }
void usbHostReceived(const uint8_t* d, uint32_t bytes) {
  MidiPortState* const p = midiPortState();
  if (!p) return;
  for (uint32_t i = 0; i + 4u <= bytes; i += 4) {
    const uint n = packetBytes(d[i]);
    for (uint k = 0; k < n; k++) midiInjectByte(d[i + 1u + k]);
    if (n) p->packetsIn = p->packetsIn + 1u;
  }
}
void usbHostDevice(bool there, uint32_t address, uint32_t vid, uint32_t pid, bool keys, bool synth) {
  if (there) LOG("USB MIDI: device %lu connected (%04lx:%04lx)%s%s\n", (unsigned long)address, (unsigned long)vid, (unsigned long)pid,
                 keys ? ", plays the C64" : "", synth ? ", is played by it" : "");
  else LOG("USB MIDI: device %lu gone\n", (unsigned long)address);
}
void usbHostFault(const char*) {}           // (counted: !midi shows it)
