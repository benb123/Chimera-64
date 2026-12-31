// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the SID drums (midi/sidDrums.h), through its queue, with a simulated clock.
//   tools/run_host_tests.sh, or: c++ -std=c++17 -O2 -o test_siddrums src/tests/test_siddrums.cpp && ./test_siddrums
//   ./test_siddrums trace FILE TUNE   FILE: a line a write, "us register value": prints "us note" for each hit (tools/siddrumtest.py)
//   ./test_siddrums learn FILE        the same writes with no map: "gate-us voice note us" for each hit learned
//   ./test_siddrums mute FILE [TUNE]  the same writes, learned or with TUNE's map: what the mute does, by sound
//   (what it keeps of a learned tune, sidMemory.h: memoryTests())
//   ./test_siddrums find RAM          a 64KB image: which of the board's tunes is in it

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>

static uint32_t simNow = 0xFFF00000u;      // (soon wraps)
struct Sent { uint32_t at; uint8_t st, note, vel; };
static std::vector<Sent> sent;
#define SID_SEND(st, n, v) sent.push_back({ simNow, (uint8_t)(st), (uint8_t)(n), (uint8_t)(v) })
#define SID_NOW() simNow
#define SID_BARRIER() __asm volatile ("" ::: "memory")
struct SidMute;
extern SidMute& mute;
#define SID_MUTE_STATE() (&mute)
#include "../midi/sidDrums.h"
#include "../midi/sidMaps.h"
#define SID_LOCK() 0u
#define SID_UNLOCK(x) (void)(x)
static uint8_t slots[64][0x2000] __attribute__((aligned(8)));                  // the flash for what was learned
#define SID_SLOT(i) ((const SidKept*)slots[i])
#include "../midi/sidMemory.h"
#include "../midi/drumCheck.h"
#include "../midi/lastTune.h"

static struct { SidDrums d; SidLearn l; } both;
static SidDrums& s = both.d;
static SidLearn& learn = both.l;
static SidMute muteState;
SidMute& mute = muteState;
static uint8_t mem[65536];
static uint32_t queue[SID_QUEUE], head;
static uint32_t due;
static bool held;                          // the tune is given: no search
static int failed = 0, checks = 0;

