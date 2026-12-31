#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Hear a draft drum map (tools/sidmap.py): the tune with its own drums silenced and the mapped ones in their place.

  tools/sidlisten.py OUTDIR TUNE.sid SUBTUNE [SECONDS] [OFFSET=VALUE ...]     (OUTDIR has TUNE.map.json; 60 seconds)

Writes OUTDIR/TUNE.SUBTUNE.replaced.wav. The drums are silenced in a copy of the tune: their envelope in the player's
instrument table becomes attack F, sustain 0. Checks that no other note changes, and stops if one does.
A drum with a bass note under it ("layered") can't be silenced that way: find the byte that turns off its noise in the
player's instrument table and give it as OFFSET=VALUE, hex, in the .sid file. Else you hear the original's noise too.
Needs VICE's vsid (set VSID if it isn't in the PATH). The recording runs at normal speed: warp mode writes no audio.
Keep the output outside git: it has the music in it.
"""
import array, collections as C, glob, json, math, os, random, shutil, subprocess, sys, wave
import sidmap as m

HEADER = 0x7C             # a PSID v2 header
STRIDE = 8                # bytes per instrument in the players seen so far

def find_vsid():
    v = os.environ.get("VSID") or shutil.which("vsid")
    if not v: v = next(iter(sorted(glob.glob("/Applications/vice*/bin/vsid"), reverse=True)), None)
    return v or sys.exit("vsid not found: set VSID to its path")

def run(vsid, sid, sub, seconds, *sound):
    subprocess.run([vsid, "-default", "-console", *sound, "-limitcycles", str(int(seconds * m.CLOCK)), "-tune", str(sub), sid],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)      # (it always ends with an error: the limit)

def silence(data, drums):
    """Patch the drums' envelopes in the instrument table. Returns the signatures not found."""
    at = {}; unsure = {}
    for d in drums:
        ctl, env = d["signature"].split("/"); env = bytes.fromhex(env); ctl = int(ctl, 16)
        pair = [i for i in range(HEADER + 1, len(data) - 1) if data[i:i + 2] == env]
        full = [i for i in pair if data[i - 1] & 0xFE == ctl]
        if full or len(pair) == 1: at[d["signature"]] = full or pair
        else: unsure[d["signature"]] = pair
    known = {i % STRIDE for v in at.values() for i in v}
    for s, pair in list(unsure.items()):         # several places: the one in line with the other instruments
        near = [i for i in pair if len(known) == 1 and i % STRIDE in known
                and min(abs(i - k) for v in at.values() for k in v) <= 32 * STRIDE]
        if len(near) == 1: at[s] = near; del unsure[s]
    for v in at.values():
        for i in v: data[i:i + 2] = b"\xF0\x00"
    return list(unsure)

def compare(a, b, drums):
    name = lambda n: "%02X/%02X%02X" % n["sig"]
    sigs = {d["signature"]: d["layered"] for d in drums}; k = silent = other = 0
    near = lambda x, y: abs(x["t"] - y["t"]) < .2 * m.MS      # a patch can change the player's own time a little
    noise = lambda n: any(c & 0x80 and c & 1 for c, _ in m.updates(n))
    for x, y in zip(a, b):
        if name(x) in sigs:
            k += 1
            if sigs[name(x)]: silent += near(x, y) and not noise(y) and m.updates(x)[-1] == m.updates(y)[-1]   # the bass stays
            else: silent += name(y).endswith("/F000")
        else: other += (name(x), x["fhi"], x["voice"]) != (name(y), y["fhi"], y["voice"]) or not near(x, y)
    print("  %d notes (%d with the drums silenced); %d of %d drums silenced; %d other notes changed" % (len(a), len(b), silent, k, other))
    return len(a) == len(b) and silent == k and not other

