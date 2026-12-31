#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The board's drum maps, from the reviewed ones in tools/sidmaps. The firmware's build packs them in with the firmware
(src/CMakeLists.txt), so a board has them already. This is for trying new ones without a new firmware: a UF2 of their own.

  tools/sidmapc.py                write tools/sidmaps/sid_drums.uf2 (copy it to the board's RP2350 drive, as a firmware)
  tools/sidmapc.py --upload       and send it: over the debug probe if OpenOCD runs, else over USB. The board resets.
  tools/sidmapc.py --image FILE   only the bytes that go in the flash (-: to standard output; tests/test_siddrums.cpp)

Their place in flash is src/romConfig.h's SIDMAPS_FLASH_OFFSET, their layout src/midi/sidMaps.h.
A hash that two tunes have (a composer's player) is left out of both, as tools/sidtune.py does.
"""
import argparse
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import sidtune  # noqa: E402

OUT = os.path.join(HERE, 'sidmaps/sid_drums.uf2')
TUNES, HASHES, DRUMS, VOLUMES, SAMPLES, VALUES, NOTES, WINDOW = 16, 2048, 8, 8, 8, 4, 8, 12       # sidDrums.h's room
MAGIC, VERSION, TUNE_SIZE, ANY_GAP = b'C64D', 4, 272, 0xFF                                       # sidMaps.h, sidDrums.h
CHECKS = {None: 0, 'fhi': 1, 'voice': 2}


def pad(x, n, name):
    if len(x) > n:
        sys.exit('%s: %d, room for %d' % (name, len(x), n))
    return bytes(list(x) + [0] * (n - len(x)))


def tune(n, m):
    """A SidTuneMap."""
    vol = sorted((m['volume'] or {}).items(), key=lambda kv: '/' not in kv[0])           # those with a gap first
    smp = m.get('samples') or []
    for x in smp:
        if len(x['window']) != WINDOW or len(set(x['window'])) < 4 or sum(x['window'] == y['window'] for y in smp) != 1:
            sys.exit('%s: a sample\'s window is %d values, 4 of them different, its own' % (n, WINDOW))
    pitched = lambda d: d.get('by_start') or d['by_pitch'] or {}
    notes = {x['note'] for x in smp} | {d['note'] for d in m['drums']} | {x for d in m['drums'] for x in pitched(d).values()} | {v for _, v in vol}
    if len(m['drums']) > DRUMS or len(vol) > VOLUMES or len(smp) > SAMPLES or len(notes) > NOTES or len(n) > 23:
        sys.exit('%s: too many drums, notes or letters' % n)
    drums = b''
    for d in m['drums']:
        w, e = d['signature'].split('/')
        if d.get('by_start'):                    # sidStart(): both bytes in one
            p = sorted((int(k[:2], 16) ^ int(k[2:], 16), v) for k, v in d['by_start'].items())
            if len({k for k, _ in p}) != len(p):
                sys.exit('%s %s: two start pitches are the same in 8 bits' % (n, d['signature']))
        else:
            p = sorted((int(k), v) for k, v in (d['by_pitch'] or {}).items())
        drums += bytes([int(w, 16), int(e[:2], 16), int(e[2:], 16), CHECKS[d['check']] | (0x80 if d['layered'] else 0) | (0x40 if d.get('by_start') else 0) | (0x20 if d.get('with_beat') else 0), len(d['values'] or [])])
        drums += pad(d['values'] or [], VALUES, n) + bytes([d['note'], len(p)])
        drums += pad([k for k, _ in p], VALUES, n) + pad([v for _, v in p], VALUES, n)
    volumes = b''.join(bytes([int(k.split('/')[0]), int(k.split('/')[1]) if '/' in k else ANY_GAP, v]) for k, v in vol)
    samples = b''.join(struct.pack('<IHBx', int(x['window'][4:], 16), int(x['window'][:4], 16), x['note']) for x in smp)
    out = struct.pack('<24sHBBB152s24s3x64s', n.replace('_', ' ').encode('ascii'), len(m['own']), len(m['drums']), len(vol), len(smp),
                      drums, volumes, samples)
    assert len(out) == TUNE_SIZE
    return out


def make():
    """(the bytes for the flash, how many tunes, how many hashes)"""
    maps = sidtune.load_maps()
    names = sorted(maps)
    index = sorted((h, i) for i, n in enumerate(names) for h in maps[n]['own'])
    if len(names) > TUNES or len(index) > HASHES:
        sys.exit('%d tunes, %d hashes: room for %d, %d' % (len(names), len(index), TUNES, HASHES))
    body = b''.join(tune(n, maps[n]) for n in names)
    body += struct.pack('<%dI' % len(index), *(h for h, _ in index)) + bytes(t for _, t in index)
    head = struct.pack('<4sHHIIHH12x', MAGIC, VERSION, TUNE_SIZE, len(body), zlib.crc32(body), len(names), len(index))
    return head + body, len(names), len(index)


def upload(image, uf2):
    """Over the debug probe (OpenOCD), else as the RP2350's drive."""
    import romupload
    if not romupload.probe_running():
        print('OpenOCD not running: uploading over USB (BOOTSEL)')
        return romupload.send_uf2(uf2)
    binary = os.path.splitext(uf2)[0] + '.bin'
    with open(binary, 'wb') as f:
        f.write(image)
    try:
        out = romupload.c64term.openocd('program {%s} 0x%x verify reset' % (binary, romupload.SIDMAPS_BASE), 90)
    finally:
        os.unlink(binary)
    if 'Verified OK' not in (out or ''):
        raise romupload.UploadError('SWD programming failed:\n%s' % out)
    print('Programmed and verified; the board was reset')


def main():
    ap = argparse.ArgumentParser(description='The SID drums\' maps for the board.')
    ap.add_argument('--upload', action='store_true', help='send them to the board')
    ap.add_argument('--image', metavar='FILE', help='only write the bytes that go in the flash (-: standard output)')
    a = ap.parse_args()
    image, tunes, hashes = make()
    if a.image == '-':
        sys.stdout.buffer.write(image)
        return
    if a.image:
        with open(a.image, 'wb') as f:
            f.write(image)
        return
    import romupload                                     # (not for --image: the firmware's build runs that)
    size = len(image)
    image += b'\xff' * (-size % 4096)                    # (the boot ROM erases whole sectors)
    romupload.full_uf2(image, OUT, romupload.SIDMAPS_BASE)
    print('%s: %d tunes (room for %d), %d hashes (%d), %d bytes' % (os.path.relpath(OUT), tunes, TUNES, hashes, HASHES, size))
    if a.upload:
        try:
            upload(image, OUT)
        except romupload.UploadError as e:
            sys.exit(str(e))


if __name__ == '__main__':
    main()
