#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
romscan.py - find C64 ROMs and cartridges in a directory tree and build the Pico6510 ROM library UF2.

Wraps romcfg.py: it scans for .crt and .bin files, works out what each one is, writes the images and a
roms.toml, then builds rom_library.uf2 with romcfg.py. Everything found goes into the one library; choose
from it in the options menu (hold C= at power on).

  python3 romscan.py ~/Downloads/C64                 scan and build into ./romsets
  python3 romscan.py ~/Downloads/C64 -o ~/romsets    choose the output directory
  python3 romscan.py ~/Downloads/C64 --dry-run       only show what was found

What is used:
  .crt  standard cartridges (CRT hardware type 0): 8K ($8000), 16K ($8000-$BFFF) and Ultimax ($E000,
        optionally with $8000), converted to raw images. Bank switched carts of a type in
        romcfg.CRT_SUPPORTED (Final Cartridge III, Action Replay) are kept as .crt files (type CRT); other
        bank switched types (Ocean, EasyFlash, ...) are listed as skipped.
  .bin  8KB C64 KERNAL (C64 hardware vectors), 8KB C64 BASIC ("CBMBASIC" + C64 start vectors), and 8KB/16KB
        cartridge dumps ("CBM80" at offset 4). Anything else (drive ROMs, char ROMs, ...) is skipped.
        A 2 byte load address prefix is allowed.
Duplicate images are only used once.

The generated roms.toml can be edited (names, removing entries) and rebuilt with:
  python3 romcfg.py <output>/roms.toml
