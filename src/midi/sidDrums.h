// SPDX-License-Identifier: GPL-3.0-or-later
// SID drums (SID_ANALYSER.md): the C64 program's SID writes to MIDI drum notes. Which tune is in the C64's memory, which of its
// notes are drums, and their note on and off. The maps: sidMaps.h (tools/sidmapc.py makes them from tools/sidmaps).
//
// The same rules as tools/c64midi.py's Matcher and Finder. Plain code: also for the host test (tests/test_siddrums.cpp).
// midi.cpp includes it with the hardware's macros; there it runs on core 1, from a timer interrupt, copied to SRAM: it calls nothing
// outside itself, and each call is short (a few events, or a few bytes of the search).
#ifndef SID_DRUMS_H_
#define SID_DRUMS_H_

#include <stdint.h>

#ifndef SID_FUNC
#define SID_FUNC static
#endif

#define SID_TUNES_MAX 16u
#define SID_HASHES_MAX 2048u
#define SID_NO_TUNE 0xFFu
#define SID_ANY_GAP 0xFFu
#define SID_GAP_NEAR 15u                   // cycles: Arkanoid's two drums with one step have 45 (40 in its map) and 94

enum { SID_CHECK_NONE = 0, SID_CHECK_FHI, SID_CHECK_VOICE,
       SID_CHECK_BEAT = 0x20,              // (with any of them) a drum only while the tune has a beat: sidBeat()
       SID_CHECK_START = 0x40,             // (with any of them) pitch[] is not the start pitch's high byte but sidStart()
       SID_CHECK_LAYERED = 0x80,         // (with any of them) a note goes on under the drum: sidMute.h
       SID_CHECK_FLAGS = 0xE0 };
struct SidDrumMap {                        // a sound on a voice, by how it starts
  uint8_t wave, ad, sr;                    // control register without the gate, envelope
  uint8_t check, nValues, values[4];       // and only with one of these start pitches (high byte), or voices
  uint8_t note;
  uint8_t nPitches, pitch[4], pitchNote[4];   // another note for these start pitches (toms)
};
// The whole pitch at the moment the gate opens, before the player's first update puts the drum's own there (Armalyte's noises:
// a crash, a splash or a snare, alike until the second update). In 8 bits: sidmapc.py checks that it tells them apart.
static inline __attribute__((always_inline)) uint8_t sidStart(uint8_t lo, uint8_t hi) { return lo ^ hi; }
struct SidVolumeMap { uint8_t step, gap, note; };   // a drum in the volume register: its first step, the time to it (cycles)
// A sampled drum: SID_SAMPLE_WINDOW successive values of the volume register, from near its start (the last in LO's low 4 bits).
// Wherever they come: samples follow each other with no gap (Turbo Outrun).
#define SID_SAMPLE_WINDOW 12u
struct SidSampleMap { uint32_t lo; uint16_t hi; uint8_t note; };
struct SidTuneMap {
  char name[24];
  uint16_t hashes;                         // its fingerprint's size
  uint8_t nDrums, nVolumes, nSamples;
  SidDrumMap drums[8];
  SidVolumeMap volumes[8];
  SidSampleMap samples[8];
};

struct SidDrums {
  // the tables (copied at boot: no flash while the C64 runs)
  uint32_t nTunes, nHashes;
  SidTuneMap tunes[SID_TUNES_MAX];
  uint32_t hash[SID_HASHES_MAX];           // sorted
  uint8_t hashTune[SID_HASHES_MAX];
  // the SID as written
  uint8_t r[32];
  uint8_t waiting;                         // bits: voices whose gate has just opened...
  uint32_t gateAt[3];                      // ...when
  uint8_t gateAd[3], gateSr[3];            // ...with this envelope
  uint8_t gateStart[3];                    // ...and pitch: sidStart()
  uint8_t beat;                            // the tune has one now
  uint32_t volLast, volStart, volCount;
  uint8_t volFirst, volStep, volGap;
  uint32_t volLo, volHi;                   // the last values, 4 bits each
  // the notes on
  struct { uint8_t note, on, held; uint32_t at, count; } notes[8];                 // held: voices with it, not sent yet, since AT
  // which tune
  volatile uint8_t tune;                   // SID_NO_TUNE: none
  uint8_t busy, scanning, written;
  uint32_t lastWrite, scanDone, hitAt, hitsSeen;
  uint32_t pos, h;                         // the search: the next byte, the rolling hash
  uint8_t window[32];
  uint32_t seen[SID_HASHES_MAX / 32u];
  uint16_t found[SID_TUNES_MAX], foundLast[SID_TUNES_MAX];
  // counters
  uint32_t beatAt;                         // the last drum that makes a beat
  volatile uint32_t hits, scans, lost, maxUs;
  // the queue's reader
  uint32_t tail;
  // !midi test
  volatile uint32_t test;
  uint32_t testAt;
  const char* noMaps;                      // why there are none, or null
};

