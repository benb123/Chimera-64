// SPDX-License-Identifier: GPL-3.0-or-later
// See usbHost.h. The SDK's TinyUSB is built for its device part, in the frozen SRAM layout. Its host part is built here, in
// this one file, with settings (usbHostConfig.h) and names of its own, in flash (ld/section_copy_to_ram_rodata.incl).
// Its variables are in the 2KB at the end of SRAM (ld/section_extra_post_end.incl), cleared by usbHostStart(): an
// initialiser here does nothing.

// The functions and variables that both parts have
#define tu_desc_find host_tu_desc_find
#define tu_desc_find2 host_tu_desc_find2
#define tu_desc_find3 host_tu_desc_find3
#define tu_desc_get_interface_total_len host_tu_desc_get_interface_total_len
#define tu_edpt_bind_driver host_tu_edpt_bind_driver
#define tu_edpt_claim host_tu_edpt_claim
#define tu_edpt_release host_tu_edpt_release
#define tu_edpt_stream_deinit host_tu_edpt_stream_deinit
#define tu_edpt_stream_init host_tu_edpt_stream_init
#define tu_edpt_stream_read host_tu_edpt_stream_read
#define tu_edpt_stream_read_xfer host_tu_edpt_stream_read_xfer
#define tu_edpt_stream_write host_tu_edpt_stream_write
#define tu_edpt_stream_write_available host_tu_edpt_stream_write_available
#define tu_edpt_stream_write_xfer host_tu_edpt_stream_write_xfer
#define tu_edpt_stream_write_zlp_if_needed host_tu_edpt_stream_write_zlp_if_needed
#define tu_edpt_validate host_tu_edpt_validate
#define tu_fifo_advance_read_pointer host_tu_fifo_advance_read_pointer
#define tu_fifo_advance_write_pointer host_tu_fifo_advance_write_pointer
#define tu_fifo_clear host_tu_fifo_clear
#define tu_fifo_config host_tu_fifo_config
#define tu_fifo_correct_read_pointer host_tu_fifo_correct_read_pointer
#define tu_fifo_correct_write_pointer host_tu_fifo_correct_write_pointer
#define tu_fifo_count host_tu_fifo_count
#define tu_fifo_empty host_tu_fifo_empty
#define tu_fifo_full host_tu_fifo_full
#define tu_fifo_get_read_info host_tu_fifo_get_read_info
#define tu_fifo_get_write_info host_tu_fifo_get_write_info
#define tu_fifo_overflowed host_tu_fifo_overflowed
#define tu_fifo_peek host_tu_fifo_peek
#define tu_fifo_peek_n host_tu_fifo_peek_n
#define tu_fifo_read host_tu_fifo_read
#define tu_fifo_read_n host_tu_fifo_read_n
#define tu_fifo_remaining host_tu_fifo_remaining
#define tu_fifo_set_overwritable host_tu_fifo_set_overwritable
#define tu_fifo_write host_tu_fifo_write
#define tu_fifo_write_n host_tu_fifo_write_n
#define _hw_endpoint_buffer_control_update32 host_hw_endpoint_buffer_control_update32
#define hw_endpoint_reset_transfer host_hw_endpoint_reset_transfer
#define hw_endpoint_start_next_buffer host_hw_endpoint_start_next_buffer
#define hw_endpoint_xfer_continue host_hw_endpoint_xfer_continue
#define hw_endpoint_xfer_start host_hw_endpoint_xfer_start
#define e15_last_sof host_e15_last_sof
#define rp2040_usb_init host_rp2040_usb_init

#include <string.h>
#include "pico/stdlib.h"
#include "hardware/irq.h"
#include "hardware/structs/scb.h"
#include "hardware/structs/usb.h"
#include "pico/critical_section.h"
// A spin lock of its own for its queue, once: the stack may start again many times (begin())
static spin_lock_t* queueLock;
static void queueLockInit(critical_section_t* c) {
  if (!queueLock) { critical_section_init(c); queueLock = c->spin_lock; }
  else { c->spin_lock = queueLock; c->save = 0; }
}
#define critical_section_init(c) queueLockInit(c)
#define critical_section_deinit(c) ((void)(c))
#include "tusb_option.h"
#include "osal/osal.h"
#include "class/audio/audio.h"
#include "midi/usbHost.h"

#define osal_task_delay(ms) usbHostDelay(ms)
// A fault on the bus must not stop the C64: it is noted, and the stack starts again (usbHostPump())
#undef panic
#define panic(...) fault("USB error")
static volatile uint8_t faulted;
static void fault(const char* what) { faulted = 1; usbHostFault(what); usbHostKick(); }
// Our interrupt is put in the vector table itself (usbHostStart()): TinyUSB's device part has the SDK's shared handler
#define irq_add_shared_handler(irq, handler, order) ((void)(handler))
#define irq_remove_handler(irq, handler) ((void)(handler))

