// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SID_LEARN_H_
#define SID_LEARN_H_
// The drums of a tune with no map, learned while it plays: tools/sidlearn.py's method (and tools/sidmap.py's rules), in
// small integer steps for the interrupt. Included by sidDrums.h. No calls outside itself, no tables (they'd be in flash).
//
// A sound is an instrument (waveform and envelope at the first update) and, where its noise starts later than that, the
// noise's pitch: one instrument can have two drums. Each note is watched for 80 ms and leaves a short record with its
// sound. The verdict on the last 32 of them says what the next one is, when it starts (or its noise does).

#define SID_WATCH_US   80000u              // sidmap.py: WATCH
#define SID_UPDATE_US    508u              // a state that lasts longer than this is one of the player's updates (500 cycles)
#define SID_LATE_US    45000u              // sidlearn.py: LATE
#define SID_SWEEP_US   60000u
#define SID_KEEP 32u                       // the notes a sound is judged by (sidlearn.py: KEEP)
#define SID_SOUNDS 32u
#define SID_INSTRUMENTS 16u                // with noise that starts later: does it go with the notes?
#define SID_UPDATES 12u
#define SID_ST 16u                         // pitches: 1/16 semitones, 0: none

enum { SID_K_NOISE = 1, SID_K_TONE = 2, SID_K_SWEEP = 4, SID_K_FALLS = 8, SID_K_TRILL = 16, SID_K_CLEAR = 32, SID_K_LOWFALL = 64, SID_K_TURNS = 128 };
struct SidRecord {                         // a note that was heard
  uint16_t noise, start, tone0, tone1;     // pitches: the first noise, at the gate, the first tone, the last tone
  uint8_t kind, fhi, voice, length;        // length: updates of the first run of noise
};
struct SidSound {
  uint32_t used;                           // when last (the oldest gives way)
  uint8_t wave, ad, sr, noise;             // noise: its semitone where it starts late, or 0
  uint8_t live, n, at, dirty;              // the records: how many, the next one's place
  // the verdict
  uint8_t note, check, nValues, nToms;     // 0: not a drum. Only with one of these values (SID_CHECK_FHI, _VOICE)
  uint8_t values[8], toms[8];              // toms: the start pitches (fhi), high to low
  uint8_t mute;                            // SID_MUTE_ALL: the drum is all there is; _NOISE: a note under it
  SidRecord rec[SID_KEEP];
};
struct SidInstrument {
  uint32_t used;
  uint8_t wave, ad, sr, live, n, at;
  uint32_t slides;                         // a bit a note: one falling pitch, the noise a part of it
  uint16_t noise[SID_KEEP], tone[SID_KEEP];
};
struct SidMute;
struct SidWatch {                          // a voice's note while it is watched
  uint32_t at, last;                       // the gate; the last write to its pitch or control
  uint16_t f, start;
  uint8_t ctl, active, settled, keyed, any, nUp;
  uint8_t sent;                            // the MIDI note it was, or 0
  uint8_t wave, ad, sr, fhi, noise;
  uint8_t uc[SID_UPDATES];
  uint16_t uf[SID_UPDATES], ut[SID_UPDATES];                                   // ut: 16us
};
struct SidLearn {
  uint8_t on;                              // the setting
  SidWatch watch[3];
  SidSound sounds[SID_SOUNDS];
  SidInstrument instruments[SID_INSTRUMENTS];
};

SID_INLINE SidLearn* sidLearnOf(SidDrums* d) { return (SidLearn*)(d + 1); }   // (the includer's memory: right after it)