#define SID_SETTLE_US   2000u              // a player's update is over: the envelope is set (sidmap.py's)
#define SID_NOTE_US    50000u
#define SID_TOGETHER_US 1800u              // the same drum on two voices: they come within 1750us, the next hit after 17ms
#define SID_BURST_US    1015u              // 1000 cycles without a volume write: the next one starts a burst
#define SID_BURST_MIN     20u              // this many: a drum, not the music's volume
#define SID_BEAT_US  4000000u              // no kick or snare for this long: no beat. (Armalyte's longest gap with one: 3.05s)
#define SID_QUIET_US 1000000u              // no write for this long: silence
#define SID_AGAIN_US 2000000u              // music, no tune found: look again
#define SID_NO_DRUMS_US 6000000u           // a tune, but no drum for this long: is it still there?
#define SID_LEAST 20u                      // a match: this many hashes, 3 in 10 of the fingerprint, 4 times the next tune's
#define SID_DRUM_CHANNEL 9u

#define SID_PRIME 0x01000193u
#define SID_PRIME_OUT 0x447C1481u          // to the 32nd: a byte leaves the window
constexpr uint32_t sidPower(uint32_t x, uint32_t n) { return n ? x * sidPower(x, n - 1u) : 1u; }
static_assert(sidPower(SID_PRIME, 32u) == SID_PRIME_OUT, "the window's size");

// The capture's queue (sidCapture.h): core 0 writes it, and another reader (core 1's drain) has its own tail
#define SID_QUEUE 256u                     // sidCapture.h's SID_RING
#define SID_BATCH 8u                       // events a call
#define SID_POLL_US 500u

// From the includer: SID_SEND(status, note, velocity): to the MIDI port. SID_NOW(): microseconds, the clock of the queue's times.
// SID_BARRIER(): memory order between the cores. SID_MUTE_STATE(): the SidMute (sidMute.h).
#define SID_KEEP_LOOP() __asm volatile ("")   // (or the compiler makes a call of memset() of the loop)

SID_FUNC void sidNoteOff(SidDrums* s, uint32_t i) {
  if (!s->notes[i].on) return;
  s->notes[i].on = 0;
  SID_SEND(0x80u | SID_DRUM_CHANNEL, s->notes[i].note, 0u);
}
SID_FUNC void sidRelease(SidDrums* s) {
  for (uint32_t i = 0; i < 8u; i++) { s->notes[i].held = 0; sidNoteOff(s, i); }
}
SID_FUNC void sidNoteOn(SidDrums* s, uint32_t i, uint32_t velocity, uint32_t now) {
  s->notes[i].held = 0;
  sidNoteOff(s, i);
  s->notes[i].on = 1;
  s->notes[i].at = now;
  s->notes[i].count++;
  s->hits = s->hits + 1u;
  SID_SEND(0x90u | SID_DRUM_CHANNEL, s->notes[i].note, velocity);
}
// VOICE: a drum on a voice waits for the other voices. Two or three with the same drum: one hit, harder.
SID_FUNC void sidHit(SidDrums* s, uint32_t note, uint32_t now, bool voice) {
  uint32_t i = 0;
  while (i < 8u && s->notes[i].note != note && s->notes[i].note) i++;
  if (i == 8u) return;                     // (a map has no more than 8 notes: sidmapc.py)
  s->notes[i].note = (uint8_t)note;
  if (!voice) { sidNoteOn(s, i, 100u, now); return; }
  if (s->notes[i].held++) return;
  sidNoteOff(s, i);
  s->notes[i].at = now;
}
// Those that have waited: 3 dB more for two voices, 5 dB for three (a velocity's level is about its square)
SID_FUNC void sidHeld(SidDrums* s, uint32_t now) {
  for (uint32_t i = 0; i < 8u; i++) {
    const uint32_t n = s->notes[i].held;
    if (n && now - s->notes[i].at >= SID_TOGETHER_US) sidNoteOn(s, i, n == 1u ? 100u : n == 2u ? 119u : 127u, now);
  }
}

