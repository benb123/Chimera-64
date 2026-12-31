#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""menugfx.py - draw the options menu's metal frame: writes src/optionsGfx.h.

  python3 tools/menugfx.py

The frame is multicolour characters ($D021 black, $D022 dark grey, $D023 light grey, colour RAM white): a plate of three
rows with the title in it, a bar over each group, the side rails, a plate of two rows at the end. Rust and scorch marks
are multicolour sprites on top ($D025 brown, $D026 dark grey, their own colour orange). The rails have no texture down
them: they mustn't shimmer when the page scrolls. The random numbers are seeded: the same file every time.
"""
import math
import os
import random
import re

W, TITLE, END = 160, 24, 16                       # multicolour pixels across; the plates' lines
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]
LEVEL = [0, .30, .68, 1.0]                        # the four colours' brightness
FREE = list(range(64, 128)) + list(range(192, 256))   # 0-63 text, 128-191 text reversed
RAIL = (2, 2, 1, 0)                               # from outside: light, light, dark grey, black
rnd = random.Random(3)


def grain(seed):
    g = random.Random(seed)
    rows = [[g.gauss(0, .10) for _ in range(16)] * 2 for _ in range(32)]
    return [[sum(a[(x + k) % 32] for k in range(-3, 4)) / 2.4 for x in range(32)] for a in rows]


GRAIN = grain(5)


def bar(h):
    m = []
    for y in range(h):
        v = 1.0 if y == 0 else .86 if y == 1 else .12 if y == h - 1 else .3 if y == h - 2 else \
            .72 - .30 * y / h + .16 * math.exp(-((y - h * .35) / (h * .12)) ** 2)
        m.append([max(0, v + (0 if y in (0, h - 1) else GRAIN[y][x % 32])) for x in range(W)])
    return m


def scorch(m, cx, cy, rx, ry):
    for y, row in enumerate(m):
        for x in range(W):
            d = math.hypot((x * 2 - cx) / rx, (y - cy) / ry)
            if d < 1:
                row[x] *= .18 + .82 * d ** 1.3 + rnd.random() * .12


def hole(m, cx, cy, r):
    for y, row in enumerate(m):
        for x in range(W):
            dx, dy = x * 2 + .5 - cx, y - cy
            a, d = math.atan2(dy, dx), math.hypot(dx, dy)
            q = r * (1 + .22 * math.sin(3 * a + cx) + .12 * math.sin(7 * a))
            if d < q:
                row[x] = 0
            elif d < q + 2:
                row[x] = 1.0 if dx + dy > 0 else .28


def bolt(m, cx, cy):
    for y, row in enumerate(m):
        for x in range(W):
            d = math.hypot(x * 2 + .5 - cx, y - cy)
            if d <= 3.4:
                row[x] = .05 if d > 2.6 else .75 - .14 * ((x * 2 - cx) + (y - cy))


def scratch(m, x, y, n, k):
    for i in range(n):
        q = int(y + i * k)
        m[q][x + i], m[q + 1][x + i] = 1, .25


def rounded(m, top, r=13):
    h = len(m)
    for y, row in enumerate(m):
        ey = max(r - y, 0) if top else max(y - (h - 1 - r), 0)
        for x in range(W):
            px = x * 2 + .5
            ex = max(r - px, px - (319 - r), 0)
            if ex and ey:
                d = math.hypot(ex, ey)
                if d > r:
                    row[x] = 0
                elif d > r - 2:
                    row[x] = 1.0 if top else .35


def cells(m):                                     # -> rows of 40 characters (8 bytes each), dithered
    out = []
    for r in range(len(m) // 8):
        line = []
        for c in range(40):
            ch = []
            for y in range(8):
                v = 0
                for x in range(4):
                    k, t = m[r * 8 + y][c * 4 + x], (BAYER[y % 4][x] + .5) / 16
                    level = 0
                    for i in range(3):
                        if k > LEVEL[i] + (LEVEL[i + 1] - LEVEL[i]) * t:
                            level = i + 1
                    v = v << 2 | level
                ch.append(v)
            line.append(tuple(ch))
        out.append(line)
    return out


def stain(m, px, py, rx, ry, keep):               # one sprite over the plate; KEEP(x, y): there is metal there to stain
    d = []
    for y in range(21):
        v = 0
        for x in range(12):
            X, Y = px // 2 + x, py + y
            e, c = math.hypot((x - 5.5) / rx, (y - 10) / ry), 0
            if 0 <= X < W and 0 <= Y < len(m) and keep(X, Y) and m[Y][X] > .13:
                q = rnd.random() + e * .9
                if e < 1:
                    c = 3 if q < .42 else 1 if q < 1.0 else 2 if q < 1.18 else 0
            v = v << 2 | c                        # 1 $D025 brown, 2 its own orange, 3 $D026 dark grey
        d += [v >> 16 & 255, v >> 8 & 255, v & 255]
    return d + [0]


# The feature icons in the upper border: 12 x 13 multicolour pixels, metal lit from above: d shadow ($D025), m the icon's
# own colour, w highlight ($D026). Under them a word of up to 4 small letters (font5x8.h), not multicolour.
ICONS = {
    'cpu510': """
