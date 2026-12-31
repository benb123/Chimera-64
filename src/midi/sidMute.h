// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SID_MUTE_H_
#define SID_MUTE_H_
// The drums the MIDI plays, silent on the SID (settings.sidDrumsOnly). Included by sidDrums.h, after sidLearn.h.
//
// Core 0 asks for each write to a control register what the SID gets instead (sidMuteAsk(), before the bus write), and says
// after it what the program wrote (sidMuteWrote()). Before the write there is hardly any time (~60 clocks for the CPU's own,
// fewer on the 65816, none for the REU's, one a cycle: tests/C64/timing/sidmute.s; after it ~150). So sidMuteWrote() has the
// answers ready, a bit for each waveform with the gate off and on, and sidMuteAsk() only looks at its bit.
//
// A sound is known by its waveform and envelope when the gate opens. Two ways:
//   SID_MUTE_ALL    a drum and nothing else: no waveform until the voice's next gate
//   SID_MUTE_NOISE  a drum inside a note (a bass with a hi-hat on it): only its noise goes, the note plays on
// Core 1 keeps the list: from the tune's map, or from what it learns. Players that set the envelope after the gate can't be
// followed: the envelope at the gate is the last note's, and the wrong note would go. Nothing is silenced then.

enum { SID_MUTE_NONE = 0, SID_MUTE_ALL, SID_MUTE_NOISE };
#define SID_MUTES 16u                      // a bit each in the tables
#define SID_SILENT    1u             // until the voice's next gate
#define SID_NO_NOISE  2u             // the same, its noise
#define SID_UNDECIDED 4u             // the gate is off, or open with no waveform yet (a hard restart's test bit)
#define SID_LATE_NOTES 32u                 // an envelope set after its gate: so many notes without one before the mute goes on

struct SidAsk { uint32_t other, keep; };   // a bit by sidMuteBit(): the SID doesn't get it as written, but only the bits in keep
#define SID_KEEP_GATE 0x0Fu                // for keep: all but the waveform, so the envelope goes on. (0: silent)
#define SID_NOISES 0xFF00FF00u              // those with the noise bit
struct SidMute {
  uint8_t arm[32];                         // (first: midi.h's SID_MUTE_ARM) by control register: ask what to send
  uint8_t (*entry)(uint32_t, uint32_t, const void*);   // (then this: SID_MUTE_ENTRY, which passes ask)
  void (*page)(uint16_t, uint8_t);
  volatile uint32_t muted, quieter;        // notes: silent, without their noise
  SidAsk ask[32];                          // by control register (at a whole 0x100: midi.h)
  uint8_t flags[32];                       // by control register
  uint8_t reg[32];                         // what the program wrote
  uint32_t noise;                          // the list's sounds with SID_MUTE_NOISE
  uint32_t allow;                          // 0: nothing is silenced (envelopes set too late), else all ones
  uint16_t ad[256], sr[256];               // the list's sounds with this envelope, a bit each
  // core 1's
  struct { uint8_t wave, ad, sr, how; } list[SID_MUTES];
  uint8_t late, on;                        // on: the setting
  uint32_t quiet[32];                      // core 0's, as ask: these notes lose only their noise
};

SID_INLINE uint32_t sidMuteBit(uint32_t val) { return val >> 4 | (val & 1u) << 4; }
SID_INLINE uint32_t sidMuteAsk(const SidAsk* ask, uint32_t g, uint32_t val) {   // (~12 clocks at most: the 65816 at 1MHz)
  const uint32_t i = sidMuteBit(val);
  return ask[g].other >> i & 1u ? val & ask[g].keep : val;                     // (midi.cpp's hotSidMute() is this in assembler)
}
SID_INLINE void sidMuteWrote(SidMute* m, uint32_t g, uint32_t val) {
  m->reg[g] = (uint8_t)val;
  if (!(0x1C3870u >> g & 1u)) return;                                          // 4-6, 11-13, 18-20
  const uint32_t c = g < 7u ? 4u : g < 14u ? 11u : 18u;
  uint32_t flags = m->flags[c];
  if (g == c) {
    if (!(val & 1u)) flags |= SID_UNDECIDED;
    else if (flags & SID_UNDECIDED) {
      const uint32_t i = sidMuteBit(val);
      if (m->quiet[c] >> i & 1u) { flags = SID_NO_NOISE; m->quieter = m->quieter + 1u; }
      else if (m->ask[c].other >> i & 1u) { flags = SID_SILENT; m->muted = m->muted + 1u; }
      else flags = val >> 4 ? 0u : SID_UNDECIDED;
    }
    m->flags[c] = (uint8_t)flags;
  }
  uint32_t none = flags & SID_SILENT ? ~0u : 0u, quiet = flags & SID_NO_NOISE ? ~0u : 0u;
  if (flags & SID_UNDECIDED) {                                                 // the next gate: a new note
    none &= 0xFFFFu;
    quiet &= 0xFFFFu;
    for (uint32_t d = m->ad[m->reg[c + 1u]] & m->sr[m->reg[c + 2u]] & m->allow; d; d &= d - 1u) {        // (one, as a rule)
      const uint32_t i = 31u - (uint32_t)__builtin_clz(d & (0u - d)), bit = 0x10000u << m->list[i].wave;
      if (m->noise >> i & 1u) quiet |= bit; else none |= bit;
    }
  }
  quiet &= ~none;
  m->quiet[c] = quiet;                                                         // (without noise too: the note starts so)
  // One mask for all. With the gate off either is silent; with it on, and both kinds in the list for this envelope, the
  // noise of the second kind goes from the note's next write on.
  const bool all = none >> 16 != 0u;
  m->ask[c].keep = all ? 0u : SID_KEEP_GATE;
  m->ask[c].other = none | (quiet & (all ? SID_NOISES & 0xFFFFu : SID_NOISES));
  m->arm[c] = m->ask[c].other != 0u;
}

