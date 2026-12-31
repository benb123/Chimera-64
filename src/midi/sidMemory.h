// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SID_MEMORY_H_
#define SID_MEMORY_H_
// What was learned of a tune with no map (sidLearn.h), kept for the next time it plays. SID_ANALYSER.md, "Remembering a learned tune".
//
// Flash can't be written while the C64 runs: neither it nor the PSRAM can be read meanwhile. So a tune that ends is put aside in
// SRAM, and written when the C64 is in reset or about to be: its RESET button, the menu, !save, !reset (midi.cpp).
//
// The tune is known by the 4KB of RAM with most of the program's stores to the SID: its player, and as a rule its sounds. They are
// kept with their address, so whatever else is in memory doesn't matter. Blocks that change while it plays don't count.
//
// The notes that were heard are kept, not the verdicts on them: those are made again, by the rules of the firmware that plays it.
//
// Plain code, in small steps, for core 1's lowest interrupt (from flash: sidPoll() can interrupt it). Also for the host test.
// From the includer: SID_LOCK(), SID_UNLOCK(x): sidPoll() can't come between. SID_SLOT(i): a slot in flash, to read.
#include <stddef.h>

#define SID_SLOTS 64u                      // tunes in flash
#define SID_SLOT_SIZE 0x2000u              // two sectors
#define SID_BLOCKS 64u
#define SID_BLOCK 64u                      // bytes: 4KB in all
#define SID_KEPT 16u                       // notes of each sound (the learner judges by up to 32)
#define SID_STORES 1u                      // a player has this many stores to the SID (Creatures: one, in a loop)
#define SID_STABLE 16u                     // and this many blocks that stay as they are
#define SID_LEARN_US 10000000u             // a tune that played for less isn't kept (a jingle, an effect)
#define SID_LOOK_US   2000000u             // is it still there?
#define SID_ENDED_US   900000u             // no write for this long: it ends (before SID_QUIET_US: then the learner forgets)

#define SID_KEPT_MAGIC 0x4C343643u         // "C64L"
#define SID_KEPT_VERSION 1u                // another layout of what follows, or of SidRecord: another version
struct SidKept {                           // then nSounds of SidKeptSound, nInstruments of SidKeptInstrument
  uint32_t magic;
  uint16_t version, length;                // length: with this header
  uint32_t seq;                            // when it was written (the lowest gives way)
  uint32_t sum;                            // of all that follows
  uint32_t drums;                          // the verdicts, in one number
  uint16_t base;
  uint8_t nSounds, nInstruments;
  uint32_t key[SID_BLOCKS];                // each block's hash, or 0: it changes, or is empty
};
struct SidKeptSound { uint8_t wave, ad, sr, noise, n, spare[3]; };             // then N SidRecord
struct SidKeptInstrument { uint8_t wave, ad, sr, n; uint32_t slides; };        // then N of: uint16_t noise, tone
static_assert(sizeof(SidKept) == 280 && sizeof(SidKeptSound) == 8 && sizeof(SidRecord) == 12 && sizeof(SidKeptInstrument) == 8, "the layout in flash");
static_assert(sizeof(SidKept) + SID_SOUNDS * (sizeof(SidKeptSound) + SID_KEPT * sizeof(SidRecord)) +
              SID_INSTRUMENTS * (sizeof(SidKeptInstrument) + SID_KEPT * 4u) <= SID_SLOT_SIZE, "a tune fits its slot");

enum { SID_M_IDLE = 0, SID_M_SEEK, SID_M_MATCH, SID_M_LOAD, SID_M_PLAY, SID_M_ENDED };
struct SidMemory {
  uint8_t phase, forget;                   // forget: all of them, at the next chance to write
  uint8_t known, tries;                    // known: this tune was loaded, or put aside. tries: matches so far
  uint16_t base, at;                       // the player's place; the step within a phase
  uint8_t stable, best;                    // blocks that count; the best match (its slot + 1; above SID_SLOTS: put aside)
  uint8_t bestHits, loaded;                // loaded: the slot it came from + 1
  uint32_t startedAt, lookedAt, drums;     // drums: of what is kept of it
  uint32_t valid[SID_SLOTS / 32u];         // slots in use
  uint32_t used;                           // bytes in the area of those put aside: SidKept after SidKept
  uint32_t seq;
  uint32_t nLoaded, nWritten, nLost;       // for !midi. nLost: put aside and overwritten, or not written
  union { uint32_t key[SID_BLOCKS]; uint8_t stores[256]; };                    // stores: a page's, while it looks for the player
};

