#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes Chimera-VT's tables: font.inc, the 4x8 font in CP437's order; wide.inc, where the 40 columns' characters come from;
vdc.inc, the Chimera-64's 80 columns' ones; unicode.inc, Unicode to CP437.

  python3 gentables.py          write them
  python3 gentables.py show     print the font as text, to look at it
"""
import sys
import unicodedata

# ASCII 32-127: 8 rows, one octal digit each (3 pixels; the 4th is the gap). Capitals rows 0-5, descenders 6-7.
ASCII = """
00000000 22220200 55000000 05757500 23623620 51224500 25265300 22000000
12222100 42222400 05272500 00272000 00000224 00070000 00000200 11224400
25755200 26222700 61124700 61211600 13571100 74611600 34655200 71122200
25255200 25531600 00200200 00200224 01242100 00707000 04212400 61120200
25774300 25575500 65655600 34444300 65555600 74644700 74644400 34455300
55755500 72222700 11115200 55655500 44444700 57755500 65555500 25555200
65564400 25556300 65565500 34211600 72222200 55555700 55555200 55577500
55225500 55522200 71224700 64444600 44221100 31111300 25000000 00000070
42000000 00635700 44655600 00344300 11355300 00274300 12272200 00355316
44655500 20622700 10311152 44566500 62222300 00775500 00655500 00255200
00655644 00355311 00564400 00363600 22722100 00555300 00555200 00557700
00522500 00555316 00724700 32622300 22222220 62322600 00036000 02575700
""".split()
assert len(ASCII) == 96

# All 4 pixels: one hex digit a row
HEX = {1: "6FBF9600", 2: "6FBF9600", 3: "0AEE4000", 4: "04EE4000", 5: "4EE4E000", 6: "4EEE4E00", 7: "00660000",
       9: "06996000", 13: "64448C00", 14: "7555DC00", 15: "A4E4A000", 16: "08CEC800", 17: "026E6200", 18: "4E444E40",
       20: "7DD55500", 24: "04E44400", 25: "0444E400", 26: "042F2400", 27: "024F4200", 29: "00AEA000",
       30: "044EE000", 31: "0EE44000",
       0xAE: "005AA500", 0xAF: "00A55A00", 0xB0: "80208020", 0xB1: "A5A5A5A5", 0xB2: "7FDF7FDF",
       0xDB: "FFFFFFFF", 0xDC: "0000FFFF", 0xDD: "CCCCCCCC", 0xDE: "33333333", 0xDF: "FFFF0000",
       0xF1: "04E40E00", 0xF6: "040E0400", 0xF8: "4A400000", 0xF9: "00440000", 0xFA: "00040000", 0xFB: "332AA400",
       0xFE: "00EEEE00", 0xFF: "00000000"}

# Box drawing: up, down, left, right; 1 single, 2 double
BOX = {0xB3: "1100", 0xB4: "1110", 0xB5: "1120", 0xB6: "2210", 0xB7: "0210", 0xB8: "0120", 0xB9: "2220", 0xBA: "2200",
       0xBB: "0220", 0xBC: "2020", 0xBD: "2010", 0xBE: "1020", 0xBF: "0110", 0xC0: "1001", 0xC1: "1011", 0xC2: "0111",
       0xC3: "1101", 0xC4: "0011", 0xC5: "1111", 0xC6: "1102", 0xC7: "2201", 0xC8: "2002", 0xC9: "0202", 0xCA: "2022",
       0xCB: "0222", 0xCC: "2202", 0xCD: "0022", 0xCE: "2222", 0xCF: "1022", 0xD0: "2011", 0xD1: "0122", 0xD2: "0211",
       0xD3: "2001", 0xD4: "1002", 0xD5: "0102", 0xD6: "0201", 0xD7: "2211", 0xD8: "1122", 0xD9: "1010", 0xDA: "0101"}

# The accented letters and others: the nearest ASCII one
LIKE = dict(zip(range(0x80, 0xAE), "CueaaaaceeeiiiAAEaAooouuyOUcLYPfaiounNao?--" + "24!"))
LIKE.update(zip(range(0xE0, 0xF0), "aBGnEsutFTOd8oEN"))
LIKE.update({0xF0: "=", 0xF2: ">", 0xF3: "<", 0xF4: "(", 0xF5: ")", 0xF7: "~", 0xFC: "n", 0xFD: "2"})


def box(arms):
    up, down, left, right = map(int, arms)
    g = [[0] * 4 for _ in range(8)]
    cols = {1: [1], 2: [0, 2]}
    rows = {1: [3], 2: [2, 4]}
    # How far each arm goes: to the middle of the lines it meets
    horiz, vert = max(left, right), max(up, down)
    ymid = rows[horiz] if horiz else [3]
    xmid = cols[vert] if vert else [1]
    for y in range(8):
        for x in cols.get(up, []):
            if y <= max(ymid):
                g[y][x] = 1
        for x in cols.get(down, []):
            if y >= min(ymid):
                g[y][x] = 1
    for x in range(4):
        for y in rows.get(left, []):
            if x <= max(xmid):
                g[y][x] = 1
        for y in rows.get(right, []):
            if x >= min(xmid):
                g[y][x] = 1
    return [sum(b << (3 - i) for i, b in enumerate(r)) for r in g]


def font():
    ascii_ = [[int(d, 8) << 1 for d in s] for s in ASCII]
    out = []
    for c in range(256):
        if c in HEX:
            out.append([int(d, 16) for d in HEX[c]])
        elif c in BOX:
            out.append(box(BOX[c]))
        elif 32 <= c < 128:
            out.append(ascii_[c - 32])
        elif c in LIKE:
            out.append(ascii_[ord(LIKE[c]) - 32])
        elif c == 0:
            out.append([0] * 8)
        else:
            out.append([int(d, 16) for d in HEX[0xFE]])
    return out


# The 40 columns: 8 x 8. ASCII from the C64's character ROM, except these, two hex digits a row
OWN = {"\\": "406030180C060200", "^": "183C660000000000", "_": "00000000000000FF", "`": "3018000000000000",
       "{": "1C30306030301C00", "|": "1818181818181818", "}": "380C0C060C0C3800", "~": "00003B6E00000000"}


def widemap():
    "For each CP437 character: a screen code (upper and lower case), $80 + one of OWN, or $FF: the 4x8 one twice as wide"
    def ascii_(o):
        ch = chr(o)
        if ch in OWN:
            return 0x80 + list(OWN).index(ch)
        return o - 96 if o >= 97 else o if o >= 65 and o <= 90 or o < 64 else o - 64
    out = []
    for c in range(256):
        if c == 0x9C:
            out.append(0x1C)                            # the pound sign
        elif 32 <= c < 127:
            out.append(ascii_(c))
        elif c in LIKE and c not in HEX and c not in BOX:
            out.append(ascii_(ord(LIKE[c])))
        else:
            out.append(0xFF)
    return out


def vdcmap():
    """For each CP437 character on the Chimera-64's 80 columns: the screen code (bit 7: reversed) and the attribute's bit 7,
    the upper case and graphics set. The other set has ASCII's signs in place of some codes (R39 bit 0)."""
    sign = {"\\": 28, "^": 30, "_": 31, "`": 39, "{": 91, "|": 92, "}": 93, "~": 94}
    lines = {"1100": 0x5D, "0011": 0x40, "0101": 0x70, "0110": 0x6E, "1001": 0x6D, "1010": 0x7D, "1101": 0x6B,
             "1110": 0x73, "0111": 0x72, "1011": 0x71, "1111": 0x5B}
    graphic = {3: 83, 4: 90, 5: 88, 6: 65, 7: 81, 9: 87, 0x18: 30, 0x1B: 31, 0x9C: 28, 0xB0: 102, 0xB1: 102, 0xB2: 102 | 128,
               0xDB: 160, 0xDC: 98, 0xDD: 97, 0xDE: 97 | 128, 0xDF: 98 | 128, 0xE3: 94, 0xFE: 81}
    near = {0: " ", 1: "O", 2: "O", 8: "O", 10: "O", 11: "o", 12: "o", 13: "d", 14: "d", 15: "*", 16: ">", 17: "<", 18: "|", 19: "!",
            20: "P", 21: "S", 22: "_", 23: "|", 25: "v", 26: ">", 28: "L", 29: "-", 30: "^", 31: "v", 127: " ", 0xA9: "-",
            0xAE: "<", 0xAF: ">", 0xF1: "+", 0xF6: "/", 0xF8: "o", 0xF9: ".", 0xFA: ".", 0xFF: " "}

    def ascii_(ch):
        o = ord(ch)
        return sign.get(ch, o - 96 if o >= 97 else o if 65 <= o <= 90 or o < 64 else o - 64)
    out = []
    for c in range(256):
        if c in graphic:
            out.append((graphic[c], 0x80))
        elif c in BOX:
            out.append((lines["".join("1" if a != "0" else "0" for a in BOX[c])], 0x80))
        elif c == 0xFB:
            out.append((122, 0))                        # the tick
        elif 32 <= c < 127:
            out.append((ascii_(chr(c)), 0))
        else:
            out.append((ascii_(near.get(c) or LIKE[c]), 0))
    return out