.w.w.w.w.w..
wwwwwwwwwwww
wmwmwmwmwmwm
mmmmmmmmmmmm
m...mm.m...m
m.mmm..m.m.m
m...mm.m.m.m
mmm.mm.m.m.m
m...mm.m...m
mmmmmmmmmmmm
mdmdmdmdmdmd
dddddddddddd
.d.d.d.d.d..""",
    'cpu816': """
.w.w.w.w.w..
wwwwwwwwwwww
wmwmwmwmwmwm
mmmmmmmmmmmm
m...mm.m...m
m.m.m..m.mmm
m...mm.m...m
m.m.mm.m.m.m
m...mm.m...m
mmmmmmmmmmmm
mdmdmdmdmdmd
dddddddddddd
.d.d.d.d.d..""",
    'reu': """
............
wwwwwwwwwwww
mmmmmmmmmmmm
mwwdmwwdmwwd
mdddmdddmddd
mdddmdddmddd
mdddmdddmddd
mdddmdddmddd
mmmmmmmmmmmm
mdmdmdmdmdmd
w.w.w..w.w.w
w.w.w..w.w.w
............""",
    'midi': """
............
....wwwwww..
....wmmmmmd.
....wwwwwwd.
....wm...wd.
....wm...wd.
....wm...wd.
..wwmm...wd.
.wmmmd.wwmd.
.wmmddwmmmd.
..ddd.wmmdd.
.......ddd..
............""",
    'wifi': """
...wwwwww...
.wwmmmmmmww.
wmm......mmw
m...wwww...m
..wwmmmmww..
..mm....mm..
.d...ww...d.
....wmmw....
....m..m....
.....ww.....
....wmmm....
....mmmd....
.....dd.....""",
    'vdc': """
wwwwwwwwwwww
wmmmmmmmmmmd
wm........md
wm.w...w..md
wmw.w.w.w.md
wm...w...wmd
wm........md
wmmmmmmmmmmd
mddddddddddd
....mmdd....
....mmdd....
..wwmmmmdd..
..dddddddd..""",
    'drum': """
...wwwwww...
..wwwwwwww..
.wwwwwwwwww.
wwwwwwwwwwwd
wdwwwwwwwwdd
wwdwwwwwwdmd
mwwdddddmmdd
.mwwwwmmddd.
.wdmmmmmmwd.
.wdmmwdmmwd.
.wdmmwdmmwd.
.mdmmwdmmdm.
.mdmmwdmmdm.
.wdmmwdmmwd.
.wdmmwdmmwd.
.wdmmmmmmwd.
wmmdmmmmmdmd
wwmmmdmmmddd
.wwmmmmmddd.
..wwwwmddd..
...mmdddd...""",
    'scr40': """
wwwwwwwwwwww
wmmmmmmmmmmd
wm........md
wm.www.ww.md
wm.www.ww.md
wm........md
wm.ww.www.md
wm.ww.www.md
wm........md
wmmmmmmmmmmd
mddddddddddd
............
............""",
    'scr80': """
wwwwwwwwwwww
wmmmmmmmmmmd
wmwwwwww.wmd
wm........md
wmww.wwwwwmd
wm........md
wmwwww.wwwmd
wm........md
wmwww.....md
wmmmmmmmmmmd
mddddddddddd
............
............""",
    'rom': """