// 12 * log2(f) in 1/16 semitones, to about 1/10 semitone. f: 1-65535
SID_FUNC uint32_t sidPitch(uint32_t f) {
  if (!f) return 0;
  const uint32_t o = 31u - (uint32_t)__builtin_clz(f), m = (f << (16u - o)) & 0xFFFFu;       // 2^o * (1 + m / 65536)
  const uint32_t c = m + (((m * (65536u - m)) >> 16) * 22534u >> 16);                         // m + .3438 m (1 - m)
  return ((o << 16 | c) >> 4) * (12u * SID_ST) >> 12;
}
SID_INLINE uint32_t sidSemi(uint32_t p) { return (p + SID_ST / 2u) / SID_ST; }
SID_INLINE uint32_t sidApart(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

SID_FUNC void sidPush(SidWatch* w) {       // the state that ends was one of the player's updates
  if (w->nUp >= SID_UPDATES) return;
  w->uc[w->nUp] = w->ctl;
  w->uf[w->nUp] = w->f;
  w->ut[w->nUp] = (uint16_t)((w->last - w->at) >> 4);
  w->nUp++;
}

// What the note was, from its updates.
SID_FUNC void sidJudge(const SidWatch* w, uint32_t voice, SidRecord* r) {
  uint32_t kind = w->any & (SID_K_NOISE | SID_K_TONE), prev = 0, first = 0, sum = 0, down = 0, steps = 0, bad = 0;
  uint32_t runs = 0, inRun = 0, length = 0, tones = 0, gone = 0, sweepOver = 0;
  uint32_t toneMax = 0, before = 0, falling = 1, back = 0, jump = 0, jumps = 0, fell = 1, last = 0;
  r->noise = r->tone0 = r->tone1 = 0;
  for (uint32_t i = 0; i < w->nUp; i++) {
    const uint32_t c = w->uc[i], p = sidPitch(w->uf[i]);
    if (!c && !w->uf[i]) continue;
    const bool noise = (c & 0x80u) != 0, tone = !noise && (c & 0x70u) != 0;
    // a sweep: the pitch while the gate is open, each step the same way, none big
    if (!sweepOver && (w->ut[i] > SID_SWEEP_US / 16u || (steps + (prev != 0) && !(c & 1u)))) sweepOver = 1;
    if (!sweepOver && p && p != prev) {
      if (prev) {
        const uint32_t d = sidApart(p, prev);
        steps++;
        if (p < prev) down++;
        if (d > 8u * SID_ST) bad = 1;
      } else first = p;
      last = p;
      prev = p;
    }
    // jumps of about an octave, up and down
    if (p && before) {
      const uint32_t j = sidApart(p, before) > 10u * SID_ST ? p > before ? 1u : 2u : 0u;
      if (j && jump && j != jump) jumps++;
      jump = j;
    }
    if (p) before = p;
    if (noise) {
      if (!inRun) { runs++; if (runs > 1u) back = 1; }
      inRun = 1;
      if (runs == 1u) length++;
      if (!r->noise) r->noise = (uint16_t)p;
      gone = 1;
    } else inRun = 0;
    if (tone && p) {
      if (!r->tone0) r->tone0 = (uint16_t)p;
      if (gone) {                          // after the noise
        if (!tones) sum = p;
        else {
          if (p > r->tone1) falling = fell = 0;
          else if (r->tone1 - p >= 6u * SID_ST) fell = 0;
        }
        tones++;
        if (p > toneMax) toneMax = p;
      } else if (r->tone1 && (p > r->tone1 || r->tone1 - p >= 6u * SID_ST)) fell = 0;        // (falls: all its tone)
      r->tone1 = (uint16_t)p;
    }
  }
  const uint32_t drop = r->tone0 > r->tone1 ? r->tone0 - r->tone1 : 0u;
  if (fell && drop >= 3u * SID_ST / 2u) kind |= SID_K_FALLS;
  if (jumps >= 2u) kind |= SID_K_TRILL;
  if (runs > 1u) kind |= SID_K_TURNS;
  const uint32_t low = 2529u;              // sidPitch(0x2400): 540 Hz
  if (tones >= 2u && sum < low && falling && sum - r->tone1 >= 3u * SID_ST / 2u) kind |= SID_K_LOWFALL;
  if (kind & SID_K_LOWFALL || (back && tones && toneMax < low)) kind |= SID_K_CLEAR;       // (back: noise and tone take turns)
  if (!(kind & SID_K_NOISE) && steps >= 3u && !bad && (down == 0 || down == steps) && sidApart(last, first) >= 5u * SID_ST / 2u) kind |= SID_K_SWEEP;
  if (inRun && !(kind & SID_K_TONE)) length++;                                                  // (only noise, and not cut off)
  r->kind = (uint8_t)kind;
  r->start = (uint16_t)sidPitch(w->start);
  r->fhi = w->fhi;
  r->voice = (uint8_t)(voice + 1u);
  r->length = (uint8_t)length;
}

// How many of the N values (0: none, not counted) are within a semitone of two pitches.
SID_FUNC uint32_t sidTwoPitches(const uint16_t* v, uint32_t stride, uint32_t n) {
  uint32_t at[4], count[4], k = 0;
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t p = v[i * stride];
    uint32_t j = 0;
    if (!p) continue;
    while (j < k && sidApart(at[j], p) > SID_ST) j++;
    if (j < k) count[j]++;
    else if (k < 4u) { at[k] = p; count[k++] = 1; }
  }
  uint32_t a = 0, b = 0;
  for (uint32_t j = 0; j < k; j++) {
    if (count[j] > a) { b = a; a = count[j]; } else if (count[j] > b) b = count[j];
  }
  return a + b;
}
// How many different semitones, up to 8
SID_FUNC uint32_t sidSemitones(const uint16_t* v, uint32_t stride, uint32_t n) {
  uint8_t s[8];
  uint32_t k = 0;
  for (uint32_t i = 0; i < n && k < 8u; i++) {
    const uint32_t p = sidSemi(v[i * stride]);
    uint32_t j = 0;
    if (!p) continue;
    while (j < k && s[j] != p) j++;
    if (j == k) s[k++] = (uint8_t)p;
  }
  return k;
}
// The noise goes with the notes: the same interval at 3 pitches or more.
SID_FUNC bool sidFollows(const uint16_t* noise, const uint16_t* tone, uint32_t stride, uint32_t n) {
  if (sidSemitones(noise, stride, n) < 3u) return false;
  uint8_t s[6], count[6];
  uint32_t k = 0, all = 0, most = 0;
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t a = noise[i * stride], b = tone[i * stride];
    if (!a || !b) continue;
    all++;
    const uint32_t d = sidSemi(a + 256u * SID_ST - b) & 0xFFu;
    uint32_t j = 0;
    while (j < k && s[j] != d) j++;
    if (j == k) { if (k == 6u) continue; s[k] = (uint8_t)d; count[k++] = 0; }
    if (++count[j] > most) most = count[j];
  }
  return all >= 1u && most * 5u >= all * 4u;
}
SID_FUNC uint32_t sidMedian(const SidRecord* r, uint32_t n, bool last) {
  uint16_t v[SID_KEEP];
  uint32_t k = 0;
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t p = last ? r[i].tone1 : r[i].tone0;
    if (!p) continue;
    uint32_t j = k++;
    for (; j && v[j - 1u] > p; j--) v[j] = v[j - 1u];
    v[j] = (uint16_t)p;
  }
  return k ? v[k / 2u] : 0u;
}

