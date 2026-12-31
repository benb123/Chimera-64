#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
romcfg.py - build the Pico6510 ROM library as a UF2 file.

The library holds alternative KERNALs, BASICs and cartridges in the RP2350's flash. They are chosen in the
options menu (hold C= at power on) and the choice is saved. Build rom_library.uf2 and drop it onto the
RP2350's BOOTSEL drive like the firmware; it doesn't touch the firmware or the saved options.

Usage:
  python3 romcfg.py roms.toml              build rom_library.uf2 next to roms.toml
  python3 romcfg.py roms.toml --list       only show the library
  python3 romcfg.py --example > roms.toml  write an example config

roms.toml:

  [library]                  # id = { file = "...", type = "...", name = "..." (optional), slot = n (optional) }
  dolphin  = { file = "dolphin_kernal.bin", type = "KERNAL", name = "DOLPHIN DOS" }
  simons   = { file = "simons_basic.bin",   type = "CART16K" }

Types (raw binary images; a 2 byte load address prefix is stripped):
  KERNAL   8KB at $E000          BASIC    8KB at $A000
  CART8K   8KB at $8000          CART16K  16KB at $8000-$BFFF
  ULTIMAX  16KB ($8000 + $E000) or 8KB ($E000 only)
  CRT      a bank switched cartridge: the .crt file itself (CRT_SUPPORTED hardware types, e.g. Final
           Cartridge III, Action Replay). Stored as its banks in order, each ROML 8KB then ROMH 8KB (or ROML
           only), and may span several library slots.
           An EasyFlash one may have df00 = "reu": it starts with the REU at $DF00 in place of its 256 bytes of
           RAM ("ram", the default). F1 in the options menu still changes it.

name is shown in the menu (default: the id, upper case). Slot numbers are kept in roms.manifest.json next to
roms.toml, so a ROM keeps its slot when others are added (a saved menu choice refers to a slot and the ROM's
CRC, so it survives a rebuild).