BLOB = 0xFE     # shown for what the font hasn't got

# Near enough
NEAR = {'━': '─', '┃': '│', '┏': '┌', '┓': '┐', '┗': '└', '┛': '┘', '┣': '├', '┫': '┤', '┳': '┬', '┻': '┴', '╋': '┼',
        '╭': '┌', '╮': '┐', '╯': '┘', '╰': '└', '╴': '─', '╶': '─', '╵': '│', '╷': '│', '╸': '─', '╺': '─', '╹': '│',
        '╻': '│', '╱': '/', '╲': '\\', '╳': 'X', '●': '\x07', '○': '\x09', '◆': '\x04', '◇': '\x04', '▶': '\x10',
        '▸': '\x10', '▹': '\x10', '▷': '\x10', '◀': '\x11', '◂': '\x11', '▴': '\x1e', '△': '\x1e', '▾': '\x1f',
        '▽': '\x1f', '◉': '\x09', '◎': '\x09', '□': '■', '▪': '■', '▫': '■', '▔': '▀', '▕': '▐', '▖': '▄', '▗': '▄',
        '▘': '▀', '▝': '▀', '▙': '█', '▛': '█', '▜': '█', '▟': '█', '▚': '▒', '▞': '▒',
        '‘': "'", '’': "'", '‚': ',', '“': '"', '”': '"', '„': '"', '†': '+', '‡': '+', '•': '\x07', '‥': '.',
        '…': '\xfa', '‰': '%', '′': "'", '″': '"', '‹': '<', '›': '>', '‖': '║', '‾': '-',
        '✓': '√', '✔': '√', '✗': 'x', '✘': 'x', '×': 'x', '★': '*', '☆': '*', '✻': '*', '✽': '*', '✢': '*', '✳': '*',
        '✶': '*', '❯': '>', '❮': '<', '➜': '\x1a', '➤': '\x10', '⏵': '\x10', '⏺': '\x07', '⎿': '└', '⋮': ':', '⋯': '-',
        '−': '-', '∼': '~', '≠': '#', '€': 'E', '™': 'T', '©': 'c', '®': 'r', '¬': '-', '¯': '-', '¸': ',', '´': "'",
        '¨': '"', '¦': '|', '¤': 'o', '§': 'S', '¶': '\x14', '³': '3', '¹': '1', '¾': '3', 'Ø': 'O', 'ø': 'o', 'Ð': 'D',
        'ð': 'd', 'Þ': 'P', 'þ': 'p', 'ı': 'i', 'Ł': 'L', 'ł': 'l', 'Đ': 'D', 'đ': 'd', 'Œ': 'O', 'œ': 'o'}