static inline uint32_t sidMix(uint32_t h, uint32_t w) { h = (h ^ w) * 0x9E3779B1u; return h ^ h >> 15; }
static uint32_t sidSum(const volatile uint32_t* p, uint32_t bytes) {
  uint32_t h = bytes;
  for (; bytes >= 4u; bytes -= 4u) h = sidMix(h, *p++);
  return h;
}
#define SID_SUMMED offsetof(SidKept, drums)
static uint32_t sidKeptSum(const SidKept* k, uint32_t length) { return sidSum((const uint32_t*)((const uint8_t*)k + SID_SUMMED), length - (uint32_t)SID_SUMMED); }
static bool sidKeptGood(const SidKept* k, uint32_t room) {
  const uint32_t n = k->length;
  return k->magic == SID_KEPT_MAGIC && k->version == SID_KEPT_VERSION && n >= sizeof(SidKept) && !(n & 3u) && n <= room &&
         k->nSounds <= SID_SOUNDS && k->nInstruments <= SID_INSTRUMENTS && sidKeptSum(k, n) == k->sum;
}
// A block of the C64's RAM. 0: nothing in it
static uint32_t sidBlock(const uint8_t* mem, uint32_t at) {
  uint32_t h = 0x811C9DC5u, w, first = 0, same = 1;
  for (uint32_t i = 0; i < SID_BLOCK; i += 4u) {
    memcpy(&w, mem + ((at + i) & 0xFFFFu), 4);                                 // (a base is a whole page, and 4KB below the end)
    if (!i) first = w;
    same &= w == first;
    h = sidMix(h, w);
  }
  return same ? 0u : h ? h : 1u;
}
// How many blocks of a tune are in memory; 0 as soon as it can't be that tune: 1 in 8 may differ.
static uint32_t sidKeptMatch(const uint32_t* key, uint32_t base, const uint8_t* mem) {
  uint32_t n = 0, wrong = 0;
  for (uint32_t i = 0; i < SID_BLOCKS; i++) {
    const uint32_t k = key[i];
    if (!k) continue;
    if (sidBlock(mem, base + i * SID_BLOCK) == k) n++;
    else if (++wrong > SID_BLOCKS / 8u) return 0;
  }
  return n >= SID_STABLE && wrong * 7u <= n ? n : 0u;
}
static bool sidKeptSame(const SidKept* a, const SidKept* b) {                  // the same tune's
  uint32_t n = 0, wrong = 0;
  if (a->base != b->base) return false;
  for (uint32_t i = 0; i < SID_BLOCKS; i++) {
    const uint32_t x = a->key[i], y = b->key[i];
    if (x && y) { if (x == y) n++; else wrong++; }
  }
  return n >= SID_STABLE / 2u && wrong * 7u <= n;
}
// The verdicts, in one number: any other verdict, another number
static uint32_t sidDrumsNow(const SidLearn* l) {
  uint32_t sum = 0;
  for (uint32_t i = 0; i < SID_SOUNDS; i++) {
    const SidSound* const s = &l->sounds[i];
    if (s->live && s->note) sum += sidMix(sidMix(1u, (uint32_t)s->wave << 24 | (uint32_t)s->ad << 16 | (uint32_t)s->sr << 8 | s->noise), (uint32_t)s->note << 16 | (uint32_t)s->check << 8 | s->mute);
  }
  return sum;
}
static bool sidUsedSlot(const SidMemory* m, uint32_t i) { return m->valid[i >> 5] >> (i & 31u) & 1u; }

// At boot, before the interrupts
static void sidMemoryBoot(SidMemory* m) {
  memset(m, 0, sizeof *m);
  for (uint32_t i = 0; i < SID_SLOTS; i++) {
    const SidKept* const k = SID_SLOT(i);
    if (!sidKeptGood(k, SID_SLOT_SIZE)) continue;
    m->valid[i >> 5] |= 1u << (i & 31u);
    if (k->seq > m->seq) m->seq = k->seq;
  }
}