SID_FUNC bool sidIsDrum(const SidSound* s, const SidRecord* r, bool sweeps) {
  const uint32_t k = r->kind;
  return k & SID_K_NOISE || (sweeps && (s->n == 1u ? k & SID_K_SWEEP : true));
}

// Is the sound a drum, and which? (sidmap.py: unsure(), build().) FOLLOWS: its instrument's noise goes with the notes.
SID_FUNC void sidVerdict(SidSound* s, bool follows) {
  const SidRecord* const r = s->rec;
  const uint32_t n = s->n, stride = sizeof(SidRecord) / 2u;
  uint32_t clear = 0, both = 0, falls = 0, trill = 0, sweep = 0, low = 0, noisy = 0, turns = 0, ticks = 0, alone = 0;
  s->note = s->check = s->nValues = s->nToms = 0;
  if (follows) return;
  for (uint32_t i = 0; i < n; i++) {
    const uint32_t k = r[i].kind;
    clear += (k & SID_K_CLEAR) != 0;
    both += (k & (SID_K_NOISE | SID_K_TONE)) == (SID_K_NOISE | SID_K_TONE);
    noisy += (k & SID_K_NOISE) != 0;
    falls += (k & SID_K_FALLS) != 0;
    trill += (k & SID_K_TRILL) != 0;
    sweep += (k & SID_K_SWEEP) != 0;
    low += (k & SID_K_LOWFALL) != 0;
    turns += (k & SID_K_TURNS) != 0;
    ticks += (k & (SID_K_NOISE | SID_K_TONE)) == SID_K_NOISE && r[i].length == 1u;
    alone += !(k & SID_K_TONE) || k & (SID_K_CLEAR | SID_K_TURNS | SID_K_FALLS | SID_K_SWEEP);   // (no tone, or one that is a drum's)
  }
  const uint32_t tones = sidSemitones(&r->tone1, stride, n);
  if (clear != n && (n < 2u || (both * 2u > n && n < 8u && tones < 2u))) return;                // can't tell yet
  const bool sweeps = sweep * 2u > n;
  if (!noisy && !sweeps) return;
  const uint32_t two = sidTwoPitches(&r->noise, stride, n);
  if (both * 2u > n && falls * 2u <= n &&
      (sidFollows(&r->noise, &r->tone1, stride, n) || (trill * 2u > n && tones >= 3u) ||
       (two * 20u < n * 17u && sidSemitones(&r->start, stride, n) >= 4u))) return;             // a melody, noise on its attack
  // The first check that separates the drums from the rest: none, the start pitch, the voice
  uint32_t drums = 0;
  for (uint32_t i = 0; i < n; i++) drums += sidIsDrum(s, &r[i], sweeps);
  uint32_t wrong = drums < n - drums ? drums : n - drums;
  if (drums * 2u > n) s->note = 1;                                                             // (named below)
  for (uint32_t c = SID_CHECK_FHI; c <= SID_CHECK_VOICE && wrong; c++) {
    uint8_t v[8], yes[8], no[8], k = 0;
    bool room = true;
    for (uint32_t i = 0; i < n; i++) {
      const uint32_t x = c == SID_CHECK_FHI ? r[i].fhi : r[i].voice;
      uint32_t j = 0;
      while (j < k && v[j] != x) j++;
      if (j == k) { if (k == 8u) { room = false; break; } v[k] = (uint8_t)x; yes[k] = no[k] = 0; k++; }
      if (sidIsDrum(s, &r[i], sweeps)) yes[j]++; else no[j]++;
    }
    uint32_t w = 0, m = 0;
    for (uint32_t j = 0; j < k; j++) w += yes[j] < no[j] ? yes[j] : no[j];
    if (!room || w >= wrong) continue;
    wrong = w;
    s->check = (uint8_t)c;
    for (uint32_t j = 0; j < k; j++) if (yes[j] > no[j]) s->values[m++] = v[j];
    s->nValues = (uint8_t)m;
    s->note = m != 0;
  }
  if (!s->note) return;
  s->mute = alone * 2u > n && (tones < 3u || falls * 2u > drums) ? 1u : 2u;
  // Which drum
  const bool fixed = two * 20u >= n * 17u && both == drums;
  if (turns * 2u > drums) { s->note = 38; return; }                                            // noise and tone in turn: a snare
  if (falls * 2u > drums && sidSemitones(&r->start, stride, n) >= 3u) {                         // toms: by their pitch
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
      const uint32_t x = r[i].fhi;
      uint32_t j = 0;
      while (j < k && s->toms[j] != x) j++;
      if (j < k || k == 8u) continue;
      for (j = k++; j && s->toms[j - 1u] < x; j--) s->toms[j] = s->toms[j - 1u];
      s->toms[j] = (uint8_t)x;
    }
    s->nToms = (uint8_t)k;
    s->note = 45;
    return;
  }
  const uint32_t a = sidMedian(r, n, false), b = sidMedian(r, n, true);
  const SidRecord* const mid = &r[(n == SID_KEEP ? s->at + n / 2u : n / 2u) % SID_KEEP];   // (the ring's oldest is at the next one's place)
  if (fixed) {
    s->note = mid->kind & SID_K_TURNS ? 38u : low * 2u > n ? 36u : mid->length > 1u && (!b || b < 2365u) ? 36u : 42u;   // 300 Hz
    return;
  }
  if (sweeps && !noisy) s->note = 45;
  else if (both * 2u <= drums) s->note = ticks * 2u > drums ? 42u :                            // cut off after one update: a hi-hat
                                          (s->ad & 15u) <= 8u && (s->sr & 15u) <= 9u ? 42u : 38u;
  else if (!a) s->note = 38;
  else s->note = (a < 2445u && a > b + 8u) || a < 2111u ? 36u : a > 2600u ? 42u : 38u;          // 400 Hz, 120 Hz, 700 Hz
}