.w.w.w.w.w..
wwwwwwwwwww.
wmmmmmmmmmdd
wmmmmmmmmmmd
wmmwwwwmmmmd
wmmwdddmmmmd
wmmwdddmmmmd
wmmddddmmmmd
wmmmmmmmmmmd
wmmmmmmmmddd
.dddddddddd.
..d.d.d.d.d.
............""",
}


def small_font():                                 # the C64's screen codes 0-63: capitals, digits, signs
    src = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'font5x8.h')
    with open(src) as f:
        t = re.sub(r'//.*', '', f.read())
    return [int(x, 16) for x in re.findall(r'0x([0-9A-F]{2})', t[t.index('SC5[3]'):])][:512]


def icons():
    out = []
    for name, art in ICONS.items():
        rows = art.strip('\n').split('\n')
        assert len(rows) == (21 if name == 'drum' else 13) and all(len(r) == 12 for r in rows), name
        for r in rows + ['.' * 12] * (21 - len(rows)):          # (a word goes below the 13)
            v = 0
            for c in r:
                v = v << 2 | '.dmw'.index(c)
            out += [v >> 16, v >> 8 & 255, v & 255]
    return out


def main():
    title, end, group = bar(TITLE), bar(END), bar(8)
    scratch(title, 20, 3, 14, .25)
    for x in (14, 306):
        bolt(title, x, 12)
        bolt(end, x, 8)
    scorch(title, 262, 10, 38, 22); hole(title, 262, 11, 5); hole(title, 284, 6, 3)
    scorch(end, 40, 8, 40, 20); hole(end, 36, 8, 4)
    scorch(end, 150, 8, 34, 14); hole(end, 150, 7, 5)
    scorch(end, 290, 8, 24, 16); hole(end, 284, 6, 3)
    rounded(title, True)
    rounded(end, False)
    textual = lambda X, Y: 8 <= Y < 16 and 40 <= X < 120                # the title's own cells
    stains = [((250, 1), stain(title, 250, 1, 5.5, 9, lambda X, Y: not textual(X, Y))),
              ((272, 0), stain(title, 272, 0, 5, 8, lambda X, Y: not textual(X, Y))),
              ((24, -4), stain(end, 24, -4, 5.5, 9, lambda X, Y: True)),
              ((272, -4), stain(end, 272, -4, 5, 9, lambda X, Y: True))]
    rail = [tuple([RAIL[0] << 6 | RAIL[1] << 4 | RAIL[2] << 2 | RAIL[3]] * 8),
            tuple([RAIL[3] << 6 | RAIL[2] << 4 | RAIL[1] << 2 | RAIL[0]] * 8)]
    rows = cells(title) + cells(group) + cells(end)
    # What text covers needs no characters: the title
    for c in range(10, 30):
        rows[1][c] = None
    for r in rows[3:4]:
        # Its ends join the rails: three pixels of the rail's light grey, the highlight fading out into them, then the
        # bar's own metal; its shadow runs on into the rail's
        join = [[2, 2, 2, (r[1][y] >> 6) or 1] if y < 6 else [2, 2, 1, 1] for y in range(8)]
        r[0] = tuple(a << 6 | b << 4 | c << 2 | d for a, b, c, d in join)
        join = [[(r[38][y] & 3) or 1, 2, 2, 2] if y < 6 else [1, 1, 2, 2] for y in range(8)]
        r[39] = tuple(a << 6 | b << 4 | c << 2 | d for a, b, c, d in join)
    use = dict.fromkeys(rail, 1)
    for r in rows:
        for c in r:
            if c:
                use[c] = use.get(c, 0) + 1
    level = {k: [b >> 6 - 2 * i & 3 for b in k for i in range(4)] for k in use}
    alias, drawn = {}, len(use)
    while len(use) > len(FREE):                   # too many: the two most alike become one (not the rails)
        k = [c for c in use if c not in rail]
        _, a, b = min((min(use[a], use[b]) * sum((u - v) ** 2 for u, v in zip(level[a], level[b])), a, b)
                      for i, a in enumerate(k) for b in k[:i])
        if use[a] > use[b]:
            a, b = b, a
        use[b] += use.pop(a)
        alias[a] = b

    def number(c):
        if c is None:
            return 32
        while c in alias:
            c = alias[c]
        return code[c]
    code = {c: FREE[i] for i, c in enumerate(use)}
    chars = [b for c in use for b in c]

    def table(v, per=20):
        return ''.join('\n  ' + ' '.join('%d,' % x for x in v[i:i + per]) for i in range(0, len(v), per)) + '\n'
    out = '// The options menu\'s metal frame: characters, rows, sprites. Written by tools/menugfx.py: change it there.\n'
    out += '#pragma once\n#include <stdint.h>\n\n'
    out += 'static const int GFX_CHARS = %d;   // multicolour characters: 64-127, then 192-255\n' % len(use)
    out += 'static const uint8_t GFX_CHAR[GFX_CHARS * 8] = {%s};\n' % table(chars, 24)
    out += '// Rows of 40: the title plate\'s 3, a group\'s bar, the end plate\'s 2. 32: text goes there.\n'
    out += 'static const uint8_t GFX_ROW[6][40] = {\n'
    out += ''.join('  { %s },\n' % ', '.join('%d' % number(c) for c in r) for r in rows) + '};\n'
    out += 'static const uint8_t GFX_RAIL[2] = { %d, %d };   // left, right\n' % (number(rail[0]), number(rail[1]))
    out += '// Rust: x, y from its plate\'s top left (two on the title, two on the end), then the images.\n'
    out += 'static const int16_t GFX_RUST_AT[4][2] = { %s };\n' % ', '.join('{ %d, %d }' % s[0] for s in stains)
    out += 'static const uint8_t GFX_RUST[4][64] = {\n' + ''.join('  {%s  },\n' % table(s[1], 24) for s in stains) + '};\n'
    font = small_font()
    out += '// The feature icons: %s. 21 lines of 3 bytes (13, then room for a word).\n' % ', '.join(ICONS)
    out += 'static const uint8_t GFX_ICON[%d][63] = {%s};\n' % (len(ICONS), table(icons(), 63))
    out += '// Their small letters (font5x8.h\'s, 5 pixels wide): screen codes 0-63.\n'
    out += 'static const uint8_t GFX_SMALL[64 * 8] = {%s};\n' % table(font, 32)
    dst = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'optionsGfx.h')
    with open(dst, 'w') as f:
        f.write(out)
    print('%d characters drawn, %d kept of %d' % (drawn, len(use), len(FREE)))


main()