#include "common/tusb_fifo.c"
#define tusb_init host_tusb_init
#define tusb_inited host_tusb_inited
#include "tusb.c"
#undef tusb_init
#undef tusb_inited
#include "portable/raspberrypi/rp2040/rp2040_usb.c"
#include "portable/raspberrypi/rp2040/hcd_rp2040.c"
#define hcd_deinit hcd_deinit_default           // (its weak ones, beside hcd_rp2040.c's in one file)
#define hcd_configure hcd_configure_default
#include "host/usbh.c"
#undef hcd_deinit
#undef hcd_configure
#include "host/hub.c"

// ---- the MIDI driver ----
enum { DEVICES = CFG_TUH_DEVICE_MAX, PACKETS = 16, STUCK_US = 250000, ENUM_US = 8000000 };
typedef struct {
  uint8_t address, epIn, epOut;       // 0: none
  uint8_t ready, reading, waiting;    // configured; a transfer is under way; IN has data there was no room for
  uint8_t writing, outMax;
  uint8_t got;                        // bytes of IN
  uint32_t tail, since;               // OUT: its place in the queue; when its transfer started
  uint8_t in[64] __attribute__((aligned(4)));
} MidiDevice;
static MidiDevice dev[DEVICES];
static uint8_t out[64] __attribute__((aligned(4)));   // (one for all: a single packet is copied as its transfer starts)
static uint32_t headNow, enumSince, faults;

static MidiDevice* find(uint8_t address) {
  for (int i = 0; i < DEVICES; i++) if (dev[i].address == address) return &dev[i];
  return NULL;
}
static bool midiInit(void) { memset(dev, 0, sizeof dev); return true; }
static bool midiDeinit(void) { return true; }
static bool midiOpen(uint8_t rhport, uint8_t address, tusb_desc_interface_t const* itf, uint16_t room) {
  (void)rhport;
  if (itf->bInterfaceClass != TUSB_CLASS_AUDIO) return false;
  const uint8_t* d = (const uint8_t*)itf;
  const uint8_t* const end = d + room;
  bool streaming = false;
  MidiDevice* m = NULL;
  for (; d + 2 <= end && d[0] >= 2 && d + d[0] <= end; d = tu_desc_next(d)) {
    if (tu_desc_type(d) == TUSB_DESC_INTERFACE) {
      const tusb_desc_interface_t* const i = (const tusb_desc_interface_t*)d;
      streaming = i->bInterfaceClass == TUSB_CLASS_AUDIO && i->bInterfaceSubClass == 3 && i->bAlternateSetting == 0;
    } else if (streaming && tu_desc_type(d) == TUSB_DESC_ENDPOINT) {
      tusb_desc_endpoint_t e;
      memset(&e, 0, sizeof e);
      memcpy(&e, d, 7);                              // (the audio class's is 9 bytes long)
      const uint8_t type = e.bmAttributes.xfer;
      if (type != TUSB_XFER_BULK && type != TUSB_XFER_INTERRUPT) continue;
      if (!m) {
        m = find(address);
        if (!m) m = find(0);
        if (!m) return false;
      }
      const bool in = tu_edpt_dir(e.bEndpointAddress) == TUSB_DIR_IN;
      if (in ? m->epIn : m->epOut) continue;         // the first of each
      e.bInterval = 1;                               // asked every millisecond
      if (!tuh_edpt_open(address, &e)) continue;
      m->address = address;
      const uint32_t most = tu_edpt_packet_size(&e);
      if (in) m->epIn = e.bEndpointAddress;
      else { m->epOut = e.bEndpointAddress; m->outMax = (uint8_t)(most >= 64u ? 64u : most >= 4u ? most & ~3u : 4u); }
    }
  }
  return m != NULL;
}
static bool midiSetConfig(uint8_t address, uint8_t itf) {
  MidiDevice* const m = find(address);
  if (m && !m->ready) {
    m->ready = 1;
    m->tail = headNow;                               // nothing from before
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(address, &vid, &pid);
    usbHostDevice(true, address, vid, pid, m->epIn != 0, m->epOut != 0);
    usbHostKick();
  }
  usbh_driver_set_config_complete(address, itf);
  return true;
}
static bool midiXfer(uint8_t address, uint8_t ep, xfer_result_t result, uint32_t bytes) {
  MidiDevice* const m = find(address);
  if (!m) return true;
  if (ep == m->epIn) {
    m->reading = 0;
    m->got = result == XFER_RESULT_SUCCESS ? (uint8_t)(bytes & ~3u) : 0;
    m->waiting = m->got != 0;
  } else if (ep == m->epOut) m->writing = 0;
  usbHostKick();
  return true;
}
static void midiClose(uint8_t address) {
  MidiDevice* const m = find(address);
  if (!m) return;
  memset(m, 0, sizeof *m);
  usbHostDevice(false, address, 0, 0, false, false);
}
static const usbh_class_driver_t MIDI = { .name = "MIDI", .init = midiInit, .deinit = midiDeinit, .open = midiOpen,
  .set_config = midiSetConfig, .xfer_cb = midiXfer, .close = midiClose };
