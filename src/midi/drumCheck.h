// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DRUM_CHECK_H_
#define DRUM_CHECK_H_
// The drum check (SID_ANALYSER.md): a tom fill and a crash on the MIDI port once after each start of the board, to hear that all is
// connected. With the SID drums only: with another interface the port is the C64 program's.
//
// It waits for the computer (USB), then a little for its music program to see the port, and never plays over music: if there is
// no quiet moment soon, not at all. Plain code, also for the host test. From core 1's lowest interrupt: in flash.
#include <stdint.h>

#define CHECK_SETTLE_US  2000000u          // connected for this long
#define CHECK_GIVE_UP_US 20000000u         // after the start
struct DrumCheck { uint32_t start, at; uint8_t phase, there; };      // phase: 0 done, or off; 1 to start; 2 waiting; 3 on: the events

// The fill: two hits on each of four toms, from high to low, a kick under the first of each two; then a kick and a crash.
struct DrumCheckEvent { uint16_t ms; uint8_t note, velocity; };      // MS: after the first. velocity 0: off
#define CHECK_BEAT(at, tom, v) { (at), 36, 105 }, { (at), (tom), (v) }, { (at) + 100, 36, 0 }, { (at) + 100, (tom), 0 }, \
                               { (at) + 170, (tom), (v) - 12 }, { (at) + 270, (tom), 0 }
static constexpr DrumCheckEvent DRUM_CHECK[] = {
  CHECK_BEAT(0, 50, 95), CHECK_BEAT(340, 47, 102), CHECK_BEAT(680, 45, 109), CHECK_BEAT(1020, 41, 116),
  { 1360, 36, 120 }, { 1360, 49, 120 }, { 1460, 36, 0 }, { 2160, 49, 0 } };
#define CHECK_EVENTS (sizeof DRUM_CHECK / sizeof *DRUM_CHECK)

// VOLUME: settings.h's drumCheckVolume, 0 = 100% to 3 = 25%. A drum kit's loudness goes by about the square of the velocity.
static inline uint32_t drumCheckVelocity(uint32_t velocity, uint8_t volume) {
  const uint32_t percent = 0x32475764u >> (volume > 3 ? 0 : volume * 8) & 255u;         // 100, 87, 71, 50
  return (velocity * percent + 50u) / 100u;
}

// CONNECTED: somebody is there (the serial port can't tell: always). QUIET: no music. SEND(note, velocity).
// Returns when to come again at the latest (us): for even hits.
template <typename Send> static uint32_t drumCheckStep(DrumCheck* c, bool connected, bool quiet, uint32_t now, Send send) {
  const uint32_t LATER = 10000u;
  if (!c->phase) return LATER;
  if (c->phase == 1u) { c->start = now; c->there = 0; c->phase = 2; }
  if (c->phase == 2u) {
    if (now - c->start > CHECK_GIVE_UP_US) { c->phase = 0; return LATER; }
    if (connected && !c->there) c->at = now;
    c->there = connected;
    if (!connected || !quiet || now - c->at < CHECK_SETTLE_US) return LATER;
    c->at = now;
    c->phase = 3;
  }
  while (c->phase >= 3u) {
    const DrumCheckEvent& e = DRUM_CHECK[c->phase - 3u];
    const uint32_t since = now - c->at, due = e.ms * 1000u;
    if (since < due) return due - since < LATER ? due - since : LATER;
    send(e.note, e.velocity);
    c->phase = (uint8_t)(c->phase - 2u < CHECK_EVENTS ? c->phase + 1u : 0u);
  }
  return LATER;
}
#endif