#define SID_INLINE static inline __attribute__((always_inline))
#include "sidLearn.h"
#include "sidMute.h"

// Armalyte's hisses are cymbals and snares over a beat, but explosions in the slow music with the same player: those stay on the
// SID, and are no MIDI drums. The drums without SID_CHECK_BEAT make the beat.
SID_FUNC void sidBeat(SidDrums* s, bool beat) {
  if (s->beat == (uint8_t)beat) return;
  s->beat = beat;
  sidMuteMap(SID_MUTE_STATE(), &s->tunes[s->tune], beat);
}
// Voices whose gate opened more than SID_SETTLE_US before T: is it a drum?
SID_FUNC void sidSettle(SidDrums* s, uint32_t t, uint32_t now) {
  for (uint32_t v = 0; v < 3u; v++) {
    if (!(s->waiting & (1u << v)) || (int32_t)(t - s->gateAt[v]) <= (int32_t)SID_SETTLE_US) continue;
    s->waiting = (uint8_t)(s->waiting & ~(1u << v));
    const uint8_t* const r = s->r + v * 7u;
    if (r[4] & 1u) sidMuteLate(SID_MUTE_STATE(), r[5] != s->gateAd[v] || r[6] != s->gateSr[v]);
    if (s->tune == SID_NO_TUNE) continue;
    const SidTuneMap* const m = &s->tunes[s->tune];
    for (uint32_t i = 0; i < m->nDrums; i++) {
      const SidDrumMap* const d = &m->drums[i];
      if ((r[4] & 0xFEu) != d->wave || r[5] != d->ad || r[6] != d->sr) continue;
      const uint32_t c = d->check & ~SID_CHECK_FLAGS, x = c == SID_CHECK_FHI ? r[1] : v + 1u;
      bool ok = c == SID_CHECK_NONE;
      for (uint32_t k = 0; k < d->nValues; k++) ok |= d->values[k] == x;
      if (!ok) break;
      if (!(d->check & SID_CHECK_BEAT)) { s->beatAt = now; sidBeat(s, true); }
      else if (!s->beat) break;
      uint32_t note = d->note;
      const uint32_t p = d->check & SID_CHECK_START ? s->gateStart[v] : r[1];
      for (uint32_t k = 0; k < d->nPitches; k++) if (d->pitch[k] == p) note = d->pitchNote[k];
      sidHit(s, note, now, true);
      break;
    }
  }
}

// A write at T (us). In order.
SID_FUNC void sidEvent(SidDrums* s, uint32_t t, uint32_t g, uint32_t v, uint32_t now) {
  const bool learn = sidLearnOf(s)->on;
  sidSettle(s, t, now);
  if (learn) sidWatchTime(s, t, now);
  s->lastWrite = t;
  s->written = 1;
  if (g == 24u) {
    s->volHi = (s->volHi << 4 | s->volLo >> 28) & 0xFFFFu;
    s->volLo = s->volLo << 4 | (v & 15u);
    if (s->tune != SID_NO_TUNE) {
      const SidTuneMap* const m = &s->tunes[s->tune];
      for (uint32_t i = 0; i < m->nSamples; i++) {
        if (m->samples[i].lo == s->volLo && m->samples[i].hi == s->volHi) { sidHit(s, m->samples[i].note, now, false); break; }
      }
    }
    if (!s->volCount || t - s->volLast > SID_BURST_US) {
      s->volCount = 0;
      s->volFirst = (uint8_t)(v & 15u);
      s->volStart = t;
    } else if (s->volCount == 1u) {
      s->volStep = (uint8_t)((v - s->volFirst) & 15u);
      const uint32_t c = ((t - s->volLast) * 1009u) >> 10;                     // PAL cycles
      s->volGap = (uint8_t)(c > 254u ? 254u : c);
    }
    s->volCount++;
    s->volLast = t;
    if (s->volCount == SID_BURST_MIN && s->tune != SID_NO_TUNE) {
      const SidTuneMap* const m = &s->tunes[s->tune];
      uint32_t note = 0;
      for (uint32_t i = 0; i < m->nVolumes; i++) {                             // (those with a gap first)
        const SidVolumeMap* const d = &m->volumes[i];
        if (!note && d->step == s->volStep && (d->gap == SID_ANY_GAP || (uint32_t)(s->volGap - d->gap + SID_GAP_NEAR) <= 2u * SID_GAP_NEAR)) note = d->note;
      }
      if (note) sidHit(s, note, now, false);
    }
  } else if (g < 21u) {
    const uint32_t voice = g / 7u, k = g - voice * 7u;
    if (learn && (k < 2u || k == 4u)) sidWatchWrite(s, t, voice, k, v, now);
    const uint32_t b = g == 4u ? 0u : g == 11u ? 1u : g == 18u ? 2u : 3u;
    if (b < 3u && (v & 1u) && !(s->r[g] & 1u)) {
      s->waiting = (uint8_t)(s->waiting | (1u << b));
      s->gateAt[b] = t;
      s->gateAd[b] = s->r[g + 1u];
      s->gateSr[b] = s->r[g + 2u];
      s->gateStart[b] = sidStart(s->r[g - 4u], s->r[g - 3u]);
    }
  }
  s->r[g & 31u] = (uint8_t)v;
}