The flash layout MUST match src/romConfig.h.
"""

import argparse
import json
import os
import struct
import sys
import tomllib
import zlib

# ---- flash layout: keep in step with src/romConfig.h ----
XIP_BASE = 0x10000000
ROMCFG_FLASH_OFFSET = 0x00100000
ROMLIB_FLASH_OFFSET = ROMCFG_FLASH_OFFSET + 0x1000
ROMLIB_SLOT_SIZE = 0xA000   # src/romConfig.h (40KB)
ROMLIB_SLOTS = 250
ROMLIB_HEADER_SIZE = 256
ROMLIB_MAGIC = 0x52343643  # "C64R"
ROMCFG_VERSION = 1
ROM_FLAG_DF00_REU = 1       # RomImageHeader::flags
CRT_EASYFLASH = 32

TYPES = {  # name: (code, allowed lengths)
    "KERNAL": (1, (8192,)),
    "BASIC": (2, (8192,)),
    "CART8K": (3, (8192,)),
    "CART16K": (4, (16384,)),
    "ULTIMAX": (5, (16384, 8192)),
    "CRT": (6, None),
}

# Bank switched cartridges (CRT hardware type: name) the firmware can emulate. Keep in step with the firmware.
CRT_SUPPORTED = {
    1: "Action Replay",
    3: "Final Cartridge III",
    4: "Simons' BASIC",
    32: "EasyFlash",
}
CRT_MAX_IMAGE = 1024 * 1024  # bytes of banks (EasyFlash: 64 x 16KB)

# ---- UF2 ----
UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30
UF2_FLAG_FAMILY_ID = 0x00002000
UF2_FAMILY_ABSOLUTE = 0xE48BFF57  # RP2350: write to the absolute address given, not a program


def uf2_from_regions(regions):
    """regions: list of (flash_offset, bytes); each must be 4KB aligned and a multiple of 4KB long, as the
    boot ROM erases whole 4KB sectors."""
    blocks = []
    for offset, data in regions:
        assert offset % 0x1000 == 0 and len(data) % 0x1000 == 0
        for i in range(0, len(data), 256):
            blocks.append((XIP_BASE + offset + i, data[i:i + 256]))
    out = bytearray()
    for n, (addr, payload) in enumerate(blocks):
        hdr = struct.pack("<IIIIIIII", UF2_MAGIC0, UF2_MAGIC1, UF2_FLAG_FAMILY_ID, addr, 256, n, len(blocks),
                          UF2_FAMILY_ABSOLUTE)
        out += hdr + payload + bytes(476 - 256) + struct.pack("<I", UF2_MAGIC_END)
    return bytes(out)


def fixed_str(s, n):
    b = s.encode("ascii", "replace")[:n - 1]
    return b + bytes(n - len(b))


def die(msg):
    sys.exit(f"romcfg: {msg}")


def parse_crt(d):
    """A .crt file -> (hw_type, exrom, game, stride, banks, image) or raises ValueError.
    image = the banks in order, each ROML (8KB) then ROMH (8KB) when stride is 16384, ROML only when 8192.
    Chips at $A000/$E000 are ROMH; a 16KB chip at $8000 is ROML+ROMH; a 4KB chip is mirrored. Gaps: $FF."""
    if d[:16] != b"C64 CARTRIDGE   ":
        raise ValueError("not a CRT file")
    hdr_len = struct.unpack(">I", d[16:20])[0]
    hw_type = struct.unpack(">H", d[22:24])[0]
    exrom, game = d[24], d[25]
    chips = {}   # (bank, 'L'/'H') -> 8KB
    pos = hdr_len
    while pos + 16 <= len(d):
        if d[pos:pos + 4] != b"CHIP":
            raise ValueError("corrupt CHIP packet")
        pkt_len, _chip_type, bank, load, size = struct.unpack(">IHHHH", d[pos + 4:pos + 16])
        data = d[pos + 16:pos + 16 + size]
        if len(data) != size or pkt_len < 16:
            raise ValueError("truncated CHIP packet")
        if size == 4096:
            data, size = data + data, 8192
        if load == 0x8000 and size == 16384:
            chips[(bank, "L")], chips[(bank, "H")] = data[:8192], data[8192:]
        elif size == 8192 and load == 0x8000:
            chips[(bank, "L")] = data
        elif size == 8192 and load in (0xA000, 0xE000):
            chips[(bank, "H")] = data
        else:
            raise ValueError(f"unexpected CHIP: {size} bytes at ${load:04X}")
        pos += pkt_len
    if not chips:
        raise ValueError("no CHIP packets")
    banks = max(b for b, _ in chips) + 1
    stride = 16384 if any(h == "H" for _, h in chips) or hw_type == 32 else 8192   # EasyFlash: always ROML+ROMH
    if hw_type == 32:   # EasyFlash: trailing empty banks dropped (the firmware reads $FF past the image)
        while banks > 1 and all((b, h) not in chips or chips[(b, h)] == b"\xff" * 8192
                                for b in (banks - 1,) for h in ("L", "H")):
            banks -= 1
        chips = {k: v for k, v in chips.items() if k[0] < banks}
    image = bytearray(b"\xff" * (banks * stride))
    for (b, h), data in chips.items():
        off = b * stride + (8192 if h == "H" else 0)
        image[off:off + 8192] = data
    return hw_type, exrom, game, stride, banks, bytes(image)


def crt_meta(hw_type, exrom, game, stride, banks):
    return struct.pack("<HBBHH", hw_type, exrom, game, banks, stride)


def slots_needed(length):
    return -(-(ROMLIB_HEADER_SIZE + length) // ROMLIB_SLOT_SIZE)


def load_image(base_dir, name, spec):
    """-> (type, image bytes, header extension bytes)"""
    if "file" not in spec or "type" not in spec:
        die(f"library '{name}': needs file and type")
    t = spec["type"].upper()
    if t not in TYPES:
        die(f"library '{name}': unknown type {spec['type']} (one of {', '.join(TYPES)})")
    path = os.path.join(base_dir, spec["file"])
    try:
        data = open(path, "rb").read()
    except OSError as e:
        die(f"library '{name}': {e}")
    if t == "CRT":
        try:
            hw, exrom, game, stride, banks, image = parse_crt(data)
        except (ValueError, struct.error) as e:
            die(f"library '{name}': {spec['file']}: {e}")
        if hw not in CRT_SUPPORTED:
            die(f"library '{name}': CRT hardware type {hw} is not supported (only "
                + ", ".join(f"{k} {v}" for k, v in CRT_SUPPORTED.items()) + ")")
        if len(image) > CRT_MAX_IMAGE:
            die(f"library '{name}': {len(image)} bytes of banks, at most {CRT_MAX_IMAGE}")
        return t, image, crt_meta(hw, exrom, game, stride, banks)
    lengths = TYPES[t][1]
    if len(data) not in lengths and len(data) - 2 in lengths:
        print(f"note: {spec['file']}: stripping 2 byte load address")
        data = data[2:]
    if len(data) not in lengths:
        die(f"library '{name}': {spec['file']} is {len(data)} bytes, a {t} must be "
            + " or ".join(str(n) for n in lengths))
    return t, data, b""


def header_flags(name, spec, meta):
    """RomImageHeader::flags: an EasyFlash cartridge's df00 = "reu"."""
    if "df00" not in spec:
        return 0
    want = str(spec["df00"]).lower()
    if want not in ("ram", "reu"):
        die(f"library '{name}': df00 is \"ram\" or \"reu\", not {spec['df00']!r}")
    if not meta or struct.unpack("<H", meta[:2])[0] != CRT_EASYFLASH:
        die(f"library '{name}': df00 is for EasyFlash cartridges only")
    return ROM_FLAG_DF00_REU if want == "reu" else 0