static SidKept* sidAside(uint8_t* area, uint32_t at) { return (SidKept*)(area + at); }
static void sidAsideDrop(SidMemory* m, uint8_t* area, uint32_t at) {
  const uint32_t n = sidAside(area, at)->length;
  memmove(area + at, area + at + n, m->used - at - n);
  m->used -= n;
}
// The 80 columns have the same memory, if they are switched on: then what was put aside is gone.
static void sidAsideCheck(SidMemory* m, uint8_t* area, uint32_t room) {
  uint32_t at = 0;
  while (at < m->used) {
    const SidKept* const k = sidAside(area, at);
    if (m->used > room || at + sizeof(SidKept) > m->used || !sidKeptGood(k, m->used - at)) { m->used = at; m->nLost++; return; }
    at += k->length;
  }
}

// The tune ends, or the C64 is reset: what was learned of it, put aside. (Nothing new since it was loaded: not again.)
static void sidPutAside(SidMemory* m, const SidLearn* l, uint8_t* area, uint32_t room, uint32_t now) {
  const uint32_t drums = sidDrumsNow(l);
  if (m->phase != SID_M_PLAY && m->phase != SID_M_ENDED) return;
  if (now - m->startedAt < SID_LEARN_US || m->stable < SID_STABLE || !drums || (m->known && drums == m->drums)) return;
  uint32_t need = sizeof(SidKept);
  for (uint32_t i = 0; i < SID_SOUNDS; i++) if (l->sounds[i].live && l->sounds[i].n) need += (uint32_t)sizeof(SidKeptSound) + (l->sounds[i].n < SID_KEPT ? l->sounds[i].n : SID_KEPT) * (uint32_t)sizeof(SidRecord);
  for (uint32_t i = 0; i < SID_INSTRUMENTS; i++) if (l->instruments[i].live) need += (uint32_t)sizeof(SidKeptInstrument) + (l->instruments[i].n < SID_KEPT ? l->instruments[i].n : SID_KEPT) * 4u;
  need += 2u * (uint32_t)sizeof(SidRecord);                                    // (a sound may get another note meanwhile)
  if (need > room) return;
  sidAsideCheck(m, area, room);
  SidKept head;
  memset(&head, 0, sizeof head);
  head.magic = SID_KEPT_MAGIC;
  head.version = SID_KEPT_VERSION;
  head.drums = drums;
  head.base = m->base;
  memcpy(head.key, m->key, sizeof head.key);
  for (uint32_t at = 0; at < m->used;) {                                       // the same tune's, from before
    if (sidKeptSame(sidAside(area, at), &head)) sidAsideDrop(m, area, at);
    else at += sidAside(area, at)->length;
  }
  while (m->used + need > room) { sidAsideDrop(m, area, 0); m->nLost++; }      // (the oldest)
  uint8_t* const to = area + m->used;
  const uint32_t limit = room - m->used;
  uint32_t n = sizeof head;
  for (uint32_t i = 0; i < SID_SOUNDS; i++) {
    const SidSound* const s = &l->sounds[i];
    const uint32_t lock = SID_LOCK();
    const uint32_t k = s->n < SID_KEPT ? s->n : SID_KEPT;
    if (s->live && k && n + sizeof(SidKeptSound) + k * sizeof(SidRecord) <= limit) {
      const SidKeptSound h = { s->wave, s->ad, s->sr, s->noise, (uint8_t)k, {} };
      memcpy(to + n, &h, sizeof h);
      n += (uint32_t)sizeof h;
      for (uint32_t j = 0; j < k; j++, n += (uint32_t)sizeof(SidRecord)) memcpy(to + n, &s->rec[(s->at + SID_KEEP - k + j) % SID_KEEP], sizeof(SidRecord));   // the newest
      head.nSounds++;
    }
    SID_UNLOCK(lock);
  }
  for (uint32_t i = 0; i < SID_INSTRUMENTS; i++) {
    const SidInstrument* const s = &l->instruments[i];
    const uint32_t lock = SID_LOCK();
    const uint32_t k = s->n < SID_KEPT ? s->n : SID_KEPT;
    if (s->live && k && n + sizeof(SidKeptInstrument) + k * 4u <= limit) {
      SidKeptInstrument h = { s->wave, s->ad, s->sr, (uint8_t)k, 0 };
      uint8_t* const at = to + n;
      n += (uint32_t)sizeof h;
      for (uint32_t j = 0; j < k; j++, n += 4u) {
        const uint32_t r = (s->at + SID_KEEP - k + j) % SID_KEEP;
        h.slides |= (s->slides >> r & 1u) << j;
        memcpy(to + n, &s->noise[r], 2);
        memcpy(to + n + 2, &s->tone[r], 2);
      }
      memcpy(at, &h, sizeof h);
      head.nInstruments++;
    }
    SID_UNLOCK(lock);
  }
  head.length = (uint16_t)n;
  memcpy(to, &head, sizeof head);
  ((SidKept*)to)->sum = sidKeptSum((SidKept*)to, n);
  m->used += n;
  m->known = 1;
  m->drums = drums;
}