CONTROLS = {'☺': 1, '☻': 2, '♥': 3, '♦': 4, '♣': 5, '♠': 6, '◘': 8, '◙': 10, '♂': 11, '♀': 12, '♪': 13, '♫': 14,
            '☼': 15, '►': 16, '◄': 17, '↕': 18, '‼': 19, '▬': 22, '↨': 23, '↑': 24, '↓': 25, '→': 26, '←': 27,
            '∟': 28, '↔': 29, '▲': 30, '▼': 31}


def to437(ch, near=True):
    if ch in CONTROLS:
        return CONTROLS[ch]
    if near and ch in NEAR:
        n = NEAR[ch]
        return ord(n) if ord(n) < 32 or n == '\xfa' else to437(n, False)
    try:
        return ch.encode('cp437')[0]
    except UnicodeEncodeError:
        pass
    o = ord(ch)
    if 0x2010 <= o <= 0x2015:
        return ord('-') if o < 0x2014 else 0xC4
    if 0x2500 <= o < 0x2580:
        name = unicodedata.name(ch, '')
        if 'DASH' in name:
            return 0xB3 if 'VERTICAL' in name else 0xC4
        a = ['0'] * 4                                   # light and heavy mixed: all light
        for i, words in enumerate((('UP', 'VERTICAL'), ('DOWN', 'VERTICAL'), ('LEFT', 'HORIZONTAL'),
                                   ('RIGHT', 'HORIZONTAL'))):
            if any(w in name.split() for w in words):
                a[i] = '1'
        for k, v in BOX.items():
            if v == ''.join(a):
                return k
    if 0x2581 <= o <= 0x2587:
        return ord('_') if o < 0x2583 else 0xDC if o < 0x2587 else 0xDB
    if 0x2589 <= o <= 0x258F:
        return 0xDB if o < 0x258B else 0xDD
    if 0x25A0 <= o < 0x2600:
        return BLOB
    d = unicodedata.normalize('NFD', ch)[0]
    if ord(d) < 128:
        return ord(d)
    return BLOB