// Events were lost: what is known of the voices may be wrong.
SID_FUNC void sidLost(SidDrums* s) {
  s->waiting = 0;
  s->volCount = s->volLo = s->volHi = 0;       // (no window is all 0: sidmapc.py)
  for (uint32_t i = 0; i < 3u; i++) { sidLearnOf(s)->watch[i].active = 0; SID_KEEP_LOOP(); }
  sidRelease(s);
}

// ---- which tune: tools/sidtune.py's hashes, over the C64's RAM ----
// The tune the hashes found so far say, or SID_NO_TUNE.
SID_FUNC uint32_t sidDecide(const SidDrums* s) {
  uint32_t best = 0, second = 0, which = SID_NO_TUNE;
  for (uint32_t i = 0; i < s->nTunes; i++) {
    const uint32_t n = s->found[i];
    if (n > best) { second = best; best = n; which = i; }
    else if (n > second) second = n;
  }
  if (which == SID_NO_TUNE || best < SID_LEAST || best * 10u < s->tunes[which].hashes * 3u || best < second * 4u) return SID_NO_TUNE;
  return which;
}
SID_FUNC void sidScanStart(SidDrums* s) {
  s->scanning = 1;
  s->pos = 0;
  s->h = 0;
  for (uint32_t i = 0; i < SID_HASHES_MAX / 32u; i++) { s->seen[i] = 0; SID_KEEP_LOOP(); }
  for (uint32_t i = 0; i < SID_TUNES_MAX; i++) { s->found[i] = 0; SID_KEEP_LOOP(); }
}
SID_FUNC void sidScanEnd(SidDrums* s, uint32_t tune, uint32_t now) {
  s->scanning = 0;
  s->scanDone = now;
  s->scans = s->scans + 1u;
  for (uint32_t i = 0; i < SID_TUNES_MAX; i++) { s->foundLast[i] = s->found[i]; SID_KEEP_LOOP(); }
  if (!s->busy || tune == s->tune) return;
  sidRelease(s);
  s->tune = (uint8_t)tune;
  s->beat = 0;
  sidMuteClear(SID_MUTE_STATE());
  if (tune != SID_NO_TUNE) sidMuteMap(SID_MUTE_STATE(), &s->tunes[tune], false);
}
// N more bytes of RAM. (32 byte windows; the bytes hashed are kept, as the program may write there meanwhile.)
SID_FUNC void sidScanStep(SidDrums* s, const uint8_t* mem, uint32_t n, uint32_t now) {
  const uint32_t PRIME = SID_PRIME, OUT = SID_PRIME_OUT;
  for (; n; n--) {
    const uint32_t at = s->pos++, k = at & 31u, c = mem[at];
    uint32_t h = s->h * PRIME + c + 1u;
    if (at >= 32u) h -= (s->window[k] + 1u) * OUT;
    s->h = h;
    s->window[k] = (uint8_t)c;
    if (at >= 31u && !((h * 0x9E3779B1u) >> 16 & 31u)) {                       // 1 in 32, wherever it is in memory
      uint32_t lo = 0, hi = s->nHashes;
      while (lo < hi) {
        const uint32_t mid = (lo + hi) >> 1;
        if (s->hash[mid] < h) lo = mid + 1u; else hi = mid;
      }
      if (lo < s->nHashes && s->hash[lo] == h && !(s->seen[lo >> 5] & (1u << (lo & 31u)))) {
        s->seen[lo >> 5] |= 1u << (lo & 31u);
        s->found[s->hashTune[lo]]++;
      }
    }
    if (!(s->pos & 0x1FFFu)) {                                                 // every 8KB: clear already?
      const uint32_t tune = sidDecide(s);
      if (s->pos == 0x10000u || (s->busy && tune != SID_NO_TUNE)) { sidScanEnd(s, tune, now); return; }
    }
  }
}
// The writes up to NOW have been seen. True: call again soon, there is a search to go on with.
SID_FUNC bool sidTick(SidDrums* s, const uint8_t* mem, uint32_t now) {
  sidSettle(s, now - 5u, now);
  if (sidLearnOf(s)->on) {
    sidWatchTime(s, now - 5u, now);
    if (sidLearnTick(s, now)) return true;
  }
  for (uint32_t i = 0; i < 8u; i++) if (s->notes[i].on && now - s->notes[i].at >= SID_NOTE_US) sidNoteOff(s, i);
  if (s->test && now - s->testAt >= 250000u) {
    const uint32_t n = s->test & 3u;
    s->testAt = now;
    s->test = s->test - 1u;
    sidHit(s, n == 0u ? 36u : n == 2u ? 38u : 42u, now, false);
  }
  if (s->scanning) {
    sidScanStep(s, mem, 16u, now);
    return s->scanning != 0;
  }
  if (s->beat && now - s->beatAt > SID_BEAT_US && s->tune != SID_NO_TUNE) sidBeat(s, false);
  if (s->hits != s->hitsSeen) { s->hitsSeen = s->hits; s->hitAt = now; }
  if (s->written) {
    s->written = 0;
    if (!s->busy) { s->busy = 1; s->hitAt = now; sidScanStart(s); return true; }   // it starts: look at once
  }
  if (!s->busy) return false;
  if ((int32_t)(now - s->lastWrite) > (int32_t)SID_QUIET_US) {
    s->busy = 0;
    sidForget(s);
    if (s->tune == SID_NO_TUNE) sidMuteClear(SID_MUTE_STATE());
    SID_MUTE_STATE()->late = 1;            // (perhaps another player next)
    sidMuteLate(SID_MUTE_STATE(), false);
    return false;
  }
  const uint32_t since = now - s->scanDone;
  if (s->tune == SID_NO_TUNE ? since > SID_AGAIN_US : since > SID_NO_DRUMS_US && now - s->hitAt > SID_NO_DRUMS_US) {
    sidScanStart(s);
    return true;
  }
  return false;
}

