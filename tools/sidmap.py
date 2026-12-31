#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""SID Analyser host proof (SID_ANALYSER.md): build a draft drum map from VICE SID write dumps, replay them through it.

  vsid -console -warp -sounddev dump -soundarg TUNE.1.dump -limitcycles 200000000 -tune 1 TUNE.sid
  tools/sidmap.py OUTDIR TUNE.1.dump [TUNE.2.dump ...]     (the music subtunes of one tune)

Writes OUTDIR/TUNE.map.json and a drums-only .mid per subtune (channel 10). Every role is a suggestion to review
by ear: corrections go in OUTDIR/TUNE.review.json, {"drums": {"10/00F2": 45}, "volume": {"8": 42, "13/40": 47}} (MIDI notes). The dump's lines are: cycles since the last write, register, value.
"""
import collections as C, json, math, os, struct, sys

CLOCK = 985248.0          # PAL
MS = CLOCK / 1000
SETTLE = 2 * MS           # the signature is taken this long after the gate opens (the player's update has ended)
WATCH = 80 * MS           # how much of a note decides what it is (host only: the board never waits for this)
BURST_GAP = 1000          # cycles without a $D418 write that end a volume register burst
BURST_MIN = 20            # writes
TOMS = (50, 47, 45, 41)   # high, low-mid, low, floor
MELODY = 4                # a noisy sound that starts at this many different semitones is a melodic instrument

def parse(path):
    """Notes (gate 0 -> 1) and $D418 bursts of a dump."""
    r = [0] * 32; t = 0; act = [None] * 3; notes = []; bursts = []; cur = None; last = -1e9
    def settle(upto):
        for i, n in enumerate(act):
            if n and n["sig"] is None and n["t"] + SETTLE < upto:
                b = i * 7
                n["sig"] = (r[b + 4] & 0xFE, r[b + 5], r[b + 6]); n["fhi"] = r[b + 1]
    for line in open(path):
        p = line.split()
        if len(p) != 3: continue
        dt, g, v = map(int, p); t += dt
        if g > 24: continue
        settle(t)
        if g == 24:
            if t - last > BURST_GAP:
                cur = dict(t=t, v=[], gap=0); bursts.append(cur)
            elif len(cur["v"]) == 1: cur["gap"] = t - last
            cur["v"].append(v & 15); last = t
        elif g < 21:
            i, k = divmod(g, 7); n = act[i]
            if k == 4 and v & 1 and not r[g] & 1:
                n = act[i] = dict(t=t, voice=i + 1, sig=None, fhi=0, wave=[(0, v, r[i * 7] | r[i * 7 + 1] << 8)]); notes.append(n)
            r[g] = v
            if n and t - n["t"] < WATCH and k in (0, 1, 4):
                n["wave"].append((t - n["t"], r[i * 7 + 4], r[i * 7] | r[i * 7 + 1] << 8))
        r[g] = v
    settle(1e18)
    return notes, [b for b in bursts if len(b["v"]) >= BURST_MIN], t

def sweep(n):
    """Percussion without noise: a quick, smooth pitch slide. (An arpeggio jumps, vibrato and portamento are slower.)"""
    f = []
    prev = None
    for t, ctl, x in n["wave"]:                   # the two halves of a frequency are written one after the other:
        if t > 60 * MS or (f and not ctl & 1): break   # the note has ended
        if x and x != prev: f.append((t, x))      # keep the last value of each pair (below)
        prev = x
    v = [12 * math.log2(b[1]) for b, c in zip(f, f[1:] + [(1e18, 0)]) if c[0] - b[0] > 500]
    d = [b - a for a, b in zip(v, v[1:])]
    return len(d) >= 3 and abs(sum(d)) >= 2.5 and max(map(abs, d)) <= 8 and (all(x > 0 for x in d) or all(x < 0 for x in d))

def behaviour(n):
    """From the whole start of the note: does it have noise, and a tone too?"""
    noise = [w for w in n["wave"] if w[1] & 0x80]
    tone = [w for w in n["wave"] if w[1] & 0x70 and not w[1] & 0x80]
    if not noise and sweep(n): return "sweep"
    return "tone" if not noise else "noise+tone" if tone else "noise"

def hz(f): return f * CLOCK / 16777216

def pitches(notes):
    """How many different semitones the notes start at: a melody uses many, a drum few."""
    return len({round(12 * math.log2(n["wave"][0][2])) for n in notes if n["wave"][0][2]})

def updates(n):
    """The voice as (control, frequency) after each of the player's updates."""
    w = n["wave"]
    return [a[1:] for a, b in zip(w, w[1:] + [(1e18, 0, 0)]) if b[0] - a[0] > 500]