static uint32_t crc32(const uint8_t* p, uint32_t len) {                // romConfig.cpp's romCrc32()
  uint32_t crc = 0xFFFFFFFFu;
  while (len--) {
    crc ^= *p++;
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}
static std::vector<uint8_t> flash;         // the maps as they are in the board's flash: tools/sidmapc.py's bytes
static void readMaps() {
  const std::string here = __FILE__;
  const size_t slash = here.rfind('/');
  const std::string cmd = "python3 '" + (slash == std::string::npos ? "." : here.substr(0, slash)) + "/../../tools/sidmapc.py' --image -";
  FILE* const f = popen(cmd.c_str(), "r");
  for (int c; f && (c = fgetc(f)) != EOF;) flash.push_back((uint8_t)c);
  if (!f || pclose(f) || flash.size() < sizeof(SidMapsHeader)) { printf("no maps from %s\n", cmd.c_str()); exit(1); }
}

static void start(uint32_t at) {
  memset(&both, 0, sizeof both);
  if (const char* const why = sidMapsLoad(&s, flash.data(), crc32)) { printf("the maps: %s\n", why); exit(1); }
  s.tune = SID_NO_TUNE;
  memset(&mute, 0, sizeof mute);
  sidMuteStart(&mute, s.r);
  sent.clear();
  held = false;
  head = 0;
  simNow = at;
  due = at;
}
static void runTo(uint32_t t) {            // the interrupt, as the timer would call it
  while ((int32_t)(t - due) >= 0) { simNow = due; due += sidPoll(&s, queue, &head, mem); }
  simNow = t;
}
static uint32_t onSid;                     // what the SID got for the last write (sidMute.h, as emulator.cpp and midi.cpp call it)
static void write(uint32_t t, uint32_t g, uint32_t v) {
  runTo(t);
  onSid = mute.arm[g] ? sidMuteAsk(mute.ask, g, v) : v;
  sidMuteWrote(&mute, g, v);
  queue[head % SID_QUEUE] = t << 13 | g << 8 | v;
  head++;
  if (held) { s.busy = 1; s.hitAt = t; }
}
static void check(bool ok, const char* what) {
  checks++;
  if (!ok) { failed++; printf("FAIL %s\n", what); }
}
static int ons(uint8_t note) { return (int)std::count_if(sent.begin(), sent.end(), [&](const Sent& x) { return x.st == 0x99 && (!note || x.note == note); }); }
static bool balanced() {                   // every note on has its off, before it comes again
  int on[128] = {};
  for (const Sent& x : sent) {
    if (x.st == 0x99) { if (on[x.note]++) return false; }
    else if (x.st == 0x89) { if (--on[x.note] < 0) return false; }
    else return false;
  }
  for (int n : on) if (n) return false;
  return true;
}
static uint32_t voice(uint32_t t, uint32_t v, uint8_t ctl, uint8_t ad, uint8_t sr, uint8_t fhi, bool late = false) {
  const uint32_t b = v * 7u;
  write(t, b + 4, ctl & 0xFE);
  if (!late) { write(t + 5, b + 5, ad); write(t + 9, b + 6, sr); }
  write(t + 13, b + 1, fhi);
  write(t + 17, b + 4, ctl | 1);
  if (late) { write(t + 30, b + 5, ad); write(t + 40, b + 6, sr); }   // (Commando sets the envelope after the gate)
  return t + 17;
}
static void withBeat() { s.beat = 0; s.beatAt = simNow; sidMuteClear(&mute); sidBeat(&s, true); }
static uint8_t tuneNamed(const char* n) {
  for (uint32_t i = 0; i < s.nTunes; i++) if (!strcmp(s.tunes[i].name, n)) return (uint8_t)i;
  printf("no tune %s\n", n);
  exit(1);
}

// This tune, without looking for it.
static void hold(const char* n) { s.tune = tuneNamed(n); s.busy = 1; s.lastWrite = s.hitAt = s.scanDone = simNow; held = true; }

// The maps in flash: anything wrong with them is seen, and leaves no tunes.
static void mapTests() {
  auto is = [](const std::vector<uint8_t>& f, const char* why) {
    memset(&s, 0xA5, sizeof s);
    const char* const got = sidMapsLoad(&s, f.data(), crc32);
    return got && !strcmp(got, why) && !s.nTunes && !s.nHashes;
  };
  auto sealed = [](std::vector<uint8_t> f) {                           // its CRC made right again
    const uint32_t c = crc32(f.data() + sizeof(SidMapsHeader), (uint32_t)(f.size() - sizeof(SidMapsHeader)));
    memcpy(&f[offsetof(SidMapsHeader, crc32)], &c, 4);
    return f;
  };
  auto with = [](size_t at, uint8_t v) { std::vector<uint8_t> f = flash; f[at] = v; return f; };
  const size_t H = sizeof(SidMapsHeader), T = sizeof(SidTuneMap);
  check(!sidMapsLoad(&s, flash.data(), crc32) && s.nTunes >= 6 && std::is_sorted(s.hash, s.hash + s.nHashes), "the maps load");
  uint32_t n = 0;
  for (uint32_t i = 0; i < s.nTunes; i++) n += s.tunes[i].hashes;
  check(n == s.nHashes, "every hash is a tune's");
  check(is(std::vector<uint8_t>(16384, 0xFF), "not in flash"), "erased flash");
  check(is(with(offsetof(SidMapsHeader, version), SIDMAPS_VERSION + 1), "made for another firmware version"), "another version");
  check(is(with(offsetof(SidMapsHeader, tuneSize), 0), "made for another firmware version"), "another size of a tune");
  check(is(with(offsetof(SidMapsHeader, nTunes), SID_TUNES_MAX + 1), "more tunes than this firmware has room for"), "too many tunes");
  check(is(with(offsetof(SidMapsHeader, nHashes) + 1, 0xFF), "more tunes than this firmware has room for"), "too many hashes");
  check(is(with(offsetof(SidMapsHeader, nTunes), 1), "damaged") && is(with(offsetof(SidMapsHeader, length), 1), "damaged"), "another length");
  bool all = true;
  for (size_t i = H; i < flash.size(); i += 97) all = all && is(with(i, flash[i] ^ 0x10), "damaged");
  check(all && is(with(flash.size() - 1, 0xFF), "damaged"), "a bit wrong anywhere");
  std::vector<uint8_t> cut = flash;
  std::fill(cut.begin() + 4096, cut.end(), 0xFF);
  check(is(cut, "damaged"), "only its first sector written");
  check(is(sealed(with(H + offsetof(SidTuneMap, nDrums), 9)), "damaged") && is(sealed(with(flash.size() - 1, SID_TUNES_MAX)), "damaged") &&
        is(sealed(with(H + T + offsetof(SidTuneMap, drums) + offsetof(SidDrumMap, nValues), 5)), "damaged"), "a count that is not possible, its CRC right");
  // With no maps: no drums, no crash, and learning goes on (below)
  start(5000);
  s.nTunes = s.nHashes = 0;
  for (uint32_t t = 10000; t < 9000000; t += 20000) write(t, 0, t >> 8 & 255);
  runTo(12000000);
  check(s.scans >= 2 && s.tune == SID_NO_TUNE && ons(0) == 0, "no maps: it looks, and finds none");
}

static void tests() {
  for (uint32_t base : { 1000u, 0xFFFF8000u, 0x7FFFF000u }) {          // the clock's wraps
    start(base);
    hold("Commando");
    const uint32_t g = voice(base + 100, 0, 0x80, 0x0A, 0x09, 20, true);
    runTo(base + 8000);
    check(ons(38) == 1 && sent[0].at - g <= 4900 && sent[0].vel == 100, "a snare, its envelope after the gate, within 4.9ms");
    runTo(base + 60000);
    check(balanced() && sent.back().at - sent[0].at < 51000, "its note off after 50ms");
    voice(base + 70000, 1, 0x42, 0x0F, 0xC4, 65); voice(base + 100000, 2, 0x42, 0x0F, 0xC4, 66);
    runTo(base + 200000);
    check(ons(42) == 1, "the hi-hat only at its start pitches");
    voice(base + 210000, 1, 0x80, 0x0A, 0x08, 20);
    runTo(base + 220000);
    check(ons(0) == 2, "another envelope: nothing");
    voice(base + 230000, 0, 0x40, 0x09, 0x0A, 1); voice(base + 230100, 1, 0x80, 0x0A, 0x09, 1);
    voice(base + 255000, 2, 0x40, 0x09, 0x0A, 1);                      // the kick again, 25ms later
    runTo(base + 400000);
    check(ons(36) == 2 && ons(38) == 2 && balanced(), "two at once, and one again while it is on");
  }
  start(5000);                                                         // the same drum on two and three voices
  hold("Commando");
  voice(10000, 0, 0x80, 0x0A, 0x09, 20); voice(11500, 2, 0x80, 0x0A, 0x09, 20);
  voice(100000, 0, 0x80, 0x0A, 0x09, 20); voice(100100, 1, 0x80, 0x0A, 0x09, 20); voice(100200, 2, 0x80, 0x0A, 0x09, 20);
  voice(200000, 0, 0x80, 0x0A, 0x09, 20); voice(200100, 1, 0x40, 0x09, 0x0A, 1);
  voice(300000, 0, 0x80, 0x0A, 0x09, 20); voice(317000, 1, 0x80, 0x0A, 0x09, 20);
  runTo(500000);
  std::vector<int> vel;
  for (const Sent& x : sent) if (x.st == 0x99 && x.note == 38) vel.push_back(x.vel);
  check(vel == std::vector<int>({ 119, 127, 100, 100, 100 }) && ons(36) == 1 && balanced(), "one harder hit; not for two drums, nor 17ms apart");
  start(5000);
  hold("Monty on the Run");
  for (int i = 0; i < 4; i++) voice(10000 + i * 100000, 0, 0x40, 0x06, 0x0A, (uint8_t[]){ 19, 16, 13, 99 }[i]);
  runTo(500000);
  check(ons(50) == 1 && ons(47) == 1 && ons(45) == 2, "toms by their start pitch");

  // Arkanoid's volume register: a step and its time; not the music's volume, nor a fade
  start(5000);
  hold("Arkanoid");
  auto burst = [](uint32_t t, uint32_t step, uint32_t gap, int n) { for (int i = 0; i < n; i++) write(i ? t + gap + (i - 1) * 140 : t, 24, (i * step + 3) & 15); };
  burst(10000, 8, 140, 100); burst(100000, 13, 46, 100); burst(200000, 13, 94, 100); burst(300000, 13, 40, 19); burst(400000, 7, 140, 100);
  for (int i = 0; i < 100; i++) write(500000 + i * 20000, 24, 15 - i / 7);
  runTo(3000000);
  check(ons(42) == 1 && ons(77) == 1 && ons(36) == 1 && ons(0) == 3 && balanced(), "volume register drums");

  // Sampled drums by 12 of their values: with no gap between them, at any speed, starting a value late; not with one value wrong
  start(5000);
  hold("Turbo Outrun");
  uint32_t at = 10000;
  auto sample = [&](uint64_t w, uint32_t period, int skip) {
    for (int i = skip; i < 12; i++) { write(at, 24, 0x10 | (uint32_t)(w >> (44 - 4 * i) & 15)); at += period; }
    for (int i = 0; i < 100; i++) { write(at, 24, 0x10 | (uint32_t)(7 + (i / 5 & 1))); at += period; }
  };
  const uint64_t KICK = 0x887778888B84, SNARE = 0x88BBBAB9BBB9, TOM = 0x89A974444578;
  write(at - 200, 24, 0x18);
  sample(KICK, 133, 0); sample(SNARE, 133, 0); sample(KICK, 119, 0); sample(TOM, 260, 0);
  runTo(at + 100000);
  check(ons(36) == 2 && ons(38) == 1 && ons(45) == 1 && ons(0) == 4 && balanced(), "sampled drums with no gap between them, at three speeds");
  at = simNow + 1000;
  const uint32_t from = at;
  sample(KICK, 133, 0);
  runTo(at + 100000);
  uint32_t hit = 0;
  for (const Sent& e : sent) if (e.st == 0x99) hit = e.at;
  check(hit - (from + 11 * 133) <= 600, "within 0.6ms of the window's last value");
  at = simNow + 1000;
  sample(SNARE ^ 0x010000, 133, 0); sample(0xA00000000000 | (SNARE & 0x0FFFFFFFFFFF), 133, 0); sample(TOM, 133, 2);
  runTo(at + 100000);
  check(ons(0) == 5 && balanced(), "another sample: nothing");
  start(5000);
  hold("Commando");
  at = 10000;
  sample(KICK, 133, 0);
  runTo(at + 100000);
  check(ons(0) == 0, "only in its own tune");

  // More writes than the queue holds while the interrupt is away: notes released, then it goes on
  start(5000);
  hold("Commando");
  voice(10000, 0, 0x80, 0x0A, 0x09, 20);
  runTo(13000);
  due = 30000;
  for (uint32_t i = 0; i < 300; i++) write(14000 + i * 10, 0, i & 255);
  runTo(31000);
  check(s.lost >= 256 && balanced() && ons(0) == 1, "an overflow: counted, and its note released");
  voice(200000, 0, 0x80, 0x0A, 0x09, 20);
  runTo(300000);
  check(ons(38) == 2 && balanced(), "and the next drum is played");
  head = 0;                                                            // !sid clear: the count starts again
  voice(400000, 0, 0x80, 0x0A, 0x09, 20);
  runTo(400000);
  voice(500000, 0, 0x80, 0x0A, 0x09, 20);
  runTo(600000);
  check(ons(38) >= 3 && balanced(), "the capture started again");

  // Finding a tune: its hashes' data at an odd place, then gone, then two of them
  start(5000);
  static uint8_t data[2][4096];
  uint32_t x = 1;
  for (auto& d : data) for (uint8_t& c : d) { x = x * 1664525u + 1013904223u; c = (uint8_t)(x >> 24); }
  s.nTunes = 2;
  std::vector<std::pair<uint32_t, uint8_t>> ix;
  for (uint8_t i = 0; i < 2; i++) {
    uint32_t n = 0;
    for (uint32_t a = 0; a + 32 <= sizeof data[i]; a++) {              // (each window by itself: not the rolling sum)
      uint32_t h = 0;
      for (uint32_t k = 0; k < 32; k++) h = h * SID_PRIME + data[i][a + k] + 1u;
      if (!((h * 0x9E3779B1u) >> 16 & 31u)) { ix.push_back({ h, i }); n++; }
    }
    s.tunes[i].hashes = (uint16_t)n;
  }
  std::sort(ix.begin(), ix.end());
  s.nHashes = (uint32_t)ix.size();
  for (size_t i = 0; i < ix.size(); i++) { s.hash[i] = ix[i].first; s.hashTune[i] = ix[i].second; }
  memset(mem, 0, sizeof mem);
  auto music = [](uint32_t from, uint32_t to) { for (uint32_t t = from; t < to; t += 20000) write(t, 0, t >> 8 & 255); };
  memcpy(mem + 0x7123, data[1], sizeof data[1]);
  music(10000, 600000);
  check(s.tune == 1, "a tune found in memory");
  memset(mem, 0, sizeof mem);
  music(600000, 9000000);
  check(s.tune == SID_NO_TUNE, "not there any more: found out when no drums come");
  memcpy(mem + 0x1001, data[0], sizeof data[0]);
  music(9000000, 12000000);
  check(s.tune == 0, "another one loaded while the music plays");
  runTo(14000000);
  const uint32_t scans = s.scans;
  runTo(40000000);
  check(!s.busy && s.scans == scans, "silence: no searching");
  memcpy(mem + 0x9000, data[1], sizeof data[1]);
  music(40000000, 49000000);
  check(s.tune == 0 || s.tune == SID_NO_TUNE, "two at once: not the wrong one");

  // A tune with no map, learned. A note: its updates a PAL frame (19950us) apart, as (control, pitch)
  memset(mem, 0, sizeof mem);
  struct Up { uint8_t ctl; uint16_t f; };
  auto note = [](uint32_t t, uint32_t v, uint8_t ad, uint8_t sr, std::vector<Up> u) {
    const uint32_t b = v * 7u;
    write(t, b + 4, 0); write(t + 4, b + 5, ad); write(t + 8, b + 6, sr);
    for (size_t i = 0; i < u.size(); i++) {
      const uint32_t at = t + 12 + (uint32_t)i * 19950u;
      write(at, b, u[i].f & 255); write(at + 4, b + 1, u[i].f >> 8); write(at + 8, b + 4, u[i].ctl);
    }
  };
  const std::vector<Up> kick = { { 0x11, 0x130 }, { 0x81, 0x3D00 }, { 0x41, 0x900 }, { 0x41, 0x800 }, { 0x40, 0x600 } };
  const std::vector<Up> snare = { { 0x11, 0x130 }, { 0x81, 0x3100 }, { 0x41, 0xB00 }, { 0x41, 0xE00 }, { 0x80, 0x2D00 } };
  auto learning = [&](bool on) { start(5000); learn.on = on; };
  const uint32_t beat = 480000;
  learning(false);
  for (uint32_t i = 0; i < 12; i++) note(10000 + i * beat, 2, 0x08, 0xD8, kick);
  runTo(12 * beat + 100000);
  check(ons(0) == 0, "learning off: nothing for an unknown tune");
  learning(true);
  for (uint32_t i = 0; i < 12; i++) note(10000 + i * beat, 2, 0x08, 0xD8, i % 4 == 3 ? snare : kick);
  runTo(12 * beat + 100000);
  check(ons(36) == 8 && ons(38) == 2 && ons(0) == 10 && balanced(), "a kick and a snare of one instrument, each from its second time");
  bool prompt = false;                                                 // the kick after the first: a frame on, as its noise starts
  for (const Sent& x : sent) if (x.st == 0x99) { prompt = x.at - (10000 + beat + 19970) < 3100; break; }
  check(prompt, "sent within 3.1ms of the noise");
  learning(true);                                                      // Last Ninja 2's: noise cut off after one update
  for (uint32_t i = 0; i < 12; i++) note(10000 + i * beat, 1, 0x0A, 0x00, { { 0x81, 0x8100 }, { 0x01, 0x500 }, { 0x01, 0x500 }, { 0x00, 0x500 } });
  runTo(12 * beat + 100000);
  check(ons(42) >= 10 && ons(0) == ons(42), "one tick of noise, whatever its envelope: a hi-hat");
  learning(true);                                                      // Bionic Commando's: noise that is left on
  for (uint32_t i = 0; i < 12; i++) note(10000 + i * beat, 1, 0x0A, 0x00, { { 0x81, 0x3500 } });
  runTo(12 * beat + 100000);
  check(ons(38) >= 10 && ons(0) == ons(38), "...not if it goes on");
  learning(true);                                                      // Last Ninja 2's roll: each pitch only twice
  for (uint32_t i = 0; i < 12; i++) {
    const uint16_t f = (uint16_t)(0x3000 - i / 2 * 0x500);
    note(10000 + i * 120000, 1, 0x0A, 0x00, { { 0x11, f }, { 0x81, (uint16_t)(f - 0x200) }, { 0x11, (uint16_t)(f - 0x400) }, { 0x11, (uint16_t)(f - 0x600) } });
  }
  runTo(12 * 120000 + 100000);
  check(ons(45) >= 1 && ons(41) >= 3 && ons(36) == 0 && ons(50) + ons(47) + ons(45) + ons(41) == ons(0) && ons(0) >= 7, "a tom roll, from its third pitch");
  learning(true);                                                      // Sanxion's: a steady tone and noise in turn
  for (uint32_t i = 0; i < 12; i++) note(10000 + i * beat, 1, 0x0B, 0x03, { { 0x11, 0xD00 }, { 0x11, 0xD00 }, { 0x81, 0x1900 }, { 0x10, 0xD00 }, { 0x80, 0x1900 } });
  runTo(12 * beat + 100000);
  check(ons(38) == 11 && ons(0) == 11 && balanced(), "noise and tone in turn: a snare from its second time");
  learning(true);                                                      // Armalyte's: its tone falls, from several pitches
  for (uint32_t i = 0; i < 12; i++) {
    const uint16_t f = (uint16_t)(0x1100 - (i % 4) * 0x200);
    note(10000 + i * beat, 0, 0x0F, 0x07, { { 0x11, f }, { 0x81, 0x1100 }, { 0x10, (uint16_t)(f - 0x100) }, { 0x80, 0x3D00 }, { 0x10, (uint16_t)(f - 0x200) } });
  }
  runTo(12 * beat + 100000);
  check(ons(38) == 11 && ons(0) == 11 && balanced(), "...also at several pitches, falling: not toms");
  learning(true);
  for (uint32_t i = 0; i < 24; i++) {                                  // a melody: the noise an octave over each note
    const uint16_t f = (uint16_t)(0x0E00 + (i * 7 % 11) * 0x180);
    note(10000 + i * 200000, 0, 0x05, 0xA9, { { 0x41, f }, { 0x81, (uint16_t)(f * 2) }, { 0x41, f }, { 0x40, f } });
  }
  runTo(24 * 200000 + 200000);
  check(ons(0) <= 1, "a melody with noise that goes with its notes: not drums");
  learning(true);
  for (uint32_t i = 0; i < 24; i++) {                                  // a hi-hat on a bass: the noise stays, the notes change
    const uint16_t f = (uint16_t)(0x0300 + (i * 5 % 7) * 0x60);
    note(10000 + i * 200000, 1, 0x0F, 0x00, { { 0x41, f }, { 0x81, (uint16_t)(0xF000 | (f & 255)) }, { 0x41, f }, { 0x41, f } });
  }
  runTo(24 * 200000 + 200000);
  check(ons(42) >= 20 && ons(0) == ons(42), "a hi-hat on a bass voice");
  runTo(24 * 200000 + 3000000);
  uint32_t live = 0;
  for (const SidSound& x : learn.sounds) live += x.live;
  check(!s.busy && live == 0, "silence: forgotten");
  start(5000);
  hold("Commando");
  learn.on = 1; s.scans = 1;
  for (uint32_t i = 0; i < 6; i++) note(10000 + i * beat, 2, 0x08, 0xD8, kick);
  runTo(6 * beat);
  check(ons(0) == 0, "a tune with a map: only its map");
}

// The mute: what the SID gets
static uint32_t note(uint32_t t, uint32_t v, uint8_t ad, uint8_t sr, std::vector<uint8_t> ctl, uint32_t step, std::vector<uint32_t>* got = nullptr) {
  const uint32_t b = v * 7u;
  write(t, b + 4, 0);
  write(t + 5, b + 5, ad); write(t + 9, b + 6, sr); write(t + 13, b + 1, 20);
  for (size_t i = 0; i < ctl.size(); i++) { write(t + 17 + (uint32_t)i * step, b + 4, ctl[i]); if (got) got->push_back(onSid); }
  return t + 17;
}
static void muteTests() {
  typedef std::vector<uint32_t> W;
  start(1000);
  W a, b, c, d;
  sidMuteSet(&mute, 0x80, 0x0A, 0x09, SID_MUTE_ALL);
  note(2000, 0, 0x0A, 0x09, { 0x81, 0x41, 0x40, 0x80 }, 20000, &a);
  note(102000, 0, 0x0A, 0x08, { 0x81, 0x41, 0x40 }, 20000, &b);
  note(202000, 1, 0x0A, 0x09, { 0x41, 0x81, 0x40 }, 20000, &c);
  note(302000, 2, 0x0A, 0x09, { 0x09, 0x81, 0x11, 0x10 }, 1000, &d);
  check(a == W({ 0, 0, 0, 0 }) && mute.muted == 2, "a drum in the list is silent until the next gate");
  check(b == W({ 0x81, 0x41, 0x40 }) && c == W({ 0x41, 0x81, 0x40 }), "another envelope, another waveform: as written");
  check(d == W({ 9, 0, 0, 0 }), "a hard restart's test bit first: known by the first waveform");
  a.clear(); b.clear();
  sidMuteSet(&mute, 0x40, 0x0A, 0x00, SID_MUTE_NOISE);
  note(402000, 0, 0x0A, 0x00, { 0x41, 0x81, 0x41, 0x80, 0x40 }, 20000, &a);
  check(a == W({ 0x41, 0x01, 0x41, 0x00, 0x40 }) && mute.quieter == 1, "a drum inside a note: only its noise goes, the gate stays");
  sidMuteSet(&mute, 0x40, 0x0A, 0x00, SID_MUTE_NONE);
  note(602000, 0, 0x0A, 0x00, { 0x41, 0x81 }, 20000, &b);
  check(b == W({ 0x41, 0x81 }), "off the list");
  for (uint32_t i = 0; i < 40; i++) sidMuteSet(&mute, 0x10, i, i, SID_MUTE_ALL);
  a.clear(); b.clear();
  note(702000, 0, 14, 14, { 0x11 }, 1, &a); note(802000, 0, 39, 39, { 0x11 }, 1, &b);
  check(a == W({ 0 }) && b == W({ 0x11 }), "a full list: the rest are heard");
  sidMuteClear(&mute);
  uint32_t left = 0;
  for (uint32_t x : mute.ad) left |= x;
  for (uint32_t x : mute.sr) left |= x;
  check(!left, "cleared");
  // A player that sets the envelope after the gate: the melody's note after a drum has the drum's
  start(1000);
  sidMuteSet(&mute, 0x40, 0x09, 0x0A, SID_MUTE_ALL);
  uint32_t t = 100000;
  bool heard = true;
  for (int i = 0; i < 20; i++, t += 200000) {
    voice(t, 0, 0x40, 0x09, 0x0A, 20, true);
    voice(t + 100000, 0, 0x40, 0x09, 0x44, 20, true);
    write(t + 120000, 4, 0x41); heard = heard && (i == 0 || onSid == 0x41);
  }
  check(heard && mute.late, "envelopes after the gate: nothing is silenced");
  for (int i = 0; i < 70; i++, t += 100000) voice(t, 0, 0x40, 0x09, 0x44, 20);
  a.clear(); note(t, 0, 0x09, 0x0A, { 0x41 }, 1, &a);
  check(!mute.late && a == W({ 0 }), "another player: on again");
  voice(t + 100000, 0, 0x40, 0x09, 0x44, 20, true);
  runTo(t + 200000);
  const bool off = mute.late && !mute.allow;
  runTo(t + 1500000);
  check(off && !mute.late && mute.allow, "after a silence too");
  // The maps
  start(5000);
  hold("Armalyte");
  withBeat();
  a.clear(); b.clear();
  note(10000, 0, 0x0A, 0x0A, { 0x81, 0x41 }, 20000, &a); note(110000, 0, 0x09, 0x0F, { 0x81, 0x41 }, 20000, &b);
  check(a == W({ 0, 0 }) && b == W({ 1, 0x41 }), "Armalyte: a snare is silent, a kick with a bass under it loses its noise");
  // Armalyte's noises are alike until their second update: the pitch the gate opens with tells a crash and a splash from a snare
  start(5000);
  hold("Armalyte");
  withBeat();
  const uint16_t begin[4] = { 0x07BF, 0x697F, 0x049B, 0x1D43 };
  uint32_t at = 10000;
  for (int i = 0; i < 4; i++, at += 200000) {
    write(at - 5000, 4, 0x80); write(at - 4990, 5, 0x0A); write(at - 4980, 6, 0x0A);
    write(at - 20, 0, begin[i] & 0xFF); write(at - 10, 1, begin[i] >> 8);
    write(at, 4, 0x81);
    write(at + 300, 0, 0xBF); write(at + 310, 1, 0x49);
  }
  runTo(at + 200000);
  check(ons(49) == 2 && ons(55) == 1 && ons(38) == 1 && ons(0) == 4, "Armalyte: crash, splash, snare, crash");
  check(mute.muted == 4, "Armalyte: all silent on the SID");
  // The same hisses with no beat are explosions: the SID's alone. A kick starts the beat, 4 seconds without one end it.
  start(5000);
  hold("Armalyte");
  sidMuteClear(&mute);
  sidMuteMap(&mute, &s.tunes[s.tune], false);
  std::vector<int> told, silent;
  auto hiss = [&](uint32_t t0) {
    const int n = ons(38); const uint32_t m0 = mute.muted;
    a.clear(); note(t0, 0, 0x0C, 0x0C, { 0x81 }, 1, &a); runTo(t0 + 30000);
    told.push_back(ons(38) - n); silent.push_back((int)(mute.muted - m0));
  };
  hiss(100000); hiss(3000000);
  note(5000000, 2, 0x09, 0x0F, { 0x81, 0x41 }, 20000, &b);
  hiss(5200000); hiss(8000000); hiss(9500000); hiss(12500000);
  check(told == std::vector<int>({ 0, 0, 1, 1, 0, 0 }) && silent == told, "Armalyte: hisses are drums only over a beat");
  hold("Commando");
  sidMuteClear(&mute);
  sidMuteMap(&mute, &s.tunes[s.tune], false);
  a.clear(); note(310000, 0, 0x0F, 0xC4, { 0x43 }, 1, &a);
  check(a == W({ 0x43 }), "Commando: a sound that is a drum at some pitches only is heard");
  std::vector<uint8_t> old = flash;                                    // maps of version 1: not known which have a note under them
  for (size_t i = 0; i < s.nTunes; i++) for (size_t k = 0; k < 8; k++)
    old[sizeof(SidMapsHeader) + i * sizeof(SidTuneMap) + offsetof(SidTuneMap, drums) + k * sizeof(SidDrumMap) + offsetof(SidDrumMap, check)] &= 0x3F;
  old[offsetof(SidMapsHeader, version)] = 1;
  const uint32_t crc = crc32(old.data() + sizeof(SidMapsHeader), (uint32_t)(old.size() - sizeof(SidMapsHeader)));
  memcpy(&old[offsetof(SidMapsHeader, crc32)], &crc, 4);
  check(!sidMapsLoad(&s, old.data(), crc32) && s.tunes[tuneNamed("Armalyte")].drums[1].check == SID_CHECK_LAYERED, "maps of version 1: only the noise goes");
}
// What was learned, kept (sidMemory.h)
static SidMemory memory;
static uint8_t areaAndPage[0x3400 + 256] __attribute__((aligned(8)));         // (whole pages are written: up to 255 bytes after it)
static uint8_t (&area)[0x3400] = (uint8_t (&)[0x3400])areaAndPage;
static uint32_t memoryDue, lastTune_, musicSince;
static void keepTo(uint32_t t) {           // both interrupts
  while ((int32_t)(t - memoryDue) >= 0) {
    runTo(memoryDue);
    memoryDue += sidMemoryStep(&memory, &s, mem, area, sizeof area, simNow);
    if (!s.busy) musicSince = simNow;      // midi.cpp's lastTuneNote()
    else if (const uint32_t v = lastTuneNow(&s, &learn, &memory, musicSince, 0x123, simNow)) lastTune_ = v;
  }
  runTo(t);
}
static void powerOn() {
  start(5000);
  learn.on = 1;
  memset(area, 0x5A, sizeof area);
  sidMemoryBoot(&memory);
  memoryDue = musicSince = simNow;
}
static int torn = -1;                      // the power goes after so many pages
static void resetButton() {
  sidPutAside(&memory, &learn, area, sizeof area, simNow);
  if (!sidMemoryDue(&memory)) return;
  sidMemoryWrite(&memory, area, sizeof area, [](uint32_t slot, const uint8_t* d, uint32_t n) {
    memset(slots[slot], 0xFF, (n + 4095u) & ~4095u);
    int left = torn < 0 ? 1000 : torn;
    for (uint32_t i = (n + 255u) / 256u; i-- && left > 0; left--) memcpy(slots[slot] + i * 256u, areaAndPage + (d - area) + i * 256u, 256u);
  }, [](uint32_t slot) { memset(slots[slot], 0, 256); });
}
static void program(uint32_t which, uint32_t base) {                           // a player and its music
  uint32_t x = which * 77777u + 1u;
  for (uint32_t i = 0; i < 0x1800; i++) { x = x * 1664525u + 1013904223u; mem[base + i] = (uint8_t)((x >> 24) | 0x20u); }   // (0x20: no stores)
  for (uint32_t i = 0; i < 24; i++) { mem[base + 40 + i * 20] = 0x8D; mem[base + 41 + i * 20] = (uint8_t)i; mem[base + 42 + i * 20] = 0xD4; }
}
static uint32_t tuneFrom;
static std::vector<uint32_t> beats(uint32_t seconds, uint8_t sr = 0xD8) {      // a kick twice a second; each time to the hit, or ~0
  std::vector<uint32_t> r;
  tuneFrom = simNow + 20000;
  for (uint32_t i = 0; i < seconds * 2u; i++) {
    const uint32_t t = tuneFrom + i * 500000u, b = 14, n0 = (uint32_t)sent.size();
    const uint8_t ctl[4] = { 0x11, 0x81, 0x41, 0x40 };
    const uint16_t f[4] = { 0x130, 0x3D00, 0x900, 0x600 };
    for (uint32_t k = 0; k < 4; k++) {
      const uint32_t at = t + k * 19950u;
      keepTo(at);
      mem[0x1000 + 0x700] = (uint8_t)i;    // the player's variables
      if (!k) { write(at, b + 4, 0); write(at + 4, b + 5, 0x08); write(at + 8, b + 6, sr); }
      write(at + 12, b, f[k] & 255); write(at + 16, b + 1, f[k] >> 8); write(at + 20, b + 4, ctl[k]);
    }
    keepTo(t + 400000u);
    uint32_t hit = ~0u;
    for (size_t j = n0; j < sent.size(); j++) if (sent[j].st == 0x99 && hit == ~0u) hit = sent[j].at - t;
    r.push_back(hit);
  }
  return r;
}
static uint32_t inFlash() { uint32_t n = 0; for (uint32_t i = 0; i < SID_SLOTS; i++) n += sidKeptGood(SID_SLOT(i), SID_SLOT_SIZE); return n; }
// The drum check: CONNECTED and QUIET by the time (ms), from START on a clock that may wrap. What it sends, and when (ms).
struct CheckNote { uint32_t ms; int note, velocity; };
template <typename C, typename Q> static std::vector<CheckNote> checkRun(uint32_t start, C connected, Q quiet, uint8_t phase = 1) {
  DrumCheck c = { 0, 0, phase, 0 };
  std::vector<CheckNote> out;
  for (uint32_t us = 0, ms = 0; us < 40000000u; ms = us / 1000u) us += drumCheckStep(&c, connected(ms), quiet(ms), start + us, [&](uint32_t n, uint32_t v) { out.push_back({ ms, (int)n, (int)v }); });
  if (c.phase) out.push_back({ 0, -1, -1 });                                    // (it must end)
  return out;
}
static void drumCheckTests() {
  check(drumCheckVelocity(120, 0) == 120 && drumCheckVelocity(120, 1) == 104 && drumCheckVelocity(120, 2) == 85 && drumCheckVelocity(120, 3) == 60 && drumCheckVelocity(120, 99) == 120, "drum check: its volumes");
  check(!drumCheckVelocity(0, 0) && !drumCheckVelocity(0, 3) && drumCheckVelocity(1, 3) == 1, "...a note's end stays one, and a hit a hit");
  const auto yes = [](uint32_t) { return true; };
  const auto no = [](uint32_t) { return false; };
  const auto right = [](const std::vector<CheckNote>& v, uint32_t from) {
    std::string on;
    int sounding[128] = {};
    for (const CheckNote& n : v) {
      if (n.note < 0 || n.velocity < 0 || n.velocity > 127 || (sounding[n.note] += n.velocity ? 1 : -1) < 0 || sounding[n.note] > 1) return false;
      if (n.velocity) on += std::to_string(n.ms - from) + ":" + std::to_string(n.note) + " ";
    }
    for (int n : sounding) if (n) return false;                                 // (every note ends, before it comes again)
    return on == "0:36 0:50 170:50 340:36 340:47 510:47 680:36 680:45 850:45 1020:36 1020:41 1190:41 1360:36 1360:49 ";
  };
  check(right(checkRun(0, yes, yes), 2000), "drum check: the toms and a crash, once");
  check(right(checkRun(0xFFFFFFFFu - 2200000u, yes, yes), 2000), "...while the clock wraps");
  check(checkRun(0, yes, yes, 0).empty(), "...not when off");
  check(right(checkRun(0, [](uint32_t t) { return t >= 5000; }, yes), 7000), "...2s after the computer connects");
  check(right(checkRun(0, [](uint32_t t) { return t >= 1000 && (t < 2000 || t >= 3000); }, yes), 5000), "...and after it came back");
  check(checkRun(0, no, yes).empty(), "...never without a computer");
  check(checkRun(0, [](uint32_t t) { return t >= 19000; }, yes).empty(), "...nor much later");
  check(checkRun(0, yes, no).empty(), "...nor over music");
  check(right(checkRun(0, yes, [](uint32_t t) { return t < 500 || t >= 6000; }), 6000), "...but after it");
  check(right(checkRun(0, yes, [](uint32_t t) { return t < 2100; }), 2000), "...to its end once it has begun");
}
static void memoryTests() {
  auto fresh = [] { memset(slots, 0xFF, sizeof slots); memset(mem, 0, sizeof mem); torn = -1; };
  auto missed = [](const std::vector<uint32_t>& v) { return std::count(v.begin(), v.end(), ~0u); };
  fresh(); program(1, 0x1000); powerOn();
  auto r = beats(14);
  check(missed(r) >= 1 && r.back() != ~0u, "a new tune: its first drums are missed");
  check(memory.phase == SID_M_PLAY && memory.base == 0x1000 && memory.stable >= 60 && memory.stable < 64, "its player found, without its variables");
  keepTo(simNow + 3000000);
  check(!s.busy && memory.used && !inFlash(), "it ends: put aside, not written");
  r = beats(4);
  check(missed(r) == 0 || (missed(r) == 1 && r[0] == ~0u), "again: known");
  check(memory.nLoaded == 1 && memory.loaded == 0, "...from SRAM");
  resetButton();
  check(inFlash() == 1 && !memory.used && memory.nWritten == 1, "the RESET button: written");
  powerOn();
  r = beats(4);
  check(r[1] != ~0u && missed(r) <= 1 && memory.loaded == 1, "after a power off: known, from flash");
  resetButton();
  check(memory.nWritten == 0, "nothing new: not written again");
  mem[0x9000] = 1; program(2, 0x9000);                                          // another program's player, bigger
  for (uint32_t i = 0; i < 60; i++) { mem[0x9400 + i * 10] = 0x9D; mem[0x9401 + i * 10] = 0; mem[0x9402 + i * 10] = 0xD4; }
  powerOn();
  r = beats(4);
  check(memory.loaded == 1 && memory.base == 0x1000, "found with another player in memory too");
  fresh(); program(3, 0x1000); powerOn(); beats(14); resetButton();
  check(inFlash() == 1, "a reset while it plays: written");
  program(4, 0x1000); powerOn(); beats(3);
  check(!memory.nLoaded, "another tune at the same place: not taken for it");
  program(3, 0x2000); memset(mem + 0x1000, 0, 0x1000); powerOn(); beats(3);
  check(!memory.nLoaded, "...nor at another place");
  fresh(); program(5, 0x1000); powerOn(); beats(8); keepTo(simNow + 3000000); resetButton();
  check(!inFlash(), "a tune of 8 seconds: not kept");
  fresh(); powerOn(); beats(14); keepTo(simNow + 3000000); resetButton();
  check(!inFlash(), "no player in memory: not kept");
  // Another program's music with no silence between them
  fresh(); program(6, 0x1000); powerOn(); beats(14);
  program(7, 0x1000); beats(14, 0xC8); keepTo(simNow + 3000000); resetButton();
  check(inFlash() == 2, "one tune straight after another: both, apart");
  program(7, 0x1000); powerOn(); beats(3, 0xC8);
  uint32_t live = 0;
  for (const SidSound& x : learn.sounds) live += x.live;
  check(memory.loaded == 2 && live == 1, "...the second with only its own sounds");   // (the first: up to 2s of the second's too)
  // The flash damaged, and the power gone while it is written
  slots[0][700 % sidAside(slots[0], 0)->length] ^= 4;
  program(6, 0x1000); powerOn(); beats(3);
  check(!memory.nLoaded && !sidUsedSlot(&memory, 0) && sidUsedSlot(&memory, 1), "a bit wrong: not used");
  fresh(); program(8, 0x1000);
  for (torn = 0; torn < 2; torn++) { powerOn(); beats(14); resetButton(); check(!inFlash() && memory.nLost == 1, "the power gone while writing: no tune there"); }
  torn = -1;
  powerOn(); beats(14); resetButton();
  check(inFlash() == 1, "and written the next time");
  // The 80 columns had the memory
  fresh(); powerOn(); beats(14); keepTo(simNow + 3000000);
  program(9, 0x1000); powerOn(); beats(14); keepTo(simNow + 3000000);
  memset(area + 100, 0x20, 2000);
  resetButton();
  check(!inFlash() && memory.nLost == 1 && !memory.used, "overwritten: not written");
  // More tunes than there are slots
  fresh();
  for (uint32_t i = 0; i < SID_SLOTS + 2u; i++) { program(100 + i, 0x1000); powerOn(); beats(12); resetButton(); }
  check(inFlash() == SID_SLOTS, "all slots in use");
  program(100, 0x1000); powerOn(); beats(3);
  const bool gone = !memory.nLoaded;
  program(102, 0x1000); powerOn(); beats(3);
  check(gone && memory.nLoaded == 1, "the oldest gives way");
  memory.forget = 1;
  resetButton();
  check(!inFlash() && !memory.valid[0] && !memory.valid[1], "all forgotten");
  powerOn(); beats(3);
  check(!memory.nLoaded, "...for good");
  // Several in SRAM: the oldest gives way there too, and a tune with a map or with learning off is not kept
  fresh(); powerOn();
  for (uint32_t i = 0; i < 40; i++) { program(200 + i, 0x1000); beats(12); keepTo(simNow + 3000000); }
  check(memory.used > 10000 && memory.used <= sizeof area && memory.nLost > 0, "many tunes with no reset: the last ones");
  resetButton();
  check(inFlash() >= 20 && !memory.used, "...all written");
  fresh(); program(50, 0x1000); powerOn(); learn.on = 0; beats(14); keepTo(simNow + 3000000); resetButton();
  check(!inFlash(), "learning off: nothing kept");
}
// What the mute does to a tune: each sound's notes, and those with a drum on the MIDI
static int muteReport(const char* file, const char* tune) {
  FILE* const f = fopen(file, "r");
  if (!f) return 1;
  unsigned long t, g, v, end = 0;
  start(0);
  if (tune) { hold(tune); sidMuteMap(&mute, &s.tunes[s.tune], false); } else learn.on = 1;
  struct Note { uint8_t wave, ad, sr, how; uint32_t at; bool sent; };
  std::vector<Note> all;
  int cur[3] = { -1, -1, -1 };
  auto look = [&] {
    if (tune) return;
    for (uint32_t i = 0; i < 3; i++) if (cur[i] >= 0 && learn.watch[i].sent && learn.watch[i].at == all[(size_t)cur[i]].at) all[(size_t)cur[i]].sent = true;
  };
  uint8_t was[25] = {};
  while (fscanf(f, "%lu %lu %lu", &t, &g, &v) == 3) {
    while ((int32_t)((uint32_t)t - due) >= 0) { runTo(due); look(); }
    if (g < 21 && g % 7 == 4 && (v & 1) && !(was[g] & 1)) cur[g / 7] = -1;
    const uint32_t m0 = mute.muted, q0 = mute.quieter;
    write((uint32_t)t, (uint32_t)g, (uint32_t)v);
    if (g < 21 && g % 7 == 4) {
      if ((v & 1) && !(was[g] & 1)) { cur[g / 7] = (int)all.size(); all.push_back({ (uint8_t)(v >> 4), was[g + 1], was[g + 2], 0, (uint32_t)t, false }); }
      if (cur[g / 7] >= 0) {
        Note& n = all[(size_t)cur[g / 7]];
        if (mute.muted != m0) n.how = 1;
        if (mute.quieter != q0) n.how = 2;
      }
    }
    was[g] = (uint8_t)v;
    end = t;
  }
  for (uint32_t i = 0; i < 100; i++) { runTo((uint32_t)end + i * 1000); look(); }
  struct Sum { int n[3][2]; };
  std::vector<std::pair<uint32_t, Sum>> sums;
  for (const Note& n : all) {
    const uint32_t k = (uint32_t)n.wave << 16 | (uint32_t)n.ad << 8 | n.sr;
    auto it = std::find_if(sums.begin(), sums.end(), [&](const auto& x) { return x.first == k; });
    if (it == sums.end()) { sums.push_back({ k, {} }); it = sums.end() - 1; }
    it->second.n[n.how][n.sent]++;
  }
  Sum a = {};
  for (auto& x : sums) {
    for (int h = 0; h < 3; h++) for (int d = 0; d < 2; d++) a.n[h][d] += x.second.n[h][d];
    const auto& n = x.second.n;
    if (n[0][1] || n[1][0] || n[1][1] || n[2][0] || n[2][1])
      printf("  %X0/%04X heard %d (+%d drums) silent %d (+%d) noise gone %d (+%d)\n", x.first >> 16, x.first & 0xFFFF, n[0][0], n[0][1], n[1][0], n[1][1], n[2][0], n[2][1]);
  }
  printf("notes: heard %d, a drum too %d; silent with a drum %d, without %d; noise gone with a drum %d, without %d; MIDI %d%s\n",
         a.n[0][0], a.n[0][1], a.n[1][1], a.n[1][0], a.n[2][1], a.n[2][0], ons(0), mute.late ? " LATE" : "");
  return 0;
}

// "Last tune", on the menu's page (lastTune.h)
static std::string lastWords() {
  char w[40];
  lastTuneText(w, sizeof w, lastTune_, flash.data());
  return w;
}
static void lastTuneTests() {
  const auto fresh = [] { memset(slots, 0xFF, sizeof slots); memset(mem, 0, sizeof mem); torn = -1; lastTune_ = 0; };
  const auto is = [](const char* want, const char* what) { const std::string w = lastWords(); check(w == want, what); if (w != want) printf("  it says: %s\n", w.c_str()); };
  fresh(); is("Last tune: none since power on", "last tune: none yet");
  program(1, 0x1000); powerOn(); beats(2); is("Last tune: none since power on", "...a jingle doesn't count");
  beats(3); { const std::string w = lastWords(); check(w.substr(0, 20) == "Last tune: learning," && w.substr(w.size() - 7) == " of 10s", "...being learned"); }
  beats(9); is("Last tune: learned, 1 drum", "...learned");
  keepTo(simNow + 3000000); is("Last tune: learned, 1 drum", "...and it stays when the music ends");
  resetButton(); lastTune_ = 0; powerOn(); beats(4); is("Last tune: learned, 1 drum", "...known again: at once");
  fresh(); program(1, 0x1000); powerOn(); learn.on = 0; beats(4); is("Last tune: unknown, not learned", "...with Unknown tunes off");
  fresh(); powerOn(); beats(14); is("Last tune: 1 drum, can't be kept", "...no player found");
  s.busy = 1;
  for (uint32_t i = 0; i < s.nTunes; i++) {
    uint32_t crc;
    memcpy(&crc, &flash[offsetof(SidMapsHeader, crc32)], 4);
    s.tune = (uint8_t)i;
    lastTune_ = lastTuneNow(&s, &learn, &memory, simNow, crc, simNow);
    const std::string w = lastWords();
    check(w == std::string("Last tune: ") + s.tunes[i].name && w.size() <= 37, "...with a map: its name");
    lastTune_ ^= 0x100;
    is("Last tune: a known one", "...of other maps");
  }
  s.tune = SID_NO_TUNE;
  lastTune_ = 0x12345678; is("Last tune: none since power on", "...not from a random register");
}
int main(int argc, char** argv) {
  readMaps();
  if (argc == 4 && !strcmp(argv[1], "trace")) {
    FILE* const f = fopen(argv[2], "r");
    if (!f) return 1;
    unsigned long t, g, v, last = 0;
    start(0);
    hold(argv[3]);
    size_t seen = 0;
    unsigned long long whole = 0;
    auto show = [&] { for (; seen < sent.size(); seen++) if (sent[seen].st == 0x99) { while ((uint32_t)(whole) != sent[seen].at) whole += (uint32_t)(sent[seen].at - (uint32_t)whole); printf("%llu %d\n", whole, sent[seen].note); } };
    while (fscanf(f, "%lu %lu %lu", &t, &g, &v) == 3) { write((uint32_t)t, g, v); last = t; show(); }
    runTo((uint32_t)last + 100000);
    show();
    if (!balanced() || s.lost) { fprintf(stderr, "notes left on, or %u events lost\n", s.lost); return 1; }
    return 0;
  }
  if (argc == 3 && !strcmp(argv[1], "learn")) {
    FILE* const f = fopen(argv[2], "r");
    if (!f) return 1;
    unsigned long t, g, v, last = 0;
    uint32_t shown[3] = { ~0u, ~0u, ~0u };
    start(0);
    learn.on = 1;
    auto show = [&] {
      for (uint32_t i = 0; i < 3; i++) {
        const SidWatch& w = learn.watch[i];
        if (w.sent && w.at != shown[i]) { shown[i] = w.at; printf("%u %u %u %u\n", w.at, i + 1, w.sent, simNow); }
      }
    };
    while (fscanf(f, "%lu %lu %lu", &t, &g, &v) == 3) {
      while ((int32_t)((uint32_t)t - due) >= 0) { runTo(due); show(); }
      write((uint32_t)t, g, v);
      last = t;
    }
    for (uint32_t i = 0; i < 1000; i++) { runTo((uint32_t)last + i * 200); show(); }
    if (!balanced() || s.lost) { fprintf(stderr, "notes left on, or %u events lost\n", s.lost); return 1; }
    return 0;
  }
  if ((argc == 3 || argc == 4) && !strcmp(argv[1], "mute")) return muteReport(argv[2], argc == 4 ? argv[3] : nullptr);
  if (argc == 3 && !strcmp(argv[1], "find")) {
    FILE* const f = fopen(argv[2], "rb");
    if (!f || fread(mem, 1, sizeof mem, f) != sizeof mem) return 1;
    start(0);
    s.busy = 0;                                                        // (to the end of memory)
    sidScanStart(&s);
    while (s.scanning) sidScanStep(&s, mem, 16, 0);
    for (uint32_t i = 0; i < s.nTunes; i++) printf("%s %u of %u\n", s.tunes[i].name, s.foundLast[i], s.tunes[i].hashes);
    const uint32_t d = sidDecide(&s);
    printf("found: %s\n", d == SID_NO_TUNE ? "none" : s.tunes[d].name);
    return 0;
  }
  mapTests();
  tests();
  muteTests();
  memoryTests();
  drumCheckTests();
  lastTuneTests();
  printf("compared %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
