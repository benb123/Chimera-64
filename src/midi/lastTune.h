// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef LAST_TUNE_H_
#define LAST_TUNE_H_
// What the SID drums made of the last tune, for the options menu's page: "Last tune: Wizball". Opening the menu restarts the board,
// so it is one number in a POWMAN scratch register, which keeps its value until the power goes. Plain code, also for the host test.
#include <stdio.h>
#include "sidMaps.h"

#define LAST_TUNE_SCRATCH 3                // POWMAN's (0: the menu's marker, 1: the boot stage, 2: diag.h)
#define LAST_TUNE_US 3000000u              // shorter: a jingle, an effect. (A tune with a map counts at once)
#define LAST_TUNE_MAGIC 0xA7000000u        // then the kind (4 bits), the maps' CRC (12: another file, other numbers), a number (8)
enum { LAST_NONE = 0, LAST_MAP, LAST_LEARNED, LAST_LEARNING, LAST_NOT_KEPT, LAST_NO_DRUMS, LAST_UNKNOWN };   // number: tune; drums; seconds

static inline uint32_t lastTuneIs(uint32_t kind, uint32_t crc, uint32_t n) { return LAST_TUNE_MAGIC | kind << 20 | (crc & 0xFFFu) << 8 | (n < 255u ? n : 255u); }
// What it is now, or 0: nothing to say. SINCE: when the music began.
static uint32_t lastTuneNow(const SidDrums* d, const SidLearn* l, const SidMemory* m, uint32_t since, uint32_t crc, uint32_t now) {
  if (!d->busy) return 0;
  const uint32_t tune = d->tune, played = now - since;
  if (tune < d->nTunes) return lastTuneIs(LAST_MAP, crc, tune);
  if (played < LAST_TUNE_US) return 0;
  if (!l->on) return lastTuneIs(LAST_UNKNOWN, crc, 0);
  uint32_t drums = 0;
  for (uint32_t i = 0; i < SID_SOUNDS; i++) drums += l->sounds[i].live && l->sounds[i].note;
  const bool keeps = m->stable >= SID_STABLE;                                  // its player was found: sidPutAside()
  const uint32_t learning = keeps ? now - m->startedAt : played;
  if (!(keeps && m->known) && learning < SID_LEARN_US) return lastTuneIs(LAST_LEARNING, crc, learning / 1000000u);
  return !drums ? lastTuneIs(LAST_NO_DRUMS, crc, 0) : lastTuneIs(keeps ? LAST_LEARNED : LAST_NOT_KEPT, crc, drums);
}
// In words, for the menu (37 characters at most). MAPS: the maps in flash
static void lastTuneText(char* t, size_t size, uint32_t v, const uint8_t* maps) {
  const uint32_t n = v & 0xFFu, kind = (v & 0xFF000000u) == LAST_TUNE_MAGIC ? v >> 20 & 15u : (uint32_t)LAST_NONE;
  SidMapsHeader h;
  memcpy(&h, maps, sizeof h);
  switch (kind) {
  case LAST_MAP:
    if (h.magic == SIDMAPS_MAGIC && h.tuneSize == sizeof(SidTuneMap) && n < h.nTunes && (h.crc32 & 0xFFFu) == (v >> 8 & 0xFFFu))
      snprintf(t, size, "Last tune: %.23s", (const char*)maps + sizeof h + n * sizeof(SidTuneMap));
    else snprintf(t, size, "Last tune: a known one");
    break;
  case LAST_LEARNED: snprintf(t, size, "Last tune: learned, %lu drum%s", (unsigned long)n, n == 1u ? "" : "s"); break;
  case LAST_LEARNING: snprintf(t, size, "Last tune: learning, %lus of %us", (unsigned long)n, (unsigned)(SID_LEARN_US / 1000000u)); break;
  case LAST_NOT_KEPT: snprintf(t, size, "Last tune: %lu drum%s, can't be kept", (unsigned long)n, n == 1u ? "" : "s"); break;
  case LAST_NO_DRUMS: snprintf(t, size, "Last tune: no drums found"); break;
  case LAST_UNKNOWN: snprintf(t, size, "Last tune: unknown, not learned"); break;
  default: snprintf(t, size, "Last tune: none since power on"); break;
  }
}
#endif
