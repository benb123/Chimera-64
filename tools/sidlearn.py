#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Drums learned while the tune plays, with no map (SID_ANALYSER.md, "Learning drums without a map"), to hear and to count.

  tools/sidlearn.py OUTDIR TUNE.sid SUBTUNE [SECONDS]     (60 seconds)

Each sound is judged by its notes so far with tools/sidmap.py's rules, and sent from then on: nothing later in the tune
is used. Prints the sounds and writes OUTDIR/TUNE.SUBTUNE.learned.wav: the tune with its own drums silenced where that is
possible (tools/sidlisten.py) and the learned ones in their place. Needs VICE's vsid. Keep the output outside git.
"""
import collections as C, os, sys
import sidlisten as L, sidmap as M

KEEP = 32                 # notes a sound is judged by
LATE = 45 * M.MS          # noise that starts by then is the drum's own

def key(n):
    """The sound a note is, and when to send it. Noise after the first update: its pitch is part of the sound (Cybernoid's
    kick and snare have one signature), and the hit is when it starts: only then is the drum heard."""
    if not n["sig"][0] & 0x80:
        for a, b in zip(n["wave"], n["wave"][1:] + [(1e18, 0, 0)]):
            if a[1] & 0x80 and a[2] and b[0] - a[0] > 500 and a[0] < LATE: return (n["sig"], round(M.st(a[2]))), n["t"] + a[0]
    return (n["sig"], None), n["t"]

def verdict(notes):
    d = M.build([([dict(n) for n in notes], [], 0)])["drums"]; return d[0] if d else None

def hit(d, n):
    return m.note_of(d, n) if d and (d["check"] is None or n[d["check"]] in d["values"]) else None

def sounds(notes):
    g = C.defaultdict(list)
    for n in notes:
        if n["sig"]: g[key(n)[0]].append(n)
    return g

def slides(n):
    """One falling pitch, the noise a part of it (Last Ninja 2's toms)."""
    t = [f for c, f in M.updates(n) if c & 0x70 and not c & 0x80 and f]; x = M.noise_at(n)
    return bool(t and x) and M.falls(n) and not M.turns(n) and t[0] > x > t[-1]

def roll(w, noise):
    """The tom of a note with this noise, after the instrument's notes W: they slide down from 3 pitches or more. Or None."""
    p = {round(M.st(M.noise_at(n))) for n in w if slides(n)}
    if len(p) < 3 or sum(map(slides, w)) * 2 <= len(w): return None
    return M.TOMS[min(3, sum(x > noise for x in p) * 4 // len(p | {noise}))]

def learn(notes):
    """[(cycle, MIDI note, sound)]. A note counts once all of it that decides (80 ms) has been heard."""
    out = []; whole = C.defaultdict(list)
    for n in notes: whole[n["sig"]].append(n)
    for k, g in sounds(notes).items():
        d = None; seen = heard = 0; w = whole[k[0]]; j = 0
        for n in g:
            while g[heard]["t"] + M.WATCH < n["t"]: heard += 1
            if heard != seen and (heard <= 8 or heard % 4 == 0):
                h = g[max(0, heard - KEEP):heard]; d = None if M.unsure(h) else verdict(h)
                # All the instrument's notes together: noise that goes with them is a melody's, whatever one pitch looks like
                while j < len(w) and w[j]["t"] + M.WATCH < n["t"]: j += 1
                if k[1] and M.follows(w[max(0, j - KEEP):j]): d = None
            seen = heard; note = hit(d, n) if heard else None
            if k[1]: note = roll([x for x in w if key(x)[0][1] and x["t"] + M.WATCH < n["t"]][-KEEP:], k[1]) or note
            if note: out.append((key(n)[1], note, k))
    return sorted(out, key=lambda e: e[:2])

def main():
    if len(sys.argv) < 4: sys.exit(__doc__)
    outdir, sid, sub = sys.argv[1:4]; seconds = float(sys.argv[4]) if len(sys.argv) > 4 else 60
    name = os.path.splitext(os.path.basename(sid))[0]; base = os.path.join(outdir, "%s.%s" % (name, sub)); vsid = L.find_vsid()
    os.makedirs(outdir, exist_ok=True)
    L.run(vsid, sid, sub, seconds, "-warp", "-sounddev", "dump", "-soundarg", base + ".dump")
    notes, bursts, _ = M.parse(base + ".dump"); events = learn(notes); sent = C.defaultdict(C.Counter); first = {}
    for t, n, k in events: sent[k][n] += 1; first.setdefault(k, t)
    text = ["== %s %s: %d notes, %d drums sent%s" % (name, sub, len(notes), len(events), ", %d volume register bursts (not learned)" % len(bursts) if bursts else "")]
    parts = C.defaultdict(list); total = C.Counter(n["sig"] for n in notes)
    for k, g in sorted(sounds(notes).items(), key=lambda x: -len(x[1])):
        d = verdict(g)
        if sent[k] or d:
            text.append("  %02X/%02X%02X%s" % (*k[0], " noise %d" % k[1] if k[1] else "") + ": %d notes, sent %s%s" % (len(g), dict(sent[k]), ", from %.1f s" % (first[k] / M.CLOCK) if k in first else ""))
        if d and d["check"] is None and not d["layered"]: parts[k[0]].append(len(g))
    # A signature is silenced only if all of it is drums with nothing to keep under them
    drums = [dict(signature="%02X/%02X%02X" % s, layered=False) for s, n in parts.items() if sum(n) >= .98 * total[s]]
    data = bytearray(open(sid, "rb").read()); missing = L.silence(data, drums) if drums else []
    drums = [d for d in drums if d["signature"] not in missing]; muted = base + ".muted.sid"; use = sid
    if drums:
        open(muted, "wb").write(data)
        L.run(vsid, muted, sub, seconds, "-warp", "-sounddev", "dump", "-soundarg", base + ".muted.dump")
        end = (seconds - 1) * M.CLOCK; a, b = ([n for n in x if n["sig"] and n["t"] < end] for x in (notes, M.parse(base + ".muted.dump")[0]))
        if L.compare(a, b, drums): use = muted
        else: text.append("  silencing changed other notes: the tune's own drums are left in")
    text.append("  the tune's own drums silenced: %s" % (", ".join(d["signature"] for d in drums) if use == muted else "none"))
    print("\n".join(text), flush=True)
    L.run(vsid, use, sub, seconds, "+warp", "-sound", "-sounddev", "wav", "-soundarg", base + ".wav")
    L.mix(base + ".wav", M.together(events), base + ".learned.wav")

if __name__ == "__main__": main()