def drum(note, rate):
    length, freq = {37: (0, None), 76: (0, None), 77: (0, None), 36: (.16, None), 38: (.13, lambda t: 190), 42: (.045, lambda t: 0),
                    45: (.13, lambda t: 110 + 90 * math.exp(-t * 18)), 48: (.10, lambda t: 260 + 120 * math.exp(-t * 18)),
                    50: (.15, lambda t: 200 + 120 * math.exp(-t * 18)), 47: (.16, lambda t: 150 + 100 * math.exp(-t * 18)),
                    41: (.18, lambda t: 75 + 75 * math.exp(-t * 18))}[note]
    if note == 36:                         # with a click and a higher start: a MacBook hardly plays a plain low tone
        phase = 0; n = int(rate * length); out = []
        for i in range(n):
            t = i / rate; phase += 2 * math.pi * (60 + 240 * math.exp(-t * 30)) / rate
            out.append(max(-1, min(1, 1.4 * math.sin(phase))) * (1 - i / n) ** 1.5 + (random.uniform(-.8, .8) * (1 - t / .012) if t < .012 else 0))
        return out
    if note == 37:                         # side stick: short and sharp
        n = int(rate * .03)
        return [(1 - i / n) ** 3 * (.7 * math.sin(2 * math.pi * 1750 * i / rate) + .5 * random.uniform(-1, 1)) for i in range(n)]
    if note in (76, 77):                   # wood blocks
        n = int(rate * .05); f = 1100 if note == 76 else 800
        return [math.sin(2 * math.pi * f * i / rate) * (1 - i / n) ** 4 for i in range(n)]
    out = []; phase = last = 0; n = int(rate * length)
    for i in range(n):
        x = random.uniform(-1, 1); phase += 2 * math.pi * freq(i / rate) / rate
        v = (x - last) * .6 if note == 42 else .45 * math.sin(phase) + .6 * x if note == 38 else math.sin(phase)
        last = x; out.append(v * (1 - i / n) ** 2)
    return out

def mix(recording, events, path):
    w = wave.open(recording); rate = w.getframerate()
    a = array.array("h", w.readframes(w.getnframes()))[::w.getnchannels()]
    peak = max(map(abs, a), default=0)
    if not peak: sys.exit("the recording is silent")
    random.seed(1); sounds = {k: drum(k, rate) for k in {e[1] for e in events}}; d = [0.0] * len(a); count = C.Counter()
    for t, k, *v in events:                # (v: its velocity)
        p = int(t / m.CLOCK * rate)
        if p >= len(a): continue
        count[k] += 1; loud = (v[0] / 100) ** 2 if v else 1
        for i, x in enumerate(sounds[k][:len(a) - p]): d[p + i] += x * loud
    o = wave.open(path, "wb"); o.setnchannels(1); o.setsampwidth(2); o.setframerate(rate)
    o.writeframes(array.array("h", (int(32000 * max(-1, min(1, x / peak * .45 + .38 * y))) for x, y in zip(a, d))).tobytes()); o.close()
    print("  drums by MIDI note:", dict(sorted(count.items())), "->", path)

def main():
    if len(sys.argv) < 4: sys.exit(__doc__)
    outdir, sid, sub = sys.argv[1:4]; pokes = [a.split("=") for a in sys.argv[4:] if "=" in a]
    seconds = next((float(a) for a in sys.argv[4:] if "=" not in a), 60)
    name = os.path.splitext(os.path.basename(sid))[0]; base = os.path.join(outdir, "%s.%s" % (name, sub)); vsid = find_vsid()
    maps = json.load(open(os.path.join(outdir, name + ".map.json"))); data = bytearray(open(sid, "rb").read())
    print("==", name, sub)
    if maps["volume"] and not pokes: print("  its volume register drums still play: skip their routine with OFFSET=VALUE")
    layered = [d for d in maps["drums"] if d["layered"]]
    missing = silence(data, [d for d in maps["drums"] if not d["layered"]])
    if missing: print("  not found in the instrument table, still playing:", ", ".join(missing))
    for at, v in pokes: data[int(at, 16)] = int(v, 16)
    if layered and not pokes:
        print("  with a bass note under them, their noise still plays:", ", ".join(d["signature"] for d in layered))
        missing += [d["signature"] for d in layered]
    muted = base + ".muted.sid"; open(muted, "wb").write(data)
    run(vsid, sid, sub, seconds, "-warp", "-sounddev", "dump", "-soundarg", base + ".original.dump")
    run(vsid, muted, sub, seconds, "-warp", "-sounddev", "dump", "-soundarg", base + ".muted.dump")
    original = m.parse(base + ".original.dump"); other = m.parse(base + ".muted.dump")
    ok = compare(original[0], other[0], [d for d in maps["drums"] if d["signature"] not in missing])
    if maps["volume"]: print("  volume register bursts: %d, %d with the drums silenced" % (len(original[1]), len(other[1])))
    if not ok: sys.exit("  the patch changed more than the drums: no recording made")
    run(vsid, muted, sub, seconds, "+warp", "-sound", "-sounddev", "wav", "-soundarg", base + ".muted.wav")
    for n in original[0]: n["kind"] = "tone"      # (replay() only counts with it)
    mix(base + ".muted.wav", m.replay(original, maps)[0], base + ".replaced.wav")

if __name__ == "__main__": main()