def assign_slots(library, manifest, sizes):
    """Stable first slots: explicit slot= wins, then the manifest, then the first free run of slots.
    sizes: name -> number of consecutive slots the image needs."""
    slots = {}
    used = set()

    def run(start, name):
        return set(range(start, start + sizes[name]))

    def fits(start, name):
        return 0 <= start and start + sizes[name] <= ROMLIB_SLOTS and not (run(start, name) & used)

    for name, spec in library.items():
        if "slot" in spec:
            s = spec["slot"]
            if not fits(s, name):
                die(f"library '{name}': slot {s} invalid or overlaps another image")
            slots[name] = s
            used.update(run(s, name))
    for name in library:
        if name not in slots and name in manifest and fits(manifest[name], name):
            slots[name] = manifest[name]
            used.update(run(manifest[name], name))
    for name in library:
        if name not in slots:
            free = next((s for s in range(ROMLIB_SLOTS) if fits(s, name)), None)
            if free is None:
                die(f"no room in the library for '{name}' ({sizes[name]} slots; {ROMLIB_SLOTS} in all)")
            slots[name] = free
            used.update(run(free, name))
    return slots


def build(cfg_path, list_only):
    base_dir = os.path.dirname(os.path.abspath(cfg_path))
    with open(cfg_path, "rb") as f:
        cfg = tomllib.load(f)
    library = cfg.get("library", {})
    if not library:
        die("no [library] entries")

    manifest_path = os.path.splitext(cfg_path)[0] + ".manifest.json"
    manifest = {}
    if os.path.exists(manifest_path):
        manifest = json.load(open(manifest_path)).get("slots", {})

    images = {name: load_image(base_dir, name, spec) for name, spec in library.items()}
    flags = {name: header_flags(name, spec, images[name][2]) for name, spec in library.items()}
    sizes = {name: slots_needed(len(img[1])) for name, img in images.items()}
    slots = assign_slots(library, manifest, sizes)
    titles = {name: str(spec.get("name", name)).upper() for name, spec in library.items()}

    print(f"Library ({sum(sizes.values())} of {ROMLIB_SLOTS} slots):")
    for name in sorted(slots, key=slots.get):
        t, data, meta = images[name]
        span = f"{slots[name]:3d}" + (f"-{slots[name] + sizes[name] - 1:<3d}" if sizes[name] > 1 else "    ")
        extra = ""
        if t == "CRT":
            hw, _ex, _ga, banks, stride = struct.unpack("<HBBHH", meta)
            extra = f"  {CRT_SUPPORTED[hw]}, {banks} x {stride // 1024}KB banks"
            if hw == CRT_EASYFLASH:
                extra += ", $DF00: " + ("the REU" if flags[name] & ROM_FLAG_DF00_REU else "256B RAM")
        print(f"  {span} {t:<8} {titles[name]:<31} {len(data):6d} bytes  crc {zlib.crc32(data):08x}{extra}")
    if list_only:
        return

    regions = []
    for name, slot in slots.items():
        t, data, meta = images[name]
        hdr = struct.pack("<IHBBII", ROMLIB_MAGIC, ROMCFG_VERSION, TYPES[t][0], flags[name], len(data), zlib.crc32(data))
        hdr += fixed_str(titles[name], 32)
        hdr += meta.ljust(8, b"\0")     # CRT: hw type, EXROM, GAME, banks, stride (src/romConfig.h)
        hdr += bytes(ROMLIB_HEADER_SIZE - len(hdr))
        body = hdr + data
        body += b"\xff" * (sizes[name] * ROMLIB_SLOT_SIZE - len(body))
        regions.append((ROMLIB_FLASH_OFFSET + slot * ROMLIB_SLOT_SIZE, body))
    lib_path = os.path.join(base_dir, "rom_library.uf2")
    open(lib_path, "wb").write(uf2_from_regions(sorted(regions)))

    json.dump({"slots": slots}, open(manifest_path, "w"), indent=2)
    print(f"Wrote {lib_path}\nSlot manifest: {manifest_path}")


EXAMPLE = """\
# Pico6510 ROM library. Build: python3 romcfg.py roms.toml
# Then drop rom_library.uf2 onto the RP2350 BOOTSEL drive, and choose ROMs in the options menu (hold C=).

[library]
# id = { file = "path relative to this file", type = "KERNAL|BASIC|CART8K|CART16K|ULTIMAX|CRT", name = "..." }
jiffy    = { file = "jiffydos_c64.bin",   type = "KERNAL", name = "JIFFYDOS" }
dolphin  = { file = "dolphin_kernal.bin", type = "KERNAL", name = "DOLPHIN DOS" }
simons   = { file = "simons_basic.bin",   type = "CART16K", name = "SIMONS BASIC" }
fc3      = { file = "final_cartridge_3.crt", type = "CRT", name = "FINAL CARTRIDGE III" }
"""


def main():
    ap = argparse.ArgumentParser(description="Build the Pico6510 ROM library UF2 file.")
    ap.add_argument("config", nargs="?", help="roms.toml")
    ap.add_argument("--list", action="store_true", help="only show the library")
    ap.add_argument("--example", action="store_true", help="print an example roms.toml")
    a = ap.parse_args()
    if a.example:
        print(EXAMPLE, end="")
        return
    if not a.config:
        ap.error("a config file is needed (or --example)")
    build(a.config, a.list)


if __name__ == "__main__":
    main()