// One sound or instrument of a kept tune, into the learner. AT: its place; returns the next one's, or 0 if that can't be.
static uint32_t sidLoadOne(SidLearn* l, const SidKept* k, uint32_t at, bool instrument, uint32_t now) {
  uint32_t buf[(sizeof(SidKeptSound) + SID_KEPT * sizeof(SidRecord)) / 4u];
  const uint32_t each = instrument ? 4u : (uint32_t)sizeof(SidRecord);
  const volatile uint32_t* const from = (const volatile uint32_t*)((const uint8_t*)k + at);    // (first out of the slow flash, then locked)
  if (at + 8u > k->length) return 0;
  buf[0] = from[0]; buf[1] = from[1];
  const uint8_t* const h = (const uint8_t*)buf;
  const uint32_t n = instrument ? h[3] : h[4], size = 8u + n * each;
  if (!n || n > SID_KEPT || at + size > k->length) return 0;
  for (uint32_t i = 2; i < size / 4u; i++) buf[i] = from[i];
  const uint8_t* const data = h + 8;
  const uint32_t lock = SID_LOCK();
  if (instrument) {
    SidInstrument* to = nullptr;
    for (uint32_t i = 0; i < SID_INSTRUMENTS; i++) {
      SidInstrument* const s = &l->instruments[i];
      if (!s->live) { if (!to) to = s; continue; }
      if (s->wave == h[0] && s->ad == h[1] && s->sr == h[2]) { to = s->n < n ? s : nullptr; break; }
    }
    if (to) {
      to->used = now;
      to->wave = h[0]; to->ad = h[1]; to->sr = h[2]; to->live = 1; to->n = to->at = (uint8_t)n;
      to->slides = buf[1];
      for (uint32_t i = 0; i < n; i++) { memcpy(&to->noise[i], data + i * 4u, 2); memcpy(&to->tone[i], data + i * 4u + 2u, 2); }
    }
  } else {
    SidSound* to = nullptr;
    for (uint32_t i = 0; i < SID_SOUNDS; i++) {
      SidSound* const s = &l->sounds[i];
      if (!s->live) { if (!to) to = s; continue; }
      if (s->wave == h[0] && s->ad == h[1] && s->sr == h[2] && s->noise == h[3]) { to = s->n < n ? s : nullptr; break; }
    }
    if (to) {
      to->used = now;
      to->wave = h[0]; to->ad = h[1]; to->sr = h[2]; to->noise = h[3]; to->n = to->at = (uint8_t)n;
      to->note = to->check = to->nValues = to->nToms = to->mute = 0;
      memcpy(to->rec, data, n * sizeof(SidRecord));
      to->dirty = 1;                       // judged by the next interrupts, one in each
      to->live = 1;
    }
  }
  SID_UNLOCK(lock);
  return at + size;
}

