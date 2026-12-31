# Finding the drums in SID music: what we know

**For whoever works on this next. Written 26 December 2026.**

[SID_ANALYSER.md](SID_ANALYSER.md) is the spec: settings, ports, database and test results. This file covers the drums themselves:

1. [What it takes to detect them](#what-it-takes-to-detect-the-drums) in the first six tunes mapped
2. [Every signature we store](#the-stored-signatures), and what each one sounds like
3. [Fifteen more tunes](#fifteen-more-tunes), analysed but not mapped, and the [drum shapes](#a-few-shapes-cover-nearly-everything) that all the tunes share
4. [How to learn them live](#future-learning-the-drums-live), so that maps are no longer needed, including [matching against General MIDI sounds](#matching-against-general-midi-sounds)

"By ear" means the project's owner listened and agreed. That is the only ground truth for what a sound *is*. **Approved maps must not be changed** without asking them.

## Terms

| Term | Meaning |
|---|---|
| Update | One call of the tune's player. Usually once a frame, 20 ms apart on PAL. Wizball's sweeps move every 5 ms. |
| Gate | Bit 0 of a voice's control register. Going from 0 to 1 starts a note. |
| Signature | `WW/ADSR` in hex, for example `80/0A09`: the control register with the gate bit cleared, then attack/decay and sustain/release, read 2 ms after the gate opens |
| `fhi` | High byte of the voice's frequency at that moment |
| Volume step | Difference between the first two values of a burst of volume writes, modulo 16 |
| Window | 12 successive volume values that identify a sample |

The control register's bits: `80` noise, `40` pulse, `20` sawtooth, `10` triangle, `08` test, `04` ring modulation, `02` sync. So `42` is pulse with sync, and `14` is triangle with ring modulation.

A frequency register value `f` is `f × 0.0587` Hz on PAL. For noise this is the rate that sets its colour, not a note you can hear.

## What it takes to detect the drums

SID drums come in three kinds, and each needs its own detector.

| Kind | How the C64 makes it | Tunes | What identifies it |
|---|---|---|---|
| **1. A sound on a voice** | Noise, noise mixed with a tone, or a fast pitch sweep | Commando, Monty, Armalyte, Wizball, Turbo Outrun | The signature, sometimes with the start pitch |
| **2. A generated wave in the volume register** | A short wave written to `$D418` at about 7 kHz | Arkanoid | The volume step, sometimes with the time to the second value |
| **3. A stored sample in the volume register** | A recording played through `$D418` | Turbo Outrun | A window of 12 values |

All matching is in [sidDrums.h](src/midi/sidDrums.h), which runs on core 1.

### Kind 1: sounds on a voice

**When to look.** Wait 2 ms after the gate opens. Commando and Monty set the envelope *after* the gate (within 0.04 ms), so reading it at once gives the previous note's envelope.

**What to compare.** The signature, exactly. In these maps only one drum also needs a start pitch, Commando's hi-hat. Monty's toms use it to choose the note.

**How the maps were made.** With the whole tune recorded, [sidmap.py](tools/sidmap.py) groups the notes by signature and looks at the first 80 ms of each. These are the rules that survived:

| Rule | Learned from |
|---|---|
| Noise in the first 80 ms makes a note a candidate, not a drum. | Commando, Monty: about 2,570 melody notes start with noise |
| If the noise follows the note's pitch, it is a melody. If it stays at one fixed pitch while the notes change, it is a drum, often with a bass note under it. | Armalyte: 2,145 kick, snare and tick notes |
| Counting pitches alone is not enough. It rejected Armalyte's whole beat. | Armalyte |
| A tone falling smoothly after the noise is a kick or tom, however many pitches it is played at. | Monty's tom fill, first missed and found by ear |
| A quick, smooth pitch slide with no noise at all can be percussion. | Wizball's toms |
| Noise and tone taking turns is a snare. | Armalyte's `10/0F07` |
| The first waveform may be empty or a tone, with the noise only at the second update. | Armalyte's `10/0F07`, Turbo Outrun's `00/00A9`, Commando's kick, Cybernoid |
| One instrument can be two drums, told apart only by the pitch of its later noise. | Cybernoid's kick and snare (learned, not mapped) |

### Kind 2: generated waves in the volume register

- A burst starts after 1,000 cycles with no volume write, and counts as a drum at its 20th write.
- The first value varies, so use the **step** to the second one.
- Arkanoid's two drums with step 13 differ in the **time** to the second value: about 45 cycles against 94. The matcher allows 15 cycles either way.
- Keep every hit, even 20–40 ms apart. Joining them sounded out of time.
- Known limit: one snare follows a gap of 1,006 cycles and can be missed.

### Kind 3: stored samples

- A sample writes the same values every time, so 12 of them (about 1.7 ms) identify it.
- **Compare at every write, not only after a silence.** Samples follow each other with no gap.
- A hit can start a value or two late, so choose a window present in *every* hit. It may be a few ms in.
- One sample can play at several speeds. The values stay the same and the pitch changes.
- **Not every sample is a drum.** Turbo Outrun also has a bass, a tuned cowbell and other sounds.

### Knowing which tune is playing

A signature means nothing without its tune: `80/0A0A` is a snare in both Armalyte and Monty, but every other signature is in only one map. The board identifies the tune by hashing C64 memory ([sidtune.py](tools/sidtune.py)):

- A rolling hash covers every 32-byte window. About 1 in 32 is kept, chosen by the hash itself, so the same data is picked wherever it is loaded.
- A match needs 20 hashes, 30% of the tune's fingerprint, and 4 times as many as the next tune.
- Hashes shared by two tunes are dropped, as they are probably shared player code.

## The stored signatures

The source is [tools/sidmaps](tools/sidmaps), one JSON file per tune. The firmware's build packs them into its own file with [sidmapc.py](tools/sidmapc.py), in the layout of [sidMaps.h](src/midi/sidMaps.h). `volume` and `samples` hold kinds 2 and 3. `noisy_attack` lists melody sounds that start with noise; it is a record for people and is not sent to the board.

In the shape column, `N` is noise and `T` is a tone, one letter per update of about 20 ms, for the most common form. `–` is no waveform. The numbers are frequencies in Hz. **Hits** counts the notes in the recordings used here: up to about 200 seconds of each subtune, and 100 seconds for Turbo Outrun.

### Commando

120 hashes. Approved by ear: subtune 1, first minute.

| Signature | Drum | MIDI | Hits | Shape and notes |
|---|---|---|---|---|
| `80/0A09` | Snare | 38 | 350 | `NNNNN`, the noise alternating between 233 and 466 |
| `42/0FC4` | Closed hi-hat | 42 | 107 | `TNNT` at about 1,000. **Only with `fhi` 65 or 67**: other notes with this signature are not drums |
| `40/090A` | Kick | 36 | 82 | `TNNTT` at 208 or 247, falling at the end |

Not drums, although they start with noise: `20/046F`, `40/05A9`, `40/064B`, `14/0DFB`.

### Monty on the Run

166 hashes. Approved by ear: subtune 1, including the tom fill at 34.7 seconds.

| Signature | Drum | MIDI | Hits | Shape and notes |
|---|---|---|---|---|
| `80/0208` | Closed hi-hat | 42 | 642 | `NNNNN` at 784, 1,568 or 3,136 in equal numbers |
| `80/0909` | Snare | 38 | 405 | `NNNNN`, alternating between 247 and 494 |
| `40/060A` | Toms | 50, 47, 45 | 26 | `TNTTT`, the tone falling. The note depends on `fhi`: 19 high, 16 middle, 13 low |
| `80/0A0A` | Snare | 38 | 9 | `NNNNN`, falling slightly, from three start pitches |

Not a drum: `10/0AFA`.

### Armalyte

120 hashes. Approved by ear: subtune 3, which the owner asked to keep exactly as it is. In subtune 1 the owner later chose a crash and a splash for the pairs of hisses (below); subtune 3 plays as before.

| Signature | Drum | MIDI | Hits | Shape and notes |
|---|---|---|---|---|
| `80/090F` | Kick | 36 | 986 | `NNTTT`: noise at 1,109, then a **bass note** at 35–49 on the same voice |
| `10/0F07` | Snare (the main one) | 38 | 753 | `TNTNT`: triangle at about 262 and noise taking turns |
| `80/0A89` | Closed hi-hat | 42 | 406 | `NTTTT`: one update of noise at 831, then a bass note |
| `80/0A0A` | Snare | 38 | 245 | `NNNNN`, falling slowly from 1,109 or 262 |
| `80/0C0C` | Snare | 38 | 224 | `NNNNN`, steady and low, mostly at 104 |
| `80/0F0A` | Snare | 38 | 40 | `NNTNT`: noise at 831, then taking turns |
| `80/2D6D` | Closed hi-hat | 42 | 31 | `NTTTT`: noise at 932, then a bass note |
| `80/0F0F` | Kick | 36 | 15 | `NNTTT`: noise at 554, then a note at 69 |

The drums move between all three voices, so the voice number is no help here.

**`80/0A0A` is several sounds.** It always starts at 1,109 (`49xx`), and only the second update, 20 ms later, tells them apart. Two of them make a pair 140 ms apart, a high hiss and then a lower one, ringing on until the next beat. As two equal snares the pair sounded wrong ("three snares in sequence that sound a little weird"). The owner compared snares, crash and splash, two toms, and leaving it on the SID, and chose **crash (49), then splash (55)**.

The whole pitch at the moment the gate opens gives them away with no delay, before the player's first update replaces it. The map lists it under `by_start`: `07BF`, `1D43` and `0CFD` are a crash, `697F` a splash, anything else is the snare. The board keeps it in 8 bits (`sidStart()`, maps version 3).

- `0458`, `1710` and `937F` start both kinds, so those stay snares. A few pairs could therefore be a snare and a splash. (None in subtune 1's first 70 seconds.)
- Both hits are sent at the same velocity. In the recording the splash was softer.

**With no beat they are explosions, not drums.** Subtune 4 is slow, atmospheric music with the same hisses, 2 to 3 seconds long. As MIDI snares they "sounded a bit dull"; the owner hears "atmospheric explosions not drums". So `with_beat` in the map marks the five sounds that such music uses (`80/0A0A`, `80/0C0C`, `80/0F0A`, `80/2D6D`, `80/0F0F`): they are drums, and muted, only within 4 seconds of a kick `80/090F`, a snare `10/0F07` or a hi-hat `80/0A89` (`sidBeat()`, maps version 4). Over a beat the longest gap between those is 3.05 seconds.

| Subtune | Effect |
|---|---|
| 1 | No MIDI drums in the 40 second intro and the breaks at 187, 195 and 206 seconds |
| 2 | None in the 20 second intro, nor in the last three hisses |
| 3 | No change (the approved one) |
| 4 | None at all: just the original |

This may help other tunes: a long noise with no beat around it is probably an effect.

### Wizball

219 hashes. Approved by ear: subtune 7, first minute. The other subtunes have no drums.

| Signature | Drum | MIDI | Hits | Shape and notes |
|---|---|---|---|---|
| `10/00F2` | Tom | 45 | 236 | **No noise.** Triangle rising 70 Hz every 5 ms for 25 ms, from 525, about 1,660 or 2,358 |
| `80/0327` | Closed hi-hat | 42 | 48 | Steady noise at 2,804 |

### Turbo Outrun

320 hashes, a limited selection, as its samples would give many more. The only tune so far with kinds 1 and 3 together.

On the voices, in subtunes 1 and 2:

| Signature | Drum | MIDI | Hits | Shape and notes |
|---|---|---|---|---|
| `00/00A9`, `00/0089` | Closed hi-hat | 42 | 122, 9 | `–NTTT`: no waveform, then **one update of noise at 3,745**, then the bass note |
| `40/00AA` | Closed hi-hat | 42 | 78 | `TNTTT`: the same tick, on a bass note |
| `80/00E8`, `80/00A8`, `80/0068`, `80/0038` | Closed hi-hat | 42 | 60, 50, 40, 10 | `NNNNN` at 2,540. One sound at four sustain levels, so four volumes |
| `80/AC0C` | Snare | 38 | 11 | `NNNNN` at about 3,200, with a slow attack |

Samples, all named by ear. Their measurements are [below](#naming-volume-register-drums).

| Sample | Window | By ear | MIDI |
|---|---|---|---|
| 1 | `865434A35563` | Hi-hat | 42 |
| 2 | `8A683A757536` | Kick | 36 |
| 4 | `A875486ECEDA` | Snare | 38 |
| 3 | `89A974444578` | Tom | 45 |
| 6 | `88BB44577768` | Snare | 38 |
| B, C | `887778888B84`, `88BBBAB9BBB9` | Kick, snare | 36, 38 |

**Deliberately not mapped, and never to be muted:** 5 (bass, `86987799ACD9`), 7 (cowbell playing a small tune, `8974998748B7`) and 14 (a longer sound, once in each tune). The owner called these "kind of essential".

Not done: subtune 3's drums on the voices, and the disk version of the game.

### Arkanoid

285 hashes. No drums on the voices. Approved by ear: subtunes 1 and 2.

| Volume step | Drum | MIDI | Length | Rate |
|---|---|---|---|---|
| 1 | Kick | 36 | 18 ms | 170 Hz |
| 13 | Kick | 36 | 23 ms | 1,210 Hz |
| 14 | Snare | 38 | 18–32 ms | 540–640 Hz |
| 13, second value after about 40 cycles | Low wood block | 77 | 20 ms | 1,670 Hz |
| 5 | High wood block | 76 | 15 ms | 3,080 Hz |
| 8 | Closed hi-hat | 42 | 14 ms | 4,120 Hz |

The two wood blocks are the run that opens subtune 1.

### Zoids

78 hashes. Approved by ear on the board, 28 December 2026: subtune 1, first 50 seconds ("sounds awesome"). Rob Hubbard, `$1000`.

| Signature | Drum | MIDI | Hits | Shape and notes |
|---|---|---|---|---|
| `40/0CCD` | Kick | 36 | 141 | `TNNTT` on every bass note, mostly 49 and 98 |
| `40/070A` | Steady toms | 50, 47 | 154 | `TNNTT`, the tone **not** falling: 196 and 147. `fhi` 9 to 12 is the low one. From 16 seconds on |
| `80/0B0C` | Snare | 38 | 78 | `NNNNN` at 262 or 208, jumping an octave for two updates |
| `80/090A` | Snare | 38 | 53 | The same at 659 |
| `40/0A0A` | Falling toms | 48, 45 | 41 | `TNNTT`, the tone falling 247 to 172 or 208 to 132. `fhi` 13 is the low one |

Hits are for the first 100 seconds. The player sets the envelope after the gate, so nothing can be muted. `40/0CCD` and `40/070A` are also notes of the tune and are marked `layered`.

**The steady toms came from the score.** By sound alone they were taken for toms, then for a second snare. Rob Hubbard's own orchestral arrangement ([8-Bit Symphony conductor's score](https://www.8-bit-symphony.com/uploads/1/2/2/1/122125432/0_18_zoids_-_conductors_score.pdf)) gives the tom-toms the same rhythm: high, high, low, high on beats 3, 3½, 4 and 4½, from bar 17. The cellos double it at the same pitches (G, G, D, G), so on the C64 one sound is both drum and bass line. Its snare and bass drum also fall on the C64's beats. An arrangement is not a transcription, but where one exists by the composer it can settle what a sound was meant to be.

The toms have notes of their own so that the steady ones can be turned down in the drum kit: the board can't yet play one drum more softly than another.

## Fifteen more tunes

Recorded in VICE on 26 December 2026: every subtune, 120 seconds each, run through the board's learning code. Only the first minute of three has been heard so far: Last Ninja 2 subtune 4 ("sounds ok I think"), Bionic Commando subtune 8 (below) and Sanxion subtune 1. The counts are from before the snare fix [below](#how-close-it-is-today). "Sent" is what the code would play, not what is right. Of these, only [Zoids](#zoids) is in the library.

| Tune | Sent | What the drums are | Check by ear |
|---|---|---|---|
| Last Ninja 2 | 10,976 | A noise tick at about 1,930 or 3,600 on bass notes; snares whose tone falls 267, 221, 176 between noise at 733 and 492; a falling kick `10/0900` | Up to 90% of a subtune's notes are sent. Are all the ticks wanted? |
| Bionic Commando | 5,232 | Mostly a tick at 3,848 on the first update of a note; steady noise `80/070F` at 800 | Ticks on melody notes. 42% of the hits go through the filter. |
| Ghouls 'n' Ghosts | 1,290 | One update of noise, then a tone, at several pitches | Whether these are drums or just the attack of a note |
| Sanxion | 1,227 | Tick at 987 on bass notes `40/0FF9`; snares taking turns `10/0B03` and `10/0909`; filtered noise `80/0507` | Snares confirmed: mostly the noise, with a low tone adding a soft thump. `80/0507` is probably a hi-hat, played in pairs between the snares. |
| Delta | 1,078 | Tick at 739 on bass `40/0CC9`; a snare taking turns `10/0F09` | All in subtunes 12 and 13. Nothing found in the other 11. |
| Cybernoid II | 942 | Tick at 3,770 on bass `40/0889`; a falling kick `10/00A8`; a snare taking turns `10/00A9` | |
| Ocean Loader 4 | 563 | `80/006A`, noise then a tone jumping an octave; `40/00E7` and `80/00E7` | `80/006A` is called a kick and measures more like a snare |
| Zoids | 429 | Snares `80/0B0C` and `80/090A`; `40/070A` and `40/0CCD`, two updates of noise in a note | Learned, `40/070A` was called hi-hat 73 times and kick 92. It is a tom: now [mapped](#zoids) |
| Last Ninja | 405 | Tick `40/190D`; a snare taking turns `10/192C` | Few drums: 405 of 9,776 notes. `40/195B` has noise in 384 notes and is taken for melody |
| International Karate | 404 | Tone, two updates of noise, tone: `20/090A`, `40/0A08`, `40/0A0A`; snare `80/0F0B` | All but the snare are called hi-hats |
| Cybernoid | 272 | Kick and snare on one signature, `10/08D8`, told apart by the noise's pitch | The kick was already right by ear |
| Parallax | 77 | None with noise. `40/11A9` is a pulse tone sliding over 18 pitches | Probably a false match: a slide, not a tom |
| Ocean Loader 3 | 2 | `80/090A`, filtered, 4 notes | Nearly no drums |
| Ocean Loaders 1 and 2 | 0 | No noise on any voice | Nothing to map |

**Bionic Commando subtune 8, by ear:** the 20 ms of noise that starts each note is "just noise", part of the note and not a drum of its own. The owner's suggestion is to play both here: keep the original and add the hi-hat on top. So a tick like this must not be muted or replaced, even if drums are muted elsewhere.

**International Karate, by ear on the board (28 December 2026):** "sounds good" as learned, nearly all hi-hats. Nothing is muted, as its player sets the envelope after the gate.

**IK+ subtune 1** (not one of the 15; Rob Hubbard, `$E000`–`$F184`, under the KERNAL), by ear on the board: approved exactly as learned, so it needs no map. In 90 seconds:

| Signature | Drum | Hits | Shape |
|---|---|---|---|
| `40/09C8` | Kick | 456 | Two updates of noise at about 1,090 before nearly every bass note, from 31 seconds on |
| `10/08D8`, `10/09F8`, `80/0505` | Snare | 210 | Triangle, noise, triangle, pulse, then noise. `80/0505` starts with noise |
| `00/09C8` | Closed hi-hat, or snare | 134 and 104 | Opens the gate with no waveform. The hi-hats are only in the first 17 seconds |

The burst before each bass note could be a kick or only the bass's attack. The owner compared both: "with the kicks sounds better". That is the opposite of Bionic Commando's tick, one update long and on melody notes. Muting works in this tune, on every drum. Its other two subtunes have no drums.

**None of the 15 uses the volume register for drums.** Of the 35 tunes recorded earlier, only Turbo Outrun and Stormlord do (Stormlord: 92 bursts, not studied). So sounds on the voices matter most.

**Room for them:** their fingerprints add up to about 4,000 hashes, and 818 are free. The Ocean Loaders 1 to 3 and Parallax may not need a map at all. Keeping about 50 hashes for each of the rest should fit, and by calculation is still enough: 76% to 87% of a tune's hashes were found in the disk versions of Commando and Armalyte, and a match needs 20. That is not tested. The Last Ninjas have a lot of music, so check first whether the games load it one level at a time.

## A few shapes cover nearly everything

Signatures hardly ever repeat between tunes, but what the sound *does* repeats all the time. Every hit falls into one of six shapes:

| Shape | Looks like | Mapped tunes | 15 new tunes | Usually |
|---|---|---|---|---|
| A. Noise only | `NNNN` | 41% | 11% | Snare, or hi-hat when bright and short |
| B1. One tick on a note | `NTTT`, `TNTT` | 12% | **60%** | Hi-hat, with a bass or melody note under it |
| B2. Longer noise on a note | `NNTT`, `TNNT` | 26% | 6% | Kick in Armalyte; uncertain in others |
| C. Taking turns | `TNTN`, `NTTN` | 15% | 19% | Snare |
| D. Noise, then a falling tone | `TNT↘` | 2% | 4% | Kick or tom |
| E. No noise, a fast slide | `T↗` | 4% | Under 1% | Tom (Wizball). Parallax is a likely false match |

These are shares of the hits sent by the learning code: 5,217 in the mapped tunes and 22,897 in the new ones. Last Ninja 2 alone is nearly half of the new ones.

What else holds across all the tunes:

- **The noise comes within the first three updates**, and in the second one for more than half of the new hits. A drum can never be judged from its first update alone.
- **The hard question is shape B1, not the kick or snare.** Is the tick a hi-hat, or only the attack of a note? In R-Type the owner liked such clicks as drums. In Bionic Commando they are part of the note, and best with the original kept. A high share is not a fault in itself: in Armalyte's approved subtune, 78% of the notes are drums.
- **Shape C is almost always a snare.** The rules now rely on this. Its form is often noise, a falling tone, then noise again, at nearly the same pitches in Last Ninja 2, Stormlord and Turbo Outrun's third tune.
- **The same drum can be on two voices at once**, as in Cybernoid II (90 times). It is sent as [one harder hit](#how-close-it-is-today). Check the names first: most of Last Ninja 2's doubles were a snare and a hi-hat wrongly called a snare.
- **Filters matter in a few tunes only:** part of the drums in Bionic Commando (42%), Sanxion (27%) and Ghouls 'n' Ghosts (23%) are filtered, and nearly none elsewhere.

## Future: learning the drums live

**The goal:** play any tune, with no map, as well as the approved maps do. Maps would then only be needed to correct or override it.

A first version exists: [sidLearn.h](src/midi/sidLearn.h), the **Unknown tunes** setting, off by default. It watches each note for 80 ms, keeps the last 32 notes of each sound, applies the rules above, and sends the sound from then on. It covers **kind 1 only**.

### How close it is today

This is the board's learning code run on the Mac over the recordings, compared with the maps. It is a flattering test, since the rules were developed on the first four of these tunes. "Late" includes the first note or two of each sound, which it always needs to hear first.

| Tune | Drum notes | Right drum | Wrong drum | Missed or late | Other notes sent |
|---|---|---|---|---|---|
| Armalyte | 2,700 | 2,638 (98%) | 0 | 62 | 0 of 667 |
| Commando | 539 | 507 (94%) | 0 | 32 | 339 of 3,831 |
| Monty on the Run | 1,082 | 1,048 (97%) | 16 | 18 | 20 of 3,218 |
| Wizball | 284 | 280 (99%) | 0 | 4 | 0 of 9,528 |
| Turbo Outrun, voices only | 380 | 362 (95%) | 0 | 18 | 7 of 637 |
| **All** | **4,985** | **4,835 (97%)** | **16** | **134** | **366 of 17,881** |
| Arkanoid; Turbo Outrun's samples | All | None: not attempted | | | |

"Other notes" are any that the maps leave out, so some may be real drums that nobody has judged. SID_ANALYSER.md quotes 169 for four of these tunes, from an earlier comparison that counted differently; compare new results with a rerun, not with either number. On 14 tunes nobody had tuned it for, it found 87% of the drum notes, against labels that were made by hand and not checked by ear.

**Fixed on 26 December 2026: noise and tone taking turns is a snare.** The owner heard that Sanxion's first snares were missing. The code had known they were snares from the first hit, but waited for 8 notes in case they were a melody. Now this shape is trusted after one hit, and it outranks the tom rule. Sanxion misses 2 snares instead of 16, and Armalyte's main snare is no longer called a tom (102 times before). Over all the recordings, no more notes outside the maps were sent. R-Type's drums, approved by ear, are unchanged.

Also fixed that day, after listening to Last Ninja 2:

- **Noise cut off after one update is a hi-hat**, whatever its envelope. `80/0A00` was called a snare. The noise must really stop: Bionic Commando's `80/070F` is written once and left on.
- **A tom roll is judged by its instrument, not by each pitch.** `10/0A00` slides down from many pitches, each heard only once or twice, and a few were sent as kicks. After three pitches the whole instrument counts as toms, high to low.
- **The same drum on two or three voices at once is one harder hit** (the owner's idea): velocity 119 or 127 instead of 100. Such hits come within 1.75 ms of each other, and the next real hit is 17 ms away at the earliest, so the board waits 1.8 ms. Two different drums at once are both sent. This applies to the mapped tunes too, but not to volume register drums.

**What is wrong, sound by sound:**

| Problem | Where | Likely fix |
|---|---|---|
| Toms are never named right: 16 of 26 sent as a kick, the rest missed | Monty `40/060A` | Three pitches make them toms, but there are too few hits before the fill is over. Rename once a third pitch is heard, and remember it for next time. |
| Melody notes taken for drums | Commando `40/064B` (167), `14/0DFB` (79), `40/096B` (23) | Wait for more evidence when a tone follows the noise at several pitches |
| Noise sounds that are in no map | Commando `80/0700`, `84/0600` (35 each), Monty `80/0200` (20) | Listen first: they may be real drums or effects |
| The first hits of each sound are lost | All | [Remembered](SID_ANALYSER.md#remembering-a-learned-tune) for the next time it plays |

### Naming volume register drums

*Finding* these is easy: in Arkanoid, every burst is a drum. *Naming* them is the open question. The table measures each sound without knowing its name: its length, and how often the wave crosses its average, turned into Hz, in the first 15 ms and from 15 to 60 ms.

| Turbo Outrun sample | Length (up to 200 ms) | First 15 ms | 15–60 ms |
|---|---|---|---|
| 1 hi-hat | 17 ms | 1,137 Hz | – |
| 2 kick | 72 ms | 367 | 123 |
| B kick | 200 ms | 669 | 290 |
| 4 snare | 179 ms | 401 | 838 |
| C snare | 200 ms | 805 | 837 |
| 6 snare | 199 ms | 303 | 379 |
| 3 tom | 145 ms | 303 | 312 |
| 5 **bass, not a drum** | 120 ms | 340 | 324 |
| 7 **cowbell, not mapped** | 115 ms | 1,838 | 1,003 |

What this suggests:

- **Hi-hats:** Turbo Outrun's is much the shortest sample. Arkanoid's has the highest rate, but its length says nothing, as all six of its drums are short.
- **Kicks** in Turbo Outrun fall to less than half their rate. Arkanoid's step 1 is simply very low.
- **Snares** 4 and C end near 840 Hz, above both kicks. Snare 6 doesn't.
- **The bass, the tom and snare 6 can't be separated** by these two numbers. A recorded bass note was in fact first mistaken for a tom.
- **Arkanoid's step 13** measures 1,210 Hz but is approved as a kick. Rate alone would get it wrong.
- **Several speeds** suggests a tuned instrument, like the cowbell. It isn't proof: snare 6 has two speeds.

So kick, snare and hi-hat may be learnable, but this is only nine samples and six generated waves. When it can't decide, it should **send nothing**. The original sound still plays, and playing both was the owner's preference anyway.

### Matching against General MIDI sounds

Two ideas from the owner, tried on the sounds already named by ear:

1. Compare a sample's spectrum (FFT) with real General MIDI drums.
2. For sounds on the voices, skip the FFT. The registers already say what the sound is made of, so rebuild it from them and compare that.

The reference was the drum kits in macOS's own General MIDI sound bank: 88 sounds, 68 of them kicks, snares, hi-hats and toms. The voice sounds were rebuilt from waveform, pitch, pulse width and envelope, without the filter. "Broad character" is five numbers: brightness, noisiness, length, how the pitch falls, and the share of bass. It leaves out a steady note under the drum.

| Compared with | 23 voice signatures right | 7 samples right |
|---|---|---|
| General MIDI, full spectrum over time, nearest sound | 7 | 3 |
| General MIDI, broad character, nearest sound | 6 | 3 |
| The same, with brightness judged against the rest of the tune | 9 | 3 |
| **C64 drums named by ear in the *other* tunes**, broad character | **16** | 3 |
| The same, with brightness judged against the rest of the tune | 16 | 5 |
| The present rules, most common name (tuned on four of these five tunes) | 22 | Not attempted |

The answers:

- **An FFT against General MIDI does not work well**, for samples or voices. Real hi-hats are far brighter than C64 ones, C64 snares are often low noise, and `$D418` samples hold little above 3.5 kHz. Even among themselves, only 42 of the 68 real drums were nearest to one of their own kind.
- **The second idea is right about the method.** Everything needed is in the registers, which costs far less than an FFT on the board. The shapes above are that idea in its simplest form.
- **The reference should be C64 drums, not real ones.** Every sound named by ear makes it better.
- **It isn't ready to be a second opinion.** On the 15 new tunes it agrees with the present rules for only 41% of the hits checked. Nobody knows yet which is right, though for Last Ninja 2's snares the rules look right and the comparison doesn't. Shape should come first, with the comparison used only inside a shape.
- **General MIDI could still help afterwards**, to choose *which* snare, tom or hi-hat of the kit suits a sound once its kind is known. Not tried.

These are small numbers, and the five measures were chosen by hand, so treat them as a direction and not as proof.

### Suggested stages

Each one is useful without the next.

1. **Fix the voice rules, shape by shape.** Work through the table of problems above. Decide the shape first and the drum second (done for shape C and for tom rolls). Then listen to the new tunes, above all to shape B1.
2. **Learn generated waves (Arkanoid).** Only worth doing for a few tunes. Treat each step, plus a time group, as a sound. Name it from its rate, as its length won't help. Only accept a tune as this kind if its bursts are short and a few steps repeat, since speech and samples also use this register.
3. **Learn stored samples (Turbo Outrun).** Pick candidate windows by their hash, the same trick as the tune search, so that the same place is chosen in every hit. A window that keeps coming back marks a sample. Name it by comparing it with C64 samples named by ear, and stay silent when unsure.
4. **Remember what was learned (done).** Known by the player's code in RAM, written to flash in a reset: [how it works](SID_ANALYSER.md#remembering-a-learned-tune).
5. **Turn learning into maps.** Export the learned sounds and hashes over the console as a draft `.map.json`. A person listens, corrects it, and it goes into the UF2. This speeds up mapping even if stages 2 and 3 disappoint.
6. **Send the loudness.** Turbo Outrun plays one hi-hat at four sustain levels, and all are sent at velocity 100. The envelope is known when the hit is sent.
7. **Use the beat as evidence.** Drums repeat on a regular grid, and effects don't. Not tried. It may help with doubtful sounds and with game effects.

### When could it replace the maps?

These are proposed limits, not agreed ones. Measure on the mapped tunes **and** on tunes never used for tuning, with labels checked by ear.

| Measure | Target |
|---|---|
| Drum notes sent, after a sound's first two hits | 98% |
| Of those, the right drum | 98% |
| Notes sent that are not drums | Under 1% of the other notes |
| First hits on a remembered tune | Same as a map |
| Unsure sounds | Silent, never guessed |
| Effects during real games | Measured; no limit set yet |

**What learning can't decide:** taste. That Arkanoid's run should be wood blocks, that the cowbell stays on the SID, or that R-Type's clicks sound good as drums were all choices made by listening. Keep maps as an override, and always let a map win. Silencing the wrong sound is worse than missing a drum, so a learned sound is muted only when every note that starts like it is a drum. If some are melody, it plays on both ([how muting works](SID_ANALYSER.md#drums-on-the-sids-voices-a-silent-waveform)).

### Limits on the board

- **Memory:** the drum tables, the learner and the output queue are in `cartSram`, `0x3620`–`0xB000`, with the mute's tables at `0xB6F0`. The top of [midi.cpp](src/midi/midi.cpp) has the whole map. The learner takes 15.8KB and the maps 15.2KB.
- **Time:** it runs in a core 1 interrupt. One judgement takes up to 33 µs. Do one at a time, as now.
- **Code:** it is copied to SRAM, so it must not call outside itself or use tables in flash. [midicheck.py](tools/midicheck.py) checks this.
- **1MHz timing** depends on where code sits in memory. Run [layoutcheck.py](tools/layoutcheck.py) after any firmware change.
- **Not with 80 columns:** SID capture is off in that mode.

## Working on this

| To do this | Use |
|---|---|
| Draft a map from VICE recordings | [sidmap.py](tools/sidmap.py), then a `.review.json` for corrections made by ear |
| Hear a tune with its drums replaced | [sidlisten.py](tools/sidlisten.py) for maps, [sidlearn.py](tools/sidlearn.py) for learned drums |
| Add the tune's fingerprint | [sidtune.py](tools/sidtune.py) |
| Try a new map without a new firmware | `tools/sidmapc.py --upload` |
| Test the board's code on the Mac | [test_siddrums.cpp](src/tests/test_siddrums.cpp): `trace` for maps, `learn` for learning |
| Test on the board | [siddrumtest.py](tools/siddrumtest.py), with `--unknown` for learning |

**Muting drums in a recording:** `sidlisten.py` silences an instrument in the tune's data, which fails when a drum shares its instrument with a bass (Last Ninja 2). What works instead is to edit the recorded SID writes: take the noise out, keep the note under it, drop the repeated writes, and play the result with a small PSID player that sends one update a frame. 50 to 60 seconds fit in the C64's memory. It is only a scratch script so far, and only for making recordings.

**Lessons that cost time:**

- **Let the owner listen.** Every tune had something that the numbers missed. Mute the original drums in the recording, or it's hard to tell what is being replaced.
- **Record whole tunes.** Instruments that enter late are missed otherwise.
- **Keep some tunes back** for testing. Rules always look good on the tunes that shaped them.
- **Look at what a sound does, not at its settings.** Exact envelopes hardly ever repeat between tunes, but the shapes do.
- **Keep HVSC files, recordings and samples out of git.** Maps hold only hashes, settings and 12-value windows.