// The interrupt's work: the queue's next few events, or the rest. Returns when to come again (us).
SID_FUNC uint32_t sidPoll(SidDrums* s, const volatile uint32_t* queue, const volatile uint32_t* headAt, const uint8_t* mem) {
  const uint32_t head = *headAt, n = head - s->tail;
  SID_BARRIER();
  const uint32_t now = SID_NOW();            // (after the head: no event is newer)
  sidHeld(s, now);
  if (n >= SID_QUEUE) {                      // more than it holds, or the capture was started again (its count from 0)
    if ((int32_t)n > 0) s->lost = s->lost + n;
    s->tail = head;
    sidLost(s);
    return SID_POLL_US;
  }
  const uint32_t batch = n < SID_BATCH ? n : SID_BATCH;
  for (uint32_t i = 0; i < batch; i++) {
    const uint32_t e = queue[s->tail % SID_QUEUE];
    SID_BARRIER();
    if (*headAt - s->tail >= SID_QUEUE) return 1u;   // overwritten while it was read: lost, the next call sees it
    s->tail++;
    sidEvent(s, now - ((now - (e >> 13)) & 0x7FFFFu), e >> 8 & 31u, e & 0xFFu, now);
  }
  if (n > batch) return 20u;
  return sidTick(s, mem, now) ? 25u : SID_POLL_US;
}

#endif