// ---- core 1: the list ----
SID_FUNC void sidMuteSet(SidMute* m, uint32_t wave, uint32_t ad, uint32_t sr, uint32_t how) {
  uint32_t i = 0, room = SID_MUTES;
  wave >>= 4;
  for (; i < SID_MUTES; i++) {
    if (!m->list[i].how) { if (room == SID_MUTES) room = i; continue; }
    if (m->list[i].wave == wave && m->list[i].ad == ad && m->list[i].sr == sr) break;
  }
  if (i == SID_MUTES) { if (!how || room == SID_MUTES) return; i = room; }     // (full: that drum is heard twice)
  if (m->list[i].how == how) return;
  const uint32_t bit = 1u << i;                                                // (core 0 looks at the list by the envelope's bits)
  m->ad[ad] = (uint16_t)(m->ad[ad] & ~bit);
  m->sr[sr] = (uint16_t)(m->sr[sr] & ~bit);
  SID_BARRIER();
  m->list[i].wave = (uint8_t)wave; m->list[i].ad = (uint8_t)ad; m->list[i].sr = (uint8_t)sr;
  m->list[i].how = (uint8_t)how;
  m->noise = how == SID_MUTE_NOISE ? m->noise | bit : m->noise & ~bit;
  SID_BARRIER();
  if (!how) return;
  m->ad[ad] = (uint16_t)(m->ad[ad] | bit);
  m->sr[sr] = (uint16_t)(m->sr[sr] | bit);
}
SID_FUNC void sidMuteClear(SidMute* m) {
  for (uint32_t i = 0; i < SID_MUTES; i++) sidMuteSet(m, (uint32_t)m->list[i].wave << 4, m->list[i].ad, m->list[i].sr, SID_MUTE_NONE);
}
// The tune is known: its map's drums. (Those with a check stay: the voice and pitch aren't looked at when the gate opens.)
// After sidMuteClear(), and when the tune's beat starts or ends.
SID_FUNC void sidMuteMap(SidMute* m, const SidTuneMap* t, bool beat) {
  for (uint32_t i = 0; i < t->nDrums; i++) {
    const SidDrumMap* const d = &t->drums[i];
    if (d->check & ~SID_CHECK_FLAGS) continue;
    sidMuteSet(m, d->wave, d->ad, d->sr, d->check & SID_CHECK_BEAT && !beat ? SID_MUTE_NONE : d->check & SID_CHECK_LAYERED ? SID_MUTE_NOISE : SID_MUTE_ALL);
  }
}
// The verdict on sound W has changed (ROLLS: its instrument plays tom rolls, sidRoll()): all the sounds that start as it does, together (they differ in when and how the noise comes).
SID_FUNC void sidMuteLearned(SidMute* m, const SidLearn* l, const SidSound* w, bool rolls) {
  uint32_t drums = 0, whole = 1, melody = 0;
  for (uint32_t i = 0; i < SID_SOUNDS; i++) {
    const SidSound* const s = &l->sounds[i];
    if (!s->live || !s->n || s->wave >> 4 != w->wave >> 4 || s->ad != w->ad || s->sr != w->sr) continue;
    const bool noisy = s->noise || s->wave & 0x80u;
    if (s->note && !s->check) {
      drums = 1;
      if (s->mute != SID_MUTE_ALL) whole = 0;
    } else if (!noisy) whole = 0;                                              // the same instrument without a drum
    else if (s->note || s->n >= 4u) melody = 1;                                // noise that isn't a drum, or not always
  }
  sidMuteSet(m, w->wave, w->ad, w->sr, rolls ? SID_MUTE_ALL : !drums || melody ? SID_MUTE_NONE : whole ? SID_MUTE_ALL : SID_MUTE_NOISE);
}
// A note has settled. LATE: its envelope is not the one its gate had.
SID_FUNC void sidMuteLate(SidMute* m, bool late) {
  m->late = late ? (uint8_t)SID_LATE_NOTES : m->late ? (uint8_t)(m->late - 1u) : 0u;
  m->allow = m->late ? 0u : ~0u;
}
// R: the SID as written, for the voices that play now.
SID_FUNC void sidMuteStart(SidMute* m, const uint8_t* r) {
  for (uint32_t i = 0; i < 32u; i++) { m->reg[i] = r[i]; m->flags[i] = m->arm[i] = 0; SID_KEEP_LOOP(); }
  for (uint32_t c = 4u; c <= 18u; c += 7u) {
    m->flags[c] = r[c] & 1u ? 0u : SID_UNDECIDED;
    m->ask[c].other = m->ask[c].keep = m->quiet[c] = 0;
  }
  m->allow = m->late ? 0u : ~0u;
}
#endif