SID_FUNC SidSound* sidFind(SidLearn* l, const SidWatch* w, uint32_t noise, bool make, uint32_t now) {
  SidSound* old = &l->sounds[0];
  for (uint32_t i = 0; i < SID_SOUNDS; i++) {
    SidSound* const s = &l->sounds[i];
    if (s->live && s->wave == w->wave && s->ad == w->ad && s->sr == w->sr && s->noise == noise) { s->used = now; return s; }
    if (!s->live ? old->live : old->live && (int32_t)(s->used - old->used) < 0) old = s;
  }
  if (!make) return nullptr;
  old->live = 1;
  old->wave = w->wave; old->ad = w->ad; old->sr = w->sr; old->noise = (uint8_t)noise;
  old->n = old->at = old->dirty = old->note = 0;
  old->used = now;
  return old;
}
// The instrument's noise and tones together
SID_FUNC SidInstrument* sidInstrument(SidLearn* l, uint32_t wave, uint32_t ad, uint32_t sr, bool make, uint32_t now) {
  SidInstrument* old = &l->instruments[0];
  for (uint32_t i = 0; i < SID_INSTRUMENTS; i++) {
    SidInstrument* const s = &l->instruments[i];
    if (s->live && s->wave == wave && s->ad == ad && s->sr == sr) { s->used = now; return s; }
    if (!s->live ? old->live : old->live && (int32_t)(s->used - old->used) < 0) old = s;
  }
  if (!make) return nullptr;
  old->live = 1;
  old->wave = (uint8_t)wave; old->ad = (uint8_t)ad; old->sr = (uint8_t)sr;
  old->n = old->at = 0;
  old->slides = 0;
  old->used = now;
  return old;
}