def st(f): return 12 * math.log2(f)

def noise_at(n): return next((f for c, f in updates(n) if c & 0x80 and f), None)

def tone_at(n):
    t = [f for c, f in updates(n) if c & 0x70 and not c & 0x80 and f]
    return t[-1] if t else None

def fixed_noise(notes):
    """The noise stays at one or two pitches (within a semitone: the low byte is often the note's) while the notes differ."""
    v = sorted(st(f) for f in map(noise_at, notes) if f)
    if not v: return False
    left, got = v, 0
    for _ in range(2):
        a = max(left, key=lambda x: sum(abs(y - x) <= 1 for y in left), default=None)
        if a is None: break
        got += sum(abs(y - a) <= 1 for y in left); left = [y for y in left if abs(y - a) > 1]
    return got >= .85 * len(notes)

def follows(notes):
    """The noise goes with the note: the same interval, at different pitches."""
    d = [(st(a), st(b)) for a, b in ((noise_at(n), tone_at(n)) for n in notes) if a and b]
    if len({round(a) for a, _ in d}) < 3: return False
    c = C.Counter(round(a - b) for a, b in d); return c.most_common(1)[0][1] >= .8 * len(d)

def clear(n):
    """One note is enough: noise, then a low tone that falls (a kick), or that noise follows again (a snare)."""
    if low_fall([n]): return True
    u = [x for x in updates(n) if x[1]]; i = next((i for i, x in enumerate(u) if x[0] & 0x80), len(u))
    k = [bool(c & 0x80) for c, _ in u[i:]]; t = [f for c, f in u[i:] if not c & 0x80 and c & 0x70]
    return turns(n) and bool(t) and max(t) < 0x2400

def tick(n):
    """Only noise, cut off after one of the player's updates."""
    k = [bool(c & 0x80) for c, f in updates(n) if c or f]
    return behaviour(n) == "noise" and sum(k) == 1 and not k[-1]

def together(events):
    """[(cycle, note, velocity)]: the same drum on two or three voices at once is one hit, harder (sidDrums.h: sidHit())."""
    out = []; last = {}
    for t, note in sorted(e[:2] for e in events):
        if note in last and t - out[last[note]][0] < 3 * MS: i = last[note]; out[i] = (out[i][0], note, 119 if out[i][2] == 100 else 127)
        else: last[note] = len(out); out.append((t, note, 100))
    return out

def turns(n):
    """Noise and something else in turn."""
    k = [bool(c & 0x80) for c, f in updates(n) if c or f]
    return sum(b and not a for a, b in zip([False] + k, k)) > 1

def unsure(notes):
    """Noise and a tone, all at one pitch so far: a drum, or a melody's first notes?"""
    if all(map(clear, notes)): return False
    if len(notes) < 2: return True
    k = [n for n in notes if behaviour(n) == "noise+tone"]
    return len(k) * 2 > len(notes) and len(notes) < 8 and len({round(st(t)) for t in map(tone_at, k) if t}) < 2

