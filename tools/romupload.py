# SPDX-License-Identifier: GPL-3.0-or-later
"""
romupload.py - build the ROM library (romcfg.py) and upload it to the board: over SWD (the debug probe, OpenOCD on
port 4444) or over USB (the RP2350's BOOTSEL drive). Used by update-chimerac.py and rom-library.py.

The library's place in flash MUST match src/romConfig.h (as romcfg.py's does).
"""

import base64
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import c64term  # noqa: E402  (openocd(), mounted_rp2350())

ROMLIB_BASE = 0x10000000 + 0x00101000   # ROMLIB_FLASH_OFFSET, in XIP flash
ROMLIB_SLOT_SIZE = 0xA000   # src/romConfig.h (40KB)
ROMLIB_HEADER_SIZE = 256
ROMLIB_SLOTS = 250
ROMLIB_SIZE = ROMLIB_SLOTS * ROMLIB_SLOT_SIZE
SIDMAPS_BASE = ROMLIB_BASE + ROMLIB_SIZE   # the SID drums' maps (sidmapc.py): SIDMAPS_FLASH_OFFSET

UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30
UF2_FLAG_FAMILY_ID = 0x00002000
UF2_FAMILY_ABSOLUTE = 0xE48BFF57


class UploadError(Exception):
    pass


def find_python():
    """A Python with tomllib (3.11+) for romcfg.py, or None."""
    for exe in ('python3.13', 'python3.12', 'python3.11', 'python3', sys.executable):
        path = shutil.which(exe) or (exe if os.path.isabs(exe) else None)
        if path and subprocess.run([path, '-c', 'import tomllib'], capture_output=True).returncode == 0:
            return path
    return None


def build(toml):
    """romcfg.py on TOML: writes rom_library.uf2 and roms.manifest.json next to it. Returns (ok, output)."""
    py = find_python()
    if not py:
        return False, 'No Python 3.11+ (tomllib) for romcfg.py: brew install python@3.13'
    r = subprocess.run([py, os.path.join(HERE, 'romcfg.py'), toml], capture_output=True, text=True)
    return r.returncode == 0, r.stdout + r.stderr


def convert(src):
    """SRC (a .bin / .rom / .crt on the PC) read as romscan.py reads it: (type, the bytes images/ keeps: the ROM, or
    the .crt file itself for a bank switched CRT). In a Python 3.11+ (romscan imports romcfg: tomllib)."""
    py = find_python()
    if not py:
        raise UploadError('No Python 3.11+ (tomllib) for romscan.py: brew install python@3.13')
    code = ('import base64, json, sys; sys.path.insert(0, %r); import romscan; p = sys.argv[1]; '
            'r, why = (romscan.classify_crt if p.lower().endswith(".crt") else romscan.classify_bin)(p); '
            'print(json.dumps({"why": why} if r is None else '
            '{"kind": r.kind, "data": base64.b64encode(r.data).decode()}))') % HERE
    r = subprocess.run([py, '-c', code, src], capture_output=True, text=True)
    if r.returncode:
        raise UploadError('%s: %s' % (src, (r.stderr.strip().splitlines() or ['romscan.py failed'])[-1]))
    out = json.loads(r.stdout)
    if 'why' in out:
        raise UploadError('%s: %s' % (src, out['why']))
    return out['kind'], base64.b64decode(out['data'])


def probe_running():
    """OpenOCD answering on its telnet port (the debug probe connected)."""
    return c64term.openocd('version', 5) is not None


