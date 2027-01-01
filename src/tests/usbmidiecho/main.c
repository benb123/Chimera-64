// SPDX-License-Identifier: GPL-3.0-or-later
// A USB MIDI device that sends back every packet it gets: the far end for tests/C64/midi and tools/miditest.py when the
// board is the USB host (!midi port host). The LED: on while connected.
// Beside it a serial port, only so that opening it at 1200 baud goes to the bootloader (from a computer).
#include "pico/stdlib.h"
#include "pico/bootrom.h"
#include "tusb.h"

static const tusb_desc_device_t DEVICE = {
  .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
  .bDeviceClass = TUSB_CLASS_MISC, .bDeviceSubClass = MISC_SUBCLASS_COMMON, .bDeviceProtocol = MISC_PROTOCOL_IAD,
  .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE, .idVendor = 0x2E8A, .idProduct = 0x000A, .bcdDevice = 0x0140,
  .iManufacturer = 1, .iProduct = 2, .iSerialNumber = 0, .bNumConfigurations = 1 };
static const uint8_t CONFIG[] = {
  TUD_CONFIG_DESCRIPTOR(1, 4, 0, TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_MIDI_DESC_LEN, 0, 100),
  TUD_CDC_DESCRIPTOR(0, 0, 0x81, 8, 0x02, 0x82, 64),
  TUD_MIDI_DESCRIPTOR(2, 0, 0x03, 0x83, 64) };
const uint8_t* tud_descriptor_device_cb(void) { return (const uint8_t*)&DEVICE; }
const uint8_t* tud_descriptor_configuration_cb(uint8_t index) { (void)index; return CONFIG; }
const uint16_t* tud_descriptor_string_cb(uint8_t index, uint16_t language) {
  (void)language;
  static uint16_t out[24];
  static const char* const S[] = { 0, "GeekyOneProductions", "MIDI echo" };
  if (!index) { out[0] = TUSB_DESC_STRING << 8 | 4; out[1] = 0x0409; return out; }
  if (index > 2) return 0;
  uint n = 0;
  for (; S[index][n] && n < 23; n++) out[n + 1] = (uint8_t)S[index][n];
  out[0] = (uint16_t)(TUSB_DESC_STRING << 8 | (2 * n + 2));
  return out;
}
void tud_cdc_line_coding_cb(uint8_t itf, const cdc_line_coding_t* c) { (void)itf; if (c->bit_rate == 1200) reset_usb_boot(0, 0); }

int main(void) {
#ifdef PICO_DEFAULT_LED_PIN
  gpio_init(PICO_DEFAULT_LED_PIN);
  gpio_set_dir(PICO_DEFAULT_LED_PIN, true);
#endif
  tusb_init();
  uint8_t p[4];
  bool have = false;
  while (true) {
    tud_task();
#ifdef PICO_DEFAULT_LED_PIN
    gpio_put(PICO_DEFAULT_LED_PIN, tud_mounted());
#endif
    while (tud_cdc_available()) tud_cdc_read_char();
    if (!have) have = tud_midi_packet_read(p);
    if (have && tud_midi_packet_write(p)) have = false;          // (no room: kept, and the host has to wait)
  }
}