def main():
    f = font()
    if sys.argv[1:] == ['show']:
        for start in range(0, 256, 16):
            print(f"{start:02X}")
            for y in range(8):
                print(' '.join(''.join('#' if f[c][y] >> (3 - x) & 1 else '.' for x in range(4))
                               for c in range(start, start + 16)))
        return
    out = ["; Made by gentables.py: don't edit", ""]

    def table(name, values):
        out.append(f"{name}:")
        for i in range(0, len(values), 16):
            out.append("        .byte " + ",".join(f"${v:02X}" for v in values[i:i + 16]))

    out.append('        .segment "FONT"')
    for half, shift in (("fl", 4), ("fr", 0)):          # a page for each row: indexed by the character
        table(half, [f[c][y] << shift for y in range(8) for c in range(256)])
    open("font.inc", "w").write("\n".join(out) + "\n")
    out[:] = [out[0], ""]
    table("vcode", [v[0] for v in vdcmap()])
    table("vattr", [v[1] for v in vdcmap()])
    open("vdc.inc", "w").write("\n".join(out) + "\n")
    out[:] = [out[0], ""]
    table("widemap", widemap())
    table("wideown", list(bytes.fromhex("".join(OWN.values()))))
    open("wide.inc", "w").write("\n".join(out) + "\n")
    out[:] = [out[0], ""]
    table("ulatin", [to437(chr(c)) for c in range(0xA0, 0x100)])
    table("uexta", [to437(chr(c)) for c in range(0x100, 0x180)])
    table("u20", [to437(chr(c)) for c in range(0x2010, 0x2040)])
    table("u25", [to437(chr(c)) for c in range(0x2500, 0x2600)])
    done = [range(0, 0x180), range(0x2000, 0x2040), range(0x2500, 0x2600)]
    rest = set(CONTROLS) | set(NEAR) | {bytes([c]).decode('cp437') for c in range(128, 256)}
    rest = sorted(c for c in rest if not any(ord(c) in r for r in done))
    table("uresth", [ord(c) >> 8 for c in rest])
    table("urestl", [ord(c) & 255 for c in rest])
    table("urestc", [to437(c) for c in rest])
    out.append(f"NUREST = {len(rest)}")
    assert len(rest) < 128
    open("unicode.inc", "w").write("\n".join(out) + "\n")


main()