// A tom roll: the notes slide down from 3 pitches or more, with noise on the way (Last Ninja 2). Each pitch is another sound, heard
// too seldom to be judged by itself, so the instrument is. NOISE: the new note's, in semitones. Returns its tom, or 0.
SID_FUNC uint32_t sidRoll(const SidInstrument* m, uint32_t noise) {
  uint8_t s[8];
  uint32_t k = 0, slides = 0, higher = 0, known = 0;
  for (uint32_t i = 0; i < m->n; i++) {
    if (!(m->slides & (1u << i))) continue;
    slides++;
    const uint32_t p = sidSemi(m->noise[i]);
    uint32_t j = 0;
    while (j < k && s[j] != p) j++;
    if (j < k || k == 8u) continue;
    s[k++] = (uint8_t)p;
    higher += p > noise;
    known |= p == noise;
  }
  if (k < 3u || slides * 2u <= m->n) return 0;
  const uint32_t at = higher * 4u / (k + !known);
  return at == 0u ? 50u : at == 1u ? 47u : at == 2u ? 45u : 41u;
}

// The note W starts: is its sound a drum?
SID_FUNC void sidLearned(SidDrums* d, SidWatch* w, uint32_t voice, uint32_t now) {
  const SidSound* const s = sidFind(sidLearnOf(d), w, w->noise, false, now);
  if (w->sent || d->tune != SID_NO_TUNE || !d->scans) return;                                 // (a map wins)
  const SidInstrument* const m = w->noise ? sidInstrument(sidLearnOf(d), w->wave, w->ad, w->sr, false, now) : nullptr;
  const uint32_t tom = m ? sidRoll(m, w->noise) : 0u;
  if (tom) { w->sent = (uint8_t)tom; sidHit(d, tom, now, true); return; }
  if (!s || !s->note) return;
  bool ok = !s->check;
  const uint32_t x = s->check == SID_CHECK_FHI ? w->fhi : voice + 1u;
  for (uint32_t i = 0; i < s->nValues; i++) ok |= s->values[i] == x;
  if (!ok) return;
  uint32_t note = s->note;
  for (uint32_t i = 0; i < s->nToms; i++) {
    if (s->toms[i] != w->fhi) continue;
    const uint32_t k = i * 4u / s->nToms;
    note = k == 0u ? 50u : k == 1u ? 47u : k == 2u ? 45u : 41u;
  }
  w->sent = (uint8_t)note;
  sidHit(d, note, now, true);
}

// The note is over, or has been watched long enough: its record
SID_FUNC void sidHeard(SidDrums* d, uint32_t voice, uint32_t now) {
  SidLearn* const l = sidLearnOf(d);
  SidWatch* const w = &l->watch[voice];
  if (!w->active) return;
  w->active = 0;
  if (!w->settled) return;
  sidPush(w);
  SidSound* const s = sidFind(l, w, w->noise, true, now);
  SidRecord* const r = &s->rec[s->at];
  sidJudge(w, voice, r);
  s->at = (uint8_t)((s->at + 1u) % SID_KEEP);
  if (s->n < SID_KEEP) s->n++;
  s->dirty = 1;
  if (!s->noise) return;
  SidInstrument* const m = sidInstrument(l, s->wave, s->ad, s->sr, true, now);
  m->noise[m->at] = r->noise;
  m->tone[m->at] = r->tone1;
  const uint32_t bit = 1u << m->at;
  m->slides = (r->kind & (SID_K_FALLS | SID_K_TURNS)) == SID_K_FALLS && r->tone0 > r->noise && r->noise > r->tone1 ? m->slides | bit : m->slides & ~bit;
  m->at = (uint8_t)((m->at + 1u) % SID_KEEP);
  if (m->n < SID_KEEP) m->n++;
}