def uf2_blocks(uf2):
    """{flash address: data} of a UF2's blocks."""
    data = open(uf2, 'rb').read()
    blocks = {}
    for i in range(0, len(data), 512):
        m0, m1, _flags, addr, size = struct.unpack_from('<IIIII', data, i)
        if m0 != UF2_MAGIC0 or m1 != UF2_MAGIC1:
            raise UploadError('%s: not a UF2 (block %d)' % (uf2, i // 512))
        blocks[addr] = data[i + 32:i + 32 + size]
    return blocks


def library_image(uf2):
    """The library's flash as one image: the UF2's slots, and 0xFF (erased: no entry) in the slots it doesn't
    write. Empty slots must be erased, or an image taken out of the library would still be listed by the board."""
    image = bytearray(b'\xff' * ROMLIB_SIZE)
    hi = 0
    for a, b in uf2_blocks(uf2).items():
        if a < ROMLIB_BASE or a + len(b) > ROMLIB_BASE + ROMLIB_SIZE:
            raise UploadError('%s: a block at 0x%08X is outside the library (src/romConfig.h changed?)' % (uf2, a))
        image[a - ROMLIB_BASE:a - ROMLIB_BASE + len(b)] = b
        hi = max(hi, a - ROMLIB_BASE + len(b))
    return image, hi


def full_uf2(image, out, base=ROMLIB_BASE):
    """A UF2 writing all of IMAGE at BASE, the library's place (so the boot ROM erases the empty slots too)."""
    n = len(image) // 256
    with open(out, 'wb') as f:
        for i in range(n):
            hdr = struct.pack('<IIIIIIII', UF2_MAGIC0, UF2_MAGIC1, UF2_FLAG_FAMILY_ID, base + i * 256, 256, i,
                              n, UF2_FAMILY_ABSOLUTE)
            f.write(hdr + bytes(image[i * 256:(i + 1) * 256]) + bytes(476 - 256) + struct.pack('<I', UF2_MAGIC_END))


def read_flash(addr, n):
    """N bytes of flash at ADDR over SWD (memory reads: the cores keep running), or None."""
    out = c64term.openocd('read_memory 0x%x 8 %d' % (addr, n), 60)
    vals = [int(t, 16) for t in re.findall(r'\b0x([0-9a-fA-F]{1,2})\b', out or '')]
    return bytes(vals[-n:]) if len(vals) >= n else None


def slot_image_address(slot):
    return ROMLIB_BASE + slot * ROMLIB_SLOT_SIZE + ROMLIB_HEADER_SIZE


def upload_swd(uf2, log=print):
    """Program the library over SWD: erase the whole library region (empty slots must be erased), program the used
    part with verify, then reset the board."""
    image, hi = library_image(uf2)
    hi = (hi + 0xFFF) & ~0xFFF
    binary = os.path.splitext(uf2)[0] + '.bin'
    open(binary, 'wb').write(image[:hi])
    log('Erasing the library region (%d KB) over SWD...' % (ROMLIB_SIZE // 1024))
    out = c64term.openocd('reset halt; flash erase_address 0x%x 0x%x' % (ROMLIB_BASE, ROMLIB_SIZE), 600)
    if out is None:
        raise UploadError('OpenOCD is not running (port 4444)')
    if 'erased address' not in out:
        raise UploadError('SWD erase failed:\n%s' % out)
    log('Programming %d bytes at 0x%08X with verify (a few minutes)...' % (hi, ROMLIB_BASE))
    out = c64term.openocd('program %s 0x%x verify reset' % (binary, ROMLIB_BASE), 900)
    if out is None or 'Verified OK' not in out:
        raise UploadError('SWD programming failed:\n%s' % out)
    log('Programmed and verified; the board was reset')


def upload_usb(uf2, log=print):
    """Copy the library to the RP2350's BOOTSEL drive. The UF2 sent covers the whole library region, so the empty slots
    are erased too."""
    image, _hi = library_image(uf2)
    uf2 = os.path.join(tempfile.mkdtemp(), 'rom_library_full.uf2')
    full_uf2(image, uf2)
    send_uf2(uf2, log)


def send_uf2(uf2, log=print):
    """Copy a UF2 to the RP2350's BOOTSEL drive: one already mounted, else via c64term.py (!bootsel)."""
    vol = c64term.mounted_rp2350()
    if vol:
        data = open(uf2, 'rb').read()
        with open(os.path.join(vol, os.path.basename(uf2)), 'wb') as f:
            f.write(data)
        log('Copied %s (%d bytes) to %s' % (os.path.basename(uf2), len(data), vol))
        return
    log('Asking the board for its BOOTSEL drive (c64term.py flash --bootsel)...')
    r = subprocess.run([sys.executable, os.path.join(HERE, 'c64term.py'), 'flash', '--bootsel', uf2],
                       capture_output=True, text=True)
    log((r.stdout + r.stderr).strip())
    if r.returncode != 0:
        raise UploadError('No BOOTSEL drive: connect the board\'s own USB, or hold BOOTSEL and press RESET')