"""

import argparse
import os
import re
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import romcfg  # noqa: E402



class Rom:
    def __init__(self, path, kind, data, name, image=None):
        # data: what is written to images/ (raw ROM, or the .crt file for CRT); image: what goes into flash.
        self.path, self.kind, self.data, self.name = path, kind, data, name
        self.image = data if image is None else image
        self.crc = zlib.crc32(self.image)
        self.slots = romcfg.slots_needed(len(self.image))


def clean_name(s):
    s = re.sub(r"[_\-\.]+", " ", s)
    s = re.sub(r"[^A-Za-z0-9 +!&]", "", s)
    s = re.sub(r"\s+", " ", s).strip().upper()
    s = s.replace("FINAL CARTRIDGE", "FC").replace("ACTION REPLAY", "AR")   # names are at most 27 characters
    return s[:27] or "ROM"


def strip_load_address(data, sizes):
    if len(data) not in sizes and len(data) - 2 in sizes:
        return data[2:]
    return data


def classify_bin(path):
    raw = open(path, "rb").read()
    data = strip_load_address(raw, (8192, 16384))
    base = clean_name(os.path.splitext(os.path.basename(path))[0])
    if len(data) == 8192:
        if data[4:9] == b"CBM80" or data[4:9] == bytes([0xC3, 0xC2, 0xCD, 0x38, 0x30]):
            return Rom(path, "CART8K", data, base), None
        word = lambda o: data[o] | (data[o + 1] << 8)
        if bytes(b & 0x7F for b in data[4:12]) == b"CBMBASIC":
            # C64 BASIC starts with its cold/warm start vectors $E394/$E37B (VIC-20/PET BASIC don't).
            if word(0) == 0xE394 and word(2) == 0xE37B:
                return Rom(path, "BASIC", data, base), None
            return None, "BASIC for another Commodore machine (not C64)"
        # C64 KERNALs (incl. JiffyDOS, SX-64 and third party) keep the hardware vectors NMI $FE43,
        # RESET $FCE2, IRQ $FF48. VIC-20/PET KERNALs, drive and printer ROMs and char ROMs don't.
        if (word(0x1FFA), word(0x1FFC), word(0x1FFE)) == (0xFE43, 0xFCE2, 0xFF48):
            return Rom(path, "KERNAL", data, base), None
        return None, "8KB but not a C64 KERNAL, BASIC or cartridge (another machine, drive or char ROM?)"
    if len(data) == 16384:
        if data[4:9] == b"CBM80" or data[4:9] == bytes([0xC3, 0xC2, 0xCD, 0x38, 0x30]):
            return Rom(path, "CART16K", data, base), None
        return None, "16KB but no CBM80 cartridge signature (a drive ROM?)"
    return None, f"{len(raw)} bytes: not a KERNAL/BASIC/cartridge size"


def classify_crt(path):
    d = open(path, "rb").read()
    if d[:16] != b"C64 CARTRIDGE   ":
        return None, "not a CRT file"
    hdr_len = struct.unpack(">I", d[16:20])[0]
    hw_type = struct.unpack(">H", d[22:24])[0]
    exrom, game = d[24], d[25]
    name = d[32:64].split(b"\0")[0].decode("ascii", "replace").strip()
    name = clean_name(name) if name else clean_name(os.path.splitext(os.path.basename(path))[0])
    if hw_type != 0:
        if hw_type not in romcfg.CRT_SUPPORTED:
            return None, f"bank switched cartridge (CRT hardware type {hw_type}): not supported"
        try:
            image = romcfg.parse_crt(d)[5]
        except (ValueError, struct.error) as e:
            return None, f"CRT type {hw_type}: {e}"
        if len(image) > romcfg.CRT_MAX_IMAGE:
            return None, f"CRT type {hw_type}: {len(image)} bytes of banks (max {romcfg.CRT_MAX_IMAGE})"
        return Rom(path, "CRT", d, name, image), None

    chips = {}
    pos = hdr_len
    while pos + 16 <= len(d):
        if d[pos:pos + 4] != b"CHIP":
            return None, "corrupt CHIP packet"
        pkt_len, chip_type, bank, load, size = struct.unpack(">IHHHH", d[pos + 4:pos + 16])
        if bank != 0:
            return None, "more than one bank: not supported"
        chips[load] = d[pos + 16:pos + 16 + size]
        pos += pkt_len

    lo, hi_a, hi_e = chips.get(0x8000), chips.get(0xA000), chips.get(0xE000)
    # A single 16KB chip at $8000 covers $8000-$BFFF.
    if lo is not None and len(lo) == 16384:
        lo, hi_a = lo[:8192], lo[8192:]
    if exrom == 1 and game == 0:                      # Ultimax
        if hi_e is None or len(hi_e) != 8192:
            return None, "Ultimax cartridge without an 8KB $E000 ROM"
        if lo is not None and len(lo) == 8192:
            return Rom(path, "ULTIMAX", lo + hi_e, name), None
        return Rom(path, "ULTIMAX", hi_e, name), None
    if exrom == 0 and game == 0:                      # 16K
        if lo is not None and hi_a is not None and len(lo) == 8192 and len(hi_a) == 8192:
            return Rom(path, "CART16K", lo + hi_a, name), None
        return None, "16K cartridge with unexpected chips"
    if exrom == 0 and game == 1:                      # 8K
        if lo is not None and len(lo) == 8192:
            return Rom(path, "CART8K", lo, name), None
        if lo is not None and len(lo) == 4096:        # 4KB carts: mirror into 8KB
            return Rom(path, "CART8K", lo + lo, name), None
        return None, "8K cartridge with unexpected chips"
    return None, "cartridge with no ROM mapped (EXROM=1 GAME=1)"


def scan(root):
    found, skipped, seen = [], [], {}
    for dirpath, _, files in os.walk(root):
        for fn in sorted(files):
            ext = os.path.splitext(fn)[1].lower()
            if ext not in (".crt", ".bin", ".rom"):
                continue
            path = os.path.join(dirpath, fn)
            try:
                rom, why = classify_crt(path) if ext == ".crt" else classify_bin(path)
            except (OSError, struct.error, IndexError) as e:
                rom, why = None, f"unreadable ({e})"
            if rom is None:
                skipped.append((path, why))
            elif rom.crc in seen:
                # Keep the more descriptive copy: a .crt/.bin over a .rom, then the longer file name.
                old = seen[rom.crc]
                rank = lambda r: (not r.path.lower().endswith(".rom"), len(os.path.basename(r.path)))
                if rank(rom) > rank(old):
                    found[found.index(old)] = rom
                    seen[rom.crc] = rom
                    old, rom = rom, old
                skipped.append((rom.path, f"duplicate of {os.path.basename(old.path)}"))
            else:
                seen[rom.crc] = rom
                found.append(rom)
    # Several ROMs with the same name (e.g. every FC3 version is "FINAL CARTRIDGE 3" inside): use file names.
    by_name = {}
    for r in found:
        by_name.setdefault(r.name, []).append(r)
    for same in by_name.values():
        if len(same) > 1:
            for r in same:
                r.name = clean_name(os.path.splitext(os.path.basename(r.path))[0])
    order = {"KERNAL": 0, "BASIC": 1, "CART8K": 2, "CART16K": 2, "ULTIMAX": 2, "CRT": 2}
    found.sort(key=lambda r: (order[r.kind], r.name))
    return found, skipped


def toml_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def write_library(out_dir, roms, dry_run):
    lines, used_ids = ["[library]"], set()
    for r in roms:
        base = re.sub(r"[^a-z0-9]+", "_", r.name.lower()).strip("_") or "rom"
        ident, n = base, 2
        while ident in used_ids:
            ident, n = f"{base}_{n}", n + 1
        used_ids.add(ident)
        r.ident, r.file = ident, f"images/{ident}.{'crt' if r.kind == 'CRT' else 'bin'}"
        lines.append(f"{ident} = {{ file = {toml_str(r.file)}, type = \"{r.kind}\", name = {toml_str(r.name)}, "
                     f"source = {toml_str(os.path.abspath(r.path))} }}"
                     f"   # {os.path.basename(r.path)}")
    if dry_run:
        for r in roms:
            print(f"  {r.kind:<8} {r.name:<27} {os.path.basename(r.path)}")
        return
    os.makedirs(os.path.join(out_dir, "images"), exist_ok=True)
    for r in roms:
        open(os.path.join(out_dir, r.file), "wb").write(r.data)
    toml_path = os.path.join(out_dir, "roms.toml")
    with open(toml_path, "w") as f:
        f.write("# Generated by romscan.py - edit and rebuild with: python3 romcfg.py roms.toml\n")
        f.write("\n".join(lines) + "\n")
    print()
    romcfg.build(toml_path, False)


def main():
    ap = argparse.ArgumentParser(description="Scan for C64 ROMs/cartridges and build Pico6510 ROM set UF2s.")
    ap.add_argument("directory", help="directory to scan (recursively)")
    ap.add_argument("-o", "--output", default="romsets", help="output directory (default ./romsets)")
    ap.add_argument("--dry-run", action="store_true", help="only list what would be built")
    a = ap.parse_args()

    roms, skipped = scan(os.path.expanduser(a.directory))
    if skipped:
        print("Skipped:")
        for path, why in skipped:
            print(f"  {os.path.relpath(path, os.path.expanduser(a.directory))}: {why}")
    if not roms:
        sys.exit("romscan: no usable ROMs or cartridges found")
    print(f"\nFound {len(roms)} usable: "
          + ", ".join(f"{sum(r.kind == k for r in roms)} {k}" for k in ("KERNAL", "BASIC", "CART8K", "CART16K",
                                                                         "ULTIMAX", "CRT") if any(r.kind == k for r in roms)))

    slots = sum(r.slots for r in roms)
    if slots > romcfg.ROMLIB_SLOTS:
        sys.exit(f"romscan: {slots} library slots needed, {romcfg.ROMLIB_SLOTS} available: remove some ROMs")
    out = os.path.expanduser(a.output)
    write_library(out, roms, a.dry_run)
    if not a.dry_run:
        print(f"\nUpload: hold BOOTSEL, then drop {os.path.join(out, 'rom_library.uf2')} onto the RP2350 drive.")


if __name__ == "__main__":
    main()