// A step. Returns when to come again (us).
static uint32_t sidMemoryStep(SidMemory* m, SidDrums* d, const uint8_t* mem, uint8_t* area, uint32_t room, uint32_t now) {
  SidLearn* const l = sidLearnOf(d);
  const uint32_t SLOW = 10000u, QUICK = 100u;
  if (!l->on || !d->busy || d->tune != SID_NO_TUNE) { m->phase = SID_M_IDLE; return SLOW; }
  const uint32_t quiet = now - d->lastWrite;                                   // (lastWrite may be newer than NOW)
  const bool ended = (int32_t)quiet > (int32_t)SID_ENDED_US;
  switch (m->phase) {
  case SID_M_IDLE:
    if (ended) return SLOW;
    m->startedAt = now;
    m->known = m->loaded = m->tries = 0;
    m->stable = 0;
    m->base = 0;
    m->at = 0;
    m->phase = SID_M_SEEK;
    memset(m->stores, 0, sizeof m->stores);
    return QUICK;
  case SID_M_SEEK: {                       // 1KB more: STA, STX or STY $D400-$D418, also with an index
    for (uint32_t i = 0; i < 1024u; i++) {
      const uint32_t at = m->at * 1024u + i;
      if (mem[at] != 0xD4u || at < 2u || mem[at - 1u] > 0x18u) continue;
      const uint8_t op = mem[at - 2u];
      if ((op == 0x8Du || op == 0x8Eu || op == 0x8Cu || op == 0x99u || op == 0x9Du) && m->stores[at >> 8] < 255u) m->stores[at >> 8]++;
    }
    if (++m->at < 64u) return QUICK;
    uint32_t sum = 0, most = 0, base = 0;
    for (uint32_t p = 0; p < 256u; p++) {  // the 4KB with most, from the first page that has any
      sum += m->stores[p];
      if (p >= 16u) sum -= m->stores[p - 16u];
      if (p >= 15u && sum > most) { most = sum; base = p - 15u; }
    }
    while (most && base < 0xF0u && !m->stores[base]) base++;
    m->base = (uint16_t)(base << 8);
    m->stable = 0;
    for (uint32_t i = 0; i < SID_BLOCKS; i++) {
      m->key[i] = most >= SID_STORES ? sidBlock(mem, m->base + i * SID_BLOCK) : 0u;
      m->stable = (uint8_t)(m->stable + (m->key[i] != 0u));
    }
    m->lookedAt = now;
    m->at = 0;
    m->best = m->bestHits = 0;
    m->phase = SID_M_MATCH;
    return QUICK;
  }
  case SID_M_MATCH: {                      // those put aside, then a few slots at a time
    if (!d->scans || d->scanning) return QUICK * 10u;                          // a map wins
    if (!m->at) {
      sidAsideCheck(m, area, room);
      uint32_t n = 1;
      for (uint32_t at = 0; at < m->used; at += sidAside(area, at)->length, n++) {
        const uint32_t hits = sidKeptMatch(sidAside(area, at)->key, sidAside(area, at)->base, mem);
        if (hits > m->bestHits) { m->bestHits = (uint8_t)hits; m->best = (uint8_t)(SID_SLOTS + n); }
      }
    }
    if (m->best <= SID_SLOTS) {            // (one put aside is newer than any in flash)
      for (uint32_t i = 0; i < 4u; i++) {
        const uint32_t s = m->at + i;
        if (!sidUsedSlot(m, s)) continue;
        const SidKept* const k = SID_SLOT(s);
        const uint32_t hits = sidKeptMatch(k->key, k->base, mem);
        if (hits > m->bestHits) { m->bestHits = (uint8_t)hits; m->best = (uint8_t)(s + 1u); }
      }
      m->at = (uint16_t)(m->at + 4u);
      if (m->at < SID_SLOTS) return QUICK;
    }
    m->tries++;
    m->at = 0;
    m->phase = m->best ? SID_M_LOAD : SID_M_PLAY;
    return QUICK;
  }
  case SID_M_LOAD: {
    const SidKept* k = nullptr;
    if (m->best <= SID_SLOTS) k = SID_SLOT(m->best - 1u);
    else {
      sidAsideCheck(m, area, room);
      uint32_t at = 0, n = m->best - SID_SLOTS - 1u;
      while (n && at < m->used) { at += sidAside(area, at)->length; n--; }
      if (at < m->used) k = sidAside(area, at);
    }
    if (!k) { m->phase = SID_M_PLAY; return SLOW; }
    if (!m->at) {
      m->base = k->base;                   // it is this tune, whatever else looked like a player
      m->stable = 0;
      for (uint32_t i = 0; i < SID_BLOCKS; i++) {
        const uint32_t x = k->key[i];
        m->key[i] = x && sidBlock(mem, m->base + i * SID_BLOCK) == x ? x : 0u;
        m->stable = (uint8_t)(m->stable + (m->key[i] != 0u));
      }
      m->drums = k->drums;
    }
    uint32_t at = sizeof(SidKept);         // (they differ in size: from the start each time)
    const uint32_t all = (uint32_t)k->nSounds + k->nInstruments;
    for (uint32_t i = 0; at && i < m->at; i++) at += i < k->nSounds ? 8u + ((const SidKeptSound*)((const uint8_t*)k + at))->n * (uint32_t)sizeof(SidRecord)
                                                                    : 8u + ((const SidKeptInstrument*)((const uint8_t*)k + at))->n * 4u;
    for (uint32_t i = 0; at && i < 2u && m->at < all; i++, m->at++) at = sidLoadOne(l, k, at, m->at >= k->nSounds, now);
    if (at && m->at < all) return QUICK;
    m->known = 1;
    m->loaded = m->best <= SID_SLOTS ? m->best : 0u;
    m->nLoaded++;
    for (uint32_t i = 0; i < SID_SOUNDS; i++) if (l->sounds[i].live) l->sounds[i].dirty = 1;     // (again, with the instruments)
    m->phase = SID_M_PLAY;
    return SLOW;
  }
  case SID_M_ENDED:
    if (!ended) m->phase = SID_M_PLAY;     // only a pause
    return SLOW;
  default: break;
  }
  if (ended) {
    sidPutAside(m, l, area, room, now);
    m->phase = SID_M_ENDED;
    return SLOW;
  }
  if (now - m->lookedAt < SID_LOOK_US) return SLOW;
  m->lookedAt = now;
  if (m->stable < SID_STABLE) {            // no player yet (still unpacking, or the last program's was gone)
    m->startedAt = now;
    m->at = 0;
    m->phase = SID_M_SEEK;
    memset(m->stores, 0, sizeof m->stores);
    return QUICK;
  }
  uint32_t changed = 0;
  for (uint32_t i = 0; i < SID_BLOCKS; i++) changed += m->key[i] && sidBlock(mem, m->base + i * SID_BLOCK) != m->key[i];
  if (changed * 2u > m->stable) {          // another program's music, with no silence between them
    sidPutAside(m, l, area, room, now);
    const uint32_t lock = SID_LOCK();
    for (uint32_t i = 0; i < SID_SOUNDS; i++) l->sounds[i].live = l->sounds[i].dirty = 0;
    for (uint32_t i = 0; i < SID_INSTRUMENTS; i++) l->instruments[i].live = 0;
    sidMuteClear(SID_MUTE_STATE());
    SID_UNLOCK(lock);
    m->phase = SID_M_IDLE;
    return QUICK;
  }
  if (now - m->startedAt < SID_LEARN_US) { // its variables, or it was still being set up
    for (uint32_t i = 0; changed && i < SID_BLOCKS; i++) {
      if (!m->key[i] || sidBlock(mem, m->base + i * SID_BLOCK) == m->key[i]) continue;
      m->key[i] = 0;
      m->stable--;
    }
    if (!m->known && m->tries < 3u) {      // it may have been set up only now
      m->at = 0;
      m->best = m->bestHits = 0;
      m->phase = SID_M_MATCH;
      return QUICK;
    }
  }
  return SLOW;
}