usbh_class_driver_t const* usbh_app_driver_get_cb(uint8_t* count) { *count = 1; return &MIDI; }
void tuh_mount_cb(uint8_t address) { (void)address; }
void tuh_umount_cb(uint8_t address) { (void)address; }

// ---- running ----
static void hostIrq(void) {
  // The start of a frame (1ms): only asked for while something waits for time to pass. hcd_rp2040.c doesn't know it.
  hw_clear_bits(&usb_hw->inte, USB_INTE_HOST_SOF_BITS);
  if (usb_hw->ints) hcd_rp2040_irq();
  usbHostKick();
}

extern uint32_t __usbhost_start__[], __usbhost_end__[];
static void begin(void) {
  irq_set_enabled(USBCTRL_IRQ, false);
  const uint32_t n = faults;
  spin_lock_t* const lock = queueLock;
  for (uint32_t* p = __usbhost_start__; p < __usbhost_end__; p++) *p = 0;
  faults = n;
  queueLock = lock;
  // What the initialisers would have done
  const osal_queue_def_t q = { .ff = TU_FIFO_INIT(_usbh_qdef_buf, CFG_TUH_TASK_QUEUE_SZ, hcd_event_t, false) };
  memcpy(&_usbh_qdef, &q, sizeof q);
  _usbh_controller = TUSB_INDEX_INVALID_8;
  ((void (**)(void))scb_hw->vtor)[16 + USBCTRL_IRQ] = hostIrq;
  tuh_init(0);                                       // (resets the controller, and enables its interrupt: this core's)
}
void usbHostStart(void) {
  faults = 0;
  queueLock = NULL;
  begin();
}

uint32_t usbHostPump(const uint32_t* queue, uint32_t size, uint32_t tail, uint32_t head) {
  const uint32_t now = timer_hw->timerawl;
  headNow = head;
  if (faulted) { if (++faults < 1000u) { usbHostDelay(20); begin(); } return head; }
  tuh_task_ext(0, false);
  // A device that stopped answering while it was being set up would keep all others out
  if (!_dev0.enumerating) enumSince = now;
  else if (now - enumSince > ENUM_US) { fault("a device doesn't answer"); return tail; }

  bool again = _dev0.enumerating;
  uint32_t last = head;
  for (int i = 0; i < DEVICES; i++) {
    MidiDevice* const m = &dev[i];
    if (!m->ready) continue;
    if (m->waiting && usbHostRoom() >= m->got / 4u * 3u) { m->waiting = 0; usbHostReceived(m->in, m->got); }
    if (m->epIn && !m->reading && !m->waiting && usbh_edpt_claim(m->address, m->epIn)) {
      m->reading = usbh_edpt_xfer(m->address, m->epIn, m->in, sizeof m->in);
      if (!m->reading) usbh_edpt_release(m->address, m->epIn);
    }
    if (!m->epOut) continue;
    if (m->writing && now - m->since > STUCK_US) m->tail = head;      // it takes nothing: the others don't wait for it
    if (!m->writing && m->tail != head && usbh_edpt_claim(m->address, m->epOut)) {
      uint32_t n = 0, t = m->tail;
      for (; t != head && n < m->outMax; t++, n += 4) memcpy(out + n, &queue[t & (size - 1u)], 4);
      if (usbh_edpt_xfer(m->address, m->epOut, out, (uint16_t)n)) { m->writing = 1; m->since = now; m->tail = t; }
      else usbh_edpt_release(m->address, m->epOut);
    }
    if (m->tail != head && head - m->tail > head - last) last = m->tail;
    again |= m->waiting || m->tail != head || (m->epIn && !m->reading);
  }
  (void)usb_hw->sof_rd;                              // (the last one is not it)
  if (again) hw_set_bits(&usb_hw->inte, USB_INTE_HOST_SOF_BITS);      // in a millisecond
  return last;
}

// Is something there that takes MIDI?
bool usbHostListens(void) {
  for (int i = 0; i < DEVICES; i++) if (dev[i].ready && dev[i].epOut) return true;
  return false;
}

#include <stdio.h>
void usbHostShow(void) {
  int n = 0;
  for (int i = 0; i < DEVICES; i++) {
    if (!dev[i].ready) continue;
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(dev[i].address, &vid, &pid);
    printf(" device%d=%04x:%04x%s%s", ++n, vid, pid, dev[i].epIn ? ",in" : "", dev[i].epOut ? ",out" : "");
  }
  printf(" devices=%d hostfaults=%lu", n, (unsigned long)faults);
}