def low_fall(notes):
    """After its noise the tone falls from a low pitch: a kick."""
    k = 0
    for n in notes:
        u = updates(n); i = next((i for i, x in enumerate(u) if x[0] & 0x80), len(u))
        t = [st(f) for c, f in u[i:] if c & 0x70 and not c & 0x80 and f]
        k += len(t) >= 2 and t[0] < st(0x2400) and t[-1] - t[0] <= -1.5 and all(b <= a for a, b in zip(t, t[1:]))
    return k * 2 > len(notes)

def fixed_drum(notes):
    """(name, MIDI note, layered) of a drum with a fixed noise. Layered: a bass or other note plays on after it."""
    n = notes[len(notes) // 2]; runs = []
    for c, _ in updates(n):
        k = bool(c & 0x80)
        if runs and runs[-1][0] == k: runs[-1][1] += 1
        else: runs.append([k, 1])
    if sum(k for k, _ in runs) > 1: return "snare", 38, False      # tone and noise in turn
    if low_fall(notes): return "kick", 36, False
    length = next(c for k, c in runs if k)
    t = [hz(x) for x in map(tone_at, notes) if x]
    return ("kick", 36, True) if length > 1 and (not t or sorted(t)[len(t) // 2] < 300) else ("closed hi-hat", 42, True)

def trill(n):
    """Jumps about an octave up and down again, over and over: a melodic effect, also under a noisy attack."""
    w = [(t, 12 * math.log2(f)) for t, _, f in n["wave"] if f]
    v = [a[1] for a, b in zip(w, w[1:] + [(1e18, 0)]) if b[0] - a[0] > 500]
    d = [b - a for a, b in zip(v, v[1:])]
    return sum(abs(a) > 10 and abs(b) > 10 and a * b < 0 for a, b in zip(d, d[1:])) >= 2

def falls(n):
    """After the noise, the tone slides smoothly down: a kick or a tom, however many pitches it is played at."""
    w = [(t, 12 * math.log2(f)) for t, c, f in n["wave"] if f and c & 0x70 and not c & 0x80]
    v = [a[1] for a, b in zip(w, w[1:] + [(1e18, 0)]) if b[0] - a[0] > 500]
    d = [b - a for a, b in zip(v, v[1:])]
    return len(d) >= 2 and all(-6 < x <= 0 for x in d) and sum(d) <= -1.5

def tuned(notes):
    """Toms played at 3 or more pitches: a MIDI tom for each start pitch (its high byte), high to low."""
    p = sorted({n["fhi"] for n in notes}, reverse=True)
    return {str(f): TOMS[min(len(TOMS) - 1, i * len(TOMS) // len(p))] for i, f in enumerate(p)} if pitches(notes) >= 3 else None

def suggest(kind, sig, notes):
    if kind == "sweep": return ("tom (pitch sweep)", 45)
    if kind == "noise":
        if sum(map(tick, notes)) * 2 > len(notes): return ("closed hi-hat", 42)     # cut off after one update
        return ("closed hi-hat", 42) if (sig[1] & 15) <= 8 and (sig[2] & 15) <= 9 else ("snare", 38)
    # Noise, then a tone. Its pitch while it is a tone: falling from a low start is a kick, high and steady a hi-hat
    start, end = [], []
    for n in notes:
        f = [w[2] for w in n["wave"] if w[1] & 0x70 and not w[1] & 0x80 and w[2]]
        if f: start.append(hz(f[0])); end.append(hz(f[-1]))
    if not start: return ("snare", 38)
    a, b = sorted(start)[len(start) // 2], sorted(end)[len(end) // 2]
    if a < 400 and b < a * .97 or a < 120: return ("kick", 36)
    return ("closed hi-hat", 42) if a > 700 else ("snare", 38)

def build(subs):
    groups = C.defaultdict(list)
    for notes, _, _ in subs:
        for n in notes: groups[n["sig"]].append(n)
    out = []; noisy = []
    for sig, g in groups.items():
        for n in g: n["kind"] = behaviour(n)
        # A slide in equal steps covers fewer semitones from a higher start: decide sweeps for the whole sound
        sweeps = sum(n["kind"] == "sweep" for n in g)
        if sweeps:
            for n in g:
                if n["kind"] in ("sweep", "tone"): n["kind"] = "sweep" if sweeps * 2 > len(g) else "tone"
        # Noise on the attack of a melody or bass (Commando's lead): not a drum. Listed, not played
        if sum(n["kind"] == "noise+tone" for n in g) * 2 > len(g) and sum(map(falls, g)) * 2 <= len(g) and (follows(g) or sum(map(trill, g)) * 2 > len(g) and len({round(st(t)) for t in map(tone_at, g) if t}) >= 3 or not fixed_noise(g) and pitches(g) >= MELODY):
            noisy.append(dict(signature="%02X/%02X%02X" % sig, notes=len(g), pitches=pitches(g), review=True))
            for n in g: n["kind"] = "tone"
        if all(n["kind"] == "tone" for n in g): continue
        # The first check that separates the drums from the rest (few values only: a wide range would be overfitting)
        best = None
        for check in (None, "fhi", "voice"):
            d = C.defaultdict(C.Counter)
            for n in g: d[None if check is None else n[check]][n["kind"] != "tone"] += 1
            wrong = sum(min(c[True], c[False]) for c in d.values())
            if len(d) <= 8 and (best is None or wrong < best[0]): best = (wrong, check, d)
        wrong, check, d = best
        if not any(c[True] > c[False] for c in d.values()): continue   # mostly not a drum: a stray note
        drums = [n for n in g if n["kind"] != "tone"]
        snare = sum(map(turns, drums)) * 2 > len(drums)
        toms = tuned(drums) if sum(map(falls, drums)) * 2 > len(drums) and not snare else None
        name, note = ("toms", 45) if toms else suggest(C.Counter(n["kind"] for n in drums).most_common(1)[0][0], sig, drums)
        layered = False
        if fixed_noise(drums) and all(n["kind"] == "noise+tone" for n in drums) and not toms: name, note, layered = fixed_drum(drums)
        if snare: name, note, layered = "snare", 38, False
        out.append(dict(signature="%02X/%02X%02X" % sig, check=check, values=sorted(k for k, c in d.items() if c[True] > c[False]) if check else None,
                        drum=name, note=note, by_pitch=toms, layered=layered, notes=len(g), wrong=wrong, review=True))
    # Drums played with the volume register (Arkanoid: a routine per drum, each adds its own step to the volume)
    kinds = C.Counter(burst_key(b)[0] for _, bs, _ in subs for b in bs)
    vol = {str(k): n for (k, _), n in zip(kinds.most_common(5), (42, 38, 36, 45, 48))}      # guesses: see REVIEW
    return dict(drums=sorted(out, key=lambda x: -x["notes"]), volume=vol, noisy_attack=sorted(noisy, key=lambda x: -x["notes"]))

def burst_key(b):
    """The step between the first two values (whatever the wave's phase), and with the time between them (10 cycles):
    two drums can have the same step."""
    step = (b["v"][1] - b["v"][0]) & 15
    return step, "%d/%d" % (step, round(b["gap"], -1))

def burst_note(b, vol):
    step, exact = burst_key(b)
    return vol.get(exact, vol.get(str(step)))

def note_of(d, n):
    """The MIDI note of drum D for note N. by_start: by the whole pitch when the gate opens ("07BF"), for sounds alike at first."""
    if d.get("by_start"): return d["by_start"].get("%04X" % n["wave"][0][2], d["note"])
    return (d["by_pitch"] or {}).get(str(n["fhi"]), d["note"])

BEAT = 4 * CLOCK

def beats(hits):
    """HITS, (note, its drum) in time order, without those that are drums only over a beat (with_beat) when there is none:
    no drum of the others in the last 4 seconds. (sidDrums.h: sidBeat())"""
    last = -1e18
    for n, d in hits:
        if not d.get("with_beat"): last = n["t"]
        elif n["t"] - last > BEAT: continue
        yield n, d

def replay(sub, m):
    """As the board would: only what is known when the first update has ended."""
    notes, bursts, _ = sub
    look = {d["signature"]: d for d in m["drums"]}; vol = m["volume"]
    ev = []; ok = miss = false = 0
    for n in notes:
        d = look.get("%02X/%02X%02X" % n["sig"]); hit = bool(d) and (d["check"] is None or n[d["check"]] in d["values"])
        real = n["kind"] != "tone"      # (the host's verdict: build())
        ok += hit and real; miss += real and not hit; false += hit and not real
        if hit: ev.append((n, d))
    ev = [(n["t"], note_of(d, n)) for n, d in beats(ev)]
    # Every burst is a hit, also 2 or 3 of them 20-40ms apart: joined into one, the beat felt out of time (by ear)
    ev += [(b["t"], burst_note(b, vol)) for b in bursts if burst_note(b, vol)]
    return sorted(ev), ok, miss, false

def midi(path, ev):
    q = []; nxt = {}
    for t, n in reversed(ev):              # a note ends after 50ms, or just before the same drum's next hit
        a = int(t / MS); q += [(a, 0x99, n, 100), (max(a + 1, min(a + 50, nxt.get(n, 1e18) - 1)), 0x89, n, 0)]; nxt[n] = a
    trk = bytearray(b"\0\xFF\x51\x03" + (1000000).to_bytes(3, "big")); now = 0   # 1000 ticks a second
    for t, *b in sorted(q):
        d = t - now; now = t; s = [d & 127]
        while d > 127: d >>= 7; s.insert(0, d & 127 | 128)
        trk += bytes(s) + bytes(b)
    trk += b"\0\xFF\x2F\0"
    open(path, "wb").write(b"MThd" + struct.pack(">IHHH", 6, 0, 1, 1000) + b"MTrk" + struct.pack(">I", len(trk)) + trk)

def main():
    outdir, files = sys.argv[1], sys.argv[2:]
    os.makedirs(outdir, exist_ok=True)
    name = os.path.basename(files[0]).split(".")[0]
    subs = [parse(f) for f in files]; m = build(subs)
    fix = os.path.join(outdir, name + ".review.json")
    if os.path.exists(fix):                # labels corrected by ear: they survive a rebuild
        fix = json.load(open(fix)); m["volume"].update(fix.get("volume", {}))
        for d in m["drums"]:
            if d["signature"] in fix.get("drums", {}): d.update(note=fix["drums"][d["signature"]], review=False)
    json.dump(m, open(os.path.join(outdir, name + ".map.json"), "w"), indent=1)
    print("==", name)
    for d in m["drums"]: print("  %(signature)s %(notes)5d notes  %(drum)-13s check %(check)s %(values)s wrong %(wrong)d" % d + (", with a note under it" if d["layered"] else ""))
    for d in m["noisy_attack"]: print("  %(signature)s %(notes)5d notes  noise on a melodic attack (%(pitches)d pitches): not played" % d)
    if m["volume"]:
        c = C.Counter(burst_note(b, m["volume"]) for x in subs for b in x[1])
        print("  volume register drums", m["volume"], "bursts for each MIDI note", dict(c))
    for f, s in zip(files, subs):
        ev, ok, miss, false = replay(s, m)
        base = os.path.basename(f)[:-5]
        midi(os.path.join(outdir, base + ".drums.mid"), ev)
        # Built from the first 60 seconds only: does it hold for the rest?
        cut = 60 * CLOCK; a = [n for n in s[0] if n["t"] < cut]; b = [n for n in s[0] if n["t"] >= cut]
        _, o2, m2, f2 = replay((b, [], 0), build([(a, [], 0)]))
        print("  %-20s %5d drum events; SID drums: %d right, %d missed, %d false; map from first 60s, on the rest: %d/%d/%d"
              % (base, len(ev), ok, miss, false, o2, m2, f2))

if __name__ == "__main__": main()
