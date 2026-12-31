#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Which tune is in the C64's memory? (SID_ANALYSER.md, Finding the tune)

  tools/sidtune.py TUNE.sid ...      put each tune's fingerprint in its map (tools/sidmaps/TUNE.map.json)

A fingerprint is the rolling hashes of the tune file's data that the hash itself selects, about 1 in 32: the same data is
selected wherever a game has it in memory. src/sidCapture.cpp (!sid scan) does the same to the C64's RAM: keep them alike.
A big file (Turbo Outrun: its samples) gives more than the board has room for: it keeps MOST, those with the lowest values.
Hashes that two of the tunes have (a composer's player) are left out of both.
"""
import json
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
MAPS = os.path.join(HERE, 'sidmaps')
WINDOW, PRIME, M = 32, 0x01000193, 0xFFFFFFFF
OUT = pow(PRIME, WINDOW, 1 << 32)
MOST = 320
LEAST, SHARE, CLEAR = 20, 0.3, 4       # a match: this many hashes, this part of the fingerprint, this many times the next tune's


def hashes(b):
    """{hash: offset of its window} of the windows selected: 5 bits of the hash 0, and 8 different bytes in it."""
    h, o = 0, {}
    for i, c in enumerate(b):
        h = (h * PRIME + c + 1) & M
        if i >= WINDOW:
            h = (h - (b[i - WINDOW] + 1) * OUT) & M
        if i >= WINDOW - 1 and not (h * 0x9E3779B1 & M) >> 16 & 31 and len(set(b[i - WINDOW + 1:i + 1])) >= 8:
            o.setdefault(h, i - WINDOW + 1)
    return o


def load_maps():
    m = {f[:-9]: json.load(open(os.path.join(MAPS, f))) for f in sorted(os.listdir(MAPS)) if f.endswith('.map.json')}
    seen = {}
    for v in m.values():
        for h in v.get('fingerprint', []):
            seen[h] = seen.get(h, 0) + 1
    for v in m.values():
        v['own'] = {int(h, 16) for h in v.get('fingerprint', []) if seen[h] == 1}
    return m


def find(maps, found):
    """The tune whose fingerprint is in FOUND (a set of hashes), or None; and every tune's count, most first."""
    n = sorted(((len(v['own'] & found), len(v['own']), k) for k, v in maps.items()), reverse=True)
    best, of, name = n[0]
    ok = best >= LEAST and best >= SHARE * of and (len(n) == 1 or best >= CLEAR * n[1][0])
    return (name if ok else None), n


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for path in sys.argv[1:]:
        d = open(path, 'rb').read()
        off, load = struct.unpack('>HH', d[6:10])
        body = d[off:] if load else d[off + 2:]
        name = os.path.basename(path)[:-4]
        f = os.path.join(MAPS, name + '.map.json')
        m = json.load(open(f))
        m['fingerprint'] = ['%08X' % h for h in sorted(hashes(body))[:MOST]]
        text = json.dumps({k: v for k, v in m.items() if k != 'fingerprint'}, indent=1)
        open(f, 'w').write(text[:-2] + ',\n "fingerprint": [\n  ' + ',\n  '.join(
            ', '.join('"%s"' % h for h in m['fingerprint'][i:i + 10]) for i in range(0, len(m['fingerprint']), 10)) + '\n ]\n}\n')
        print(name, len(m['fingerprint']), 'hashes')


if __name__ == '__main__':
    main()
