// SPDX-License-Identifier: GPL-3.0-or-later
// The SID drums' maps in flash, after the ROM library (romConfig.h: SIDMAPS_FLASH_OFFSET). tools/sidmapc.py makes them from
// tools/sidmaps, and the firmware's build puts them in its UF2 (sidMapsData.S). Or alone in a UF2 of their own, to try new ones.
//
//   SidMapsHeader, SidTuneMap[nTunes], uint32_t hash[nHashes] (sorted), uint8_t hashTune[nHashes]
//
// Little endian. Another layout of any of these: another SIDMAPS_VERSION, here and in sidmapc.py.
// Also for the host test (tests/test_siddrums.cpp), with what sidmapc.py makes.
#ifndef SID_MAPS_H_
#define SID_MAPS_H_

#include <stddef.h>
#include <string.h>
#include "sidDrums.h"

#define SIDMAPS_MAGIC 0x44343643u          // "C64D"
#define SIDMAPS_VERSION 4u                 // 1: without SID_CHECK_LAYERED, 2: SID_CHECK_START, 3: SID_CHECK_BEAT

struct SidMapsHeader {
  uint32_t magic;
  uint16_t version, tuneSize;
  uint32_t length, crc32;                  // of what follows (zlib's CRC-32)
  uint16_t nTunes, nHashes;
  uint32_t reserved[3];
};
static_assert(sizeof(SidMapsHeader) == 32, "the maps' layout");
static_assert(sizeof(SidDrumMap) == 19 && sizeof(SidVolumeMap) == 3 && sizeof(SidSampleMap) == 8 && sizeof(SidTuneMap) == 272 &&
              offsetof(SidTuneMap, hashes) == 24 && offsetof(SidTuneMap, drums) == 29 && offsetof(SidTuneMap, volumes) == 181 &&
              offsetof(SidTuneMap, samples) == 208, "the maps' layout");

// Copies the maps at FLASH to S. Returns nullptr, or why there are none (S then has no tunes: it still learns).
static const char* sidMapsLoad(SidDrums* s, const uint8_t* flash, uint32_t (*crc)(const uint8_t*, uint32_t)) {
  SidMapsHeader h;
  s->nTunes = s->nHashes = 0;
  memcpy(&h, flash, sizeof h);
  if (h.magic != SIDMAPS_MAGIC) return "not in flash";
  if (h.version < 1u || h.version > SIDMAPS_VERSION || h.tuneSize != sizeof(SidTuneMap)) return "made for another firmware version";
  if (h.nTunes > SID_TUNES_MAX || h.nHashes > SID_HASHES_MAX) return "more tunes than this firmware has room for";
  const uint8_t* const tunes = flash + sizeof h;
  const uint8_t* const hash = tunes + h.nTunes * sizeof(SidTuneMap);
  const uint8_t* const hashTune = hash + h.nHashes * 4u;
  const uint32_t length = (uint32_t)(hashTune + h.nHashes - tunes);
  if (h.length != length || crc(tunes, length) != h.crc32) return "damaged";
  memcpy(s->tunes, tunes, h.nTunes * sizeof(SidTuneMap));
  memcpy(s->hash, hash, h.nHashes * 4u);
  memcpy(s->hashTune, hashTune, h.nHashes);
  bool ok = true;                          // (what the code indexes with: right CRC, but a wrong tool)
  for (uint32_t i = 0; i < h.nTunes; i++) {
    const SidTuneMap& m = s->tunes[i];
    ok = ok && !m.name[sizeof m.name - 1] && m.nDrums <= 8u && m.nVolumes <= 8u && m.nSamples <= 8u;
    for (uint32_t d = 0; ok && d < m.nDrums; d++) {
      ok = m.drums[d].nValues <= 4u && m.drums[d].nPitches <= 4u;
      if (h.version == 1u) s->tunes[i].drums[d].check |= SID_CHECK_LAYERED;    // (not known: no note may go with its drum)
    }
  }
  for (uint32_t i = 0; i < h.nHashes; i++) ok = ok && s->hashTune[i] < h.nTunes;
  if (!ok) return "damaged";
  s->nTunes = h.nTunes;
  s->nHashes = h.nHashes;
  return nullptr;
}

#endif