// The C64 is in reset, or will be: is there anything to write?
static bool sidMemoryDue(const SidMemory* m) { return m->used != 0u || m->forget; }
// The slot for one that was put aside: the same tune's, a free one, or the oldest's
static uint32_t sidSlotFor(const SidMemory* m, const SidKept* k) {
  uint32_t free = SID_SLOTS, oldest = 0, seq = ~0u;
  for (uint32_t i = 0; i < SID_SLOTS; i++) {
    if (!sidUsedSlot(m, i)) { if (free == SID_SLOTS) free = i; continue; }
    const SidKept* const f = SID_SLOT(i);
    if (sidKeptSame(f, k)) return i;
    if (f->seq < seq) { seq = f->seq; oldest = i; }
  }
  return free < SID_SLOTS ? free : oldest;
}
// Writes them all. WRITE(slot, data, length): erases and writes a slot, its first page last. WIPE(slot): makes it no tune.
template <typename Write, typename Wipe> static void sidMemoryWrite(SidMemory* m, uint8_t* area, uint32_t room, Write write, Wipe wipe) {
  if (m->forget) {
    for (uint32_t i = 0; i < SID_SLOTS; i++) if (sidUsedSlot(m, i)) wipe(i);
    m->valid[0] = m->valid[1] = 0;
    m->used = 0;
    m->forget = 0;
    return;
  }
  sidAsideCheck(m, area, room);
  for (uint32_t at = 0; at < m->used; at += sidAside(area, at)->length) {
    SidKept* const k = sidAside(area, at);
    const uint32_t slot = sidSlotFor(m, k);
    k->seq = ++m->seq;                     // (not in the sum)
    write(slot, (const uint8_t*)k, k->length);
    if (sidKeptGood(SID_SLOT(slot), SID_SLOT_SIZE)) { m->valid[slot >> 5] |= 1u << (slot & 31u); m->nWritten++; }
    else { m->valid[slot >> 5] &= ~(1u << (slot & 31u)); m->nLost++; }
  }
  m->used = 0;
}
#endif