// A write to a voice's pitch or control register, before it is in d->r.
SID_FUNC void sidWatchWrite(SidDrums* d, uint32_t t, uint32_t voice, uint32_t k, uint32_t v, uint32_t now) {
  SidWatch* const w = &sidLearnOf(d)->watch[voice];
  const uint8_t* const r = d->r + voice * 7u;
  if (k == 4u && (v & 1u) && !(r[4] & 1u)) {
    sidHeard(d, voice, now);
    w->active = 1;
    w->settled = w->keyed = w->sent = w->nUp = w->noise = 0;
    w->at = w->last = t;
    w->ctl = (uint8_t)v;
    w->f = w->start = (uint16_t)(r[0] | r[1] << 8);
    w->any = v & 0x80u ? SID_K_NOISE : v & 0x70u ? SID_K_TONE : 0;
    return;
  }
  if (!w->active || t - w->at >= SID_WATCH_US) return;
  if (t - w->last > SID_UPDATE_US) sidPush(w);
  w->last = t;
  if (k == 0u) w->f = (uint16_t)((w->f & 0xFF00u) | v);
  else if (k == 1u) w->f = (uint16_t)((w->f & 0xFFu) | v << 8);
  else {
    w->ctl = (uint8_t)v;
    w->any |= v & 0x80u ? SID_K_NOISE : v & 0x70u ? SID_K_TONE : 0;
  }
}

// Up to T nothing more was written: what is known now? (Before each write, and with no writes.)
SID_FUNC void sidWatchTime(SidDrums* d, uint32_t t, uint32_t now) {
  SidLearn* const l = sidLearnOf(d);
  for (uint32_t v = 0; v < 3u; v++) {
    SidWatch* const w = &l->watch[v];
    if (!w->active) continue;
    const uint8_t* const r = d->r + v * 7u;
    const int32_t age = (int32_t)(t - w->at);
    if (!w->settled) {
      if (age <= (int32_t)SID_SETTLE_US) continue;
      w->settled = 1;
      w->wave = r[4] & 0xFEu; w->ad = r[5]; w->sr = r[6]; w->fhi = r[1];
      if (w->wave & 0x80u) w->keyed = 1;
      sidLearned(d, w, v, now);
    }
    if (!w->keyed && w->ctl & 0x80u && w->f && w->last - w->at < SID_LATE_US && (int32_t)(t - w->last) > (int32_t)SID_UPDATE_US) {
      w->keyed = 1;
      w->noise = (uint8_t)sidSemi(sidPitch(w->f));
      sidLearned(d, w, v, now);
    }
    if (age >= (int32_t)SID_WATCH_US) sidHeard(d, v, now);
  }
}
SID_FUNC void sidMuteLearned(SidMute* m, const SidLearn* l, const SidSound* w, bool rolls);        // sidMute.h
// One verdict a call.
SID_FUNC bool sidLearnTick(SidDrums* d, uint32_t now) {
  SidLearn* const l = sidLearnOf(d);
  for (uint32_t i = 0; i < SID_SOUNDS; i++) {
    SidSound* const s = &l->sounds[i];
    if (!s->dirty) continue;
    s->dirty = 0;
    const SidInstrument* const m = s->noise ? sidInstrument(l, s->wave, s->ad, s->sr, false, now) : nullptr;
    sidVerdict(s, m && sidFollows(m->noise, m->tone, 1u, m->n));
    if (d->tune == SID_NO_TUNE) sidMuteLearned(SID_MUTE_STATE(), l, s, m && sidRoll(m, s->noise) != 0u);
    return true;
  }
  return false;
}
SID_FUNC void sidForget(SidDrums* d) {
  SidLearn* const l = sidLearnOf(d);
  for (uint32_t i = 0; i < 3u; i++) { l->watch[i].active = 0; SID_KEEP_LOOP(); }
  for (uint32_t i = 0; i < SID_SOUNDS; i++) { l->sounds[i].live = l->sounds[i].dirty = 0; SID_KEEP_LOOP(); }
  for (uint32_t i = 0; i < SID_INSTRUMENTS; i++) { l->instruments[i].live = 0; SID_KEEP_LOOP(); }
}
#endif
