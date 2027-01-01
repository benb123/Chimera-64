# Chimera-64 SID Analyser

**SID drums work on the board, with maps for seven tunes. SID Direct is a proposal. Updated 29 December 2026**

Play external MIDI instruments along with the C64's own music. The board listens to what the program writes to the SID and sends it out as MIDI while the C64 plays. There are two ways to do it:

| | SID drums | SID Direct |
|---|---|---|
| **Sends** | The music's drums, on channel 10 | The three voices: notes, pitch, pulse width and filter, on a channel each |
| **Knows the tune?** | Yes, from a drum map. Or it learns the drums while they play | No, and needs no map |
| **Best for** | A real drum kit behind game music | Live playing, sound design, and any program that makes sound |
| **Status** | Built | [Proposed](#sid-direct) |

The MIDI always follows the C64. If the game pauses, changes level or restarts the music, so does the MIDI. No MIDI sequence is stored or played back.

[SID_DRUMS.md](SID_DRUMS.md) has how each kind of drum is detected and every stored signature.

## No software in the middle

**The cart does everything itself.** Recognising the tune, matching, learning, settings and sending all happen on the Chimera-64. It plays straight into whatever is connected:

```text
C64 with Chimera-64 --+-- USB-C ------------------------------> Mac, PC or iPad: GarageBand or any music program
                      +-- serial header, MIDI circuit, DIN ---> synth or drum machine
                      +-- USB-C, powered hub -----------------> USB synth or keyboard   (not built)
```

A computer is one of the instruments, with only its music program running: the board is an ordinary USB MIDI device there, with no driver, script or bridge. It is never needed to set up, translate or pass on the MIDI, and with a hardware synth there is no computer at all. So:

- Every setting is in the boot menu and saved on the board. The console is for development only.
- No feature may depend on a helper program.
- **Development is different.** Whoever works on this may put a program in between: to watch or log the MIDI, compare it with VICE, or try a map before it goes on the board. The [debug probe route](#debug-probe-development-only) is one. Such tools stay in `tools/`, and a player never needs one. A feature counts as finished only when it works without them.

| What a player needs | Today | Still to do |
|---|---|---|
| Choose the port, SID drums, unknown tunes, Both or MIDI | Boot menu | |
| Play GarageBand or another music program over USB-C | Works, plugged straight in: *heard* with several tunes | |
| Play a DIN synth or drum machine | The board sends it, *tested* at the pins | The MIDI circuit is drawn but not built, and no instrument has been tried |
| Play a USB synth or keyboard | Plugged in through a powered hub: [tested](#usb-c-midi-keyboards-synths) with one device, not yet a real instrument | Try it with a hub, keyboards and synths |
| Play tunes with no map | Learning, if turned on. It [remembers them](#remembering-a-learned-tune) at the next reset, and the menu can clear them | Saving without a reset |
| Test the connection | [The drum check](#the-drum-check) at each start | |
| See the status | The [last tune](#the-last-tune) on the MIDI page. More with `!midi` | |
| Get the drum maps | In the firmware's file, so every update brings the latest | [Load new ones from the C64](#getting-maps-onto-the-board) |

Installing or updating the firmware still takes a computer, as it does for the rest of the board.

## Settings

In the boot menu, on the **MIDI** page, saved with the other options. The page is shared with the [C64 MIDI interfaces](USER_GUIDE.md#midi).

| Setting | Values | Default | Status |
|---|---|---|---|
| MIDI port (one at a time) | Off, Serial RX/TX, USB-C to computer, USB-C MIDI (keyboards, synths) | Off | Built |
| MIDI source (one at a time) | A C64 interface (Sequential, Passport, Datel, Namesoft, Maplin, Moog or Kerberos), SID drums, SID Direct | C64 interface | Built, but for SID Direct |
| SID drums: the C64's own drums | Both, MIDI | Both | Built (`D`) |
| Unknown tunes | Off, On (learn the drums while they play) | Off | Built (`U`) |
| Learned tunes | How many there are; forget them all | Kept | Built (`F`) |
| Sampled drums (volume register) | C64, MIDI, Both, Mute | Both | Proposed. They always play on both now |
| Drum channel | 1–16 | 10 | Proposed. Fixed at 10 now |
| SID Direct's settings | [Below](#direct-settings) | | Proposed |
| Drum check (a line of its own in the menu) | On, Off | On | Built |
| Last tune | What the board made of it | | Built |

What happens to a drum on the C64:

| Value | Original drum | Sent to MIDI |
|---|---|---|
| C64 | Plays | No |
| MIDI | Muted if [that can be done](#drums-on-the-sids-voices-a-silent-waveform) | Yes |
| Both | Plays | Yes |
| Mute | Muted | No |

- With MIDI, a drum that can't be muted is still sent, so it is doubled.
- With the port off, another source, or an unknown tune that isn't being learned, the original drums play whatever the setting.
- If the selected port is disconnected, stop and show it. Never switch to another port.

**The status** should show the port, the tune found, hits sent, drums that can't be muted, dropped events, and whether maps are installed. The menu comes before any music plays, so keep the last run's figures through a C64 reset and show those.

### Where it works

- One SID, in the active 6510 and 65816 modes, at 1MHz and turbo.
- Not with 80 columns, passive mode, the Final Cartridge III, EasyFlash or Simons' BASIC. The menu must say so when they conflict.
- SID drums also need the tune's data in C64 RAM. SID Direct doesn't.

Later: [more SIDs](#more-sids), [chords and octaves](#chords-and-octaves), music read directly from cartridge ROM, and passive mode. Not planned: recognising recorded speech or music samples, MIDI clock and automatic patch selection.

## MIDI ports

Only one MIDI port is active at a time. **MIDI port** selects where the MIDI goes, and **MIDI source** what makes it: a C64 program using an emulated MIDI cartridge, the SID drums, or SID Direct. Any source can use any port. All three are equal targets, and none needs helper software.

| MIDI port | Connects to | Extra hardware | Console |
|---|---|---|---|
| Off | Nothing | None | USB-C and debug probe |
| Serial RX/TX | Synths, drum machines and keyboards with the large 5-pin DIN plugs, at 31,250 baud | Optocoupler on MIDI IN, driver on MIDI OUT | USB-C only |
| USB-C to computer | A Mac, PC or iPad. The board is a USB MIDI device named Chimera-64. | None | USB-C and debug probe |
| USB-C MIDI (keyboards, synths) | USB synths and keyboards. The board is the USB host. | Powered hub, and a USB-C adaptor if its plug is USB-A | Debug probe only |

- The RP2350B has one USB controller, so it is either a device or a host, never both.
- MIDI IN goes to the C64 program when the source is a C64 interface. SID drums and SID Direct only send.
- If the probe is disconnected, USB-C MIDI leaves no console. The boot options menu must still be able to change the port.

### Serial RX/TX

**Plays hardware synths, with no computer at all.** Uses GPIO 14 (TX, MIDI OUT) and 15 (RX, MIDI IN), which are also the debug probe's serial pins. The interfaces and the SID drums both work on it. Tested at the pins, not yet with instruments.

- It is 3.3V logic and needs a MIDI circuit. One is drawn, with a breakout for it, but not yet laid out or built.
- Other devices want the same pins: a WiFi module, a modem, the debug probe. The breakout uses GPIO 7 to choose which one is connected. The firmware must select the MIDI slot when this port is chosen, and only then. That is still to be written.

### USB-C to computer

Done (`src/midi/midiUsb.cpp`), for the C64 interfaces and the SID drums: tested both ways with a Mac. Plug the board in, and GarageBand or any other music program plays and records it directly. Nothing else runs on the computer.

- It is a USB MIDI device beside the serial console, with its own USB version number, so that the Mac does not use a remembered description of the old one.
- The MIDI part runs from flash, with its buffers outside `.bss`: the USB code's own SRAM layout is frozen.
- The board joins the USB bus only once core 1 answers it, just before the C64 starts. Joining earlier, at the start of the boot, made the Mac give up on the port now and then.

### USB-C MIDI (keyboards, synths)

Done (`src/midi/usbHost.c`): plays USB synths with no computer, and lets a USB keyboard play the C64. Tested with one device, a Pico 2 that sends back what it gets (`src/tests/usbmidiecho`). A hub and real instruments are still to be tried.

- **Power:** a powered hub supplies the instruments, not the C64.
- **Driver:** TinyUSB 0.17's host part, built a second time beside the device part, with a small MIDI driver. Standard USB MIDI devices only.
- **Several devices:** up to 4. MIDI OUT goes to all of them, and their MIDI IN is merged.
- **Memory:** its code is copied from flash to the cartridge memory block at boot. Run from flash, it pushed the 80 columns' code out of the cache, and lines were late. With the SID drums, which use that memory, it stays in flash: they don't run with the 80 columns.
- **Checked** with MIDI both ways at full speed and the 80 columns on, at 1MHz (6510) and 20MHz (65816): no late lines in 30 seconds each, and no wrong bytes ([midi80.py](tools/midi80.py)).

### Debug probe (development only)

Not a MIDI port, and not a way to use the feature: it needs a program on a computer. The board streams the captured SID writes, and [tools/c64midi.py](tools/c64midi.py) matches them on the Mac and plays them through a virtual MIDI port. It is kept for trying a map before it goes on the board. It finds the tune with `!sid scan` and [tools/sidtune.py](tools/sidtune.py).

It shares its pins with Serial RX/TX. Only one program can open the probe's serial port, so close `tools/c64midi.py` before using `tools/c64term.py`.

### All ports

- A key on the MIDI page plays a short drum pattern on the selected port, to check the connection without a tune. (Now only `!midi test` on the console.)
- If nothing is connected, or the other end stops reading, discard events rather than hold up core 1. Send releases for active notes when it returns.
- Drum notes use General MIDI numbers, so a drum machine or synth with a General MIDI kit on channel 10 needs no setup. Others need their notes assigned once.
- GarageBand plays whichever track is selected and does not choose drums from channel 10. Select a drum kit track first.
- Check that a recording in GarageBand has the same notes as the board's own count, with none missing, late by more than 5 ms or left on.

## SID drums

1. **When music starts:** the board hashes the C64's memory and looks the hashes up in its database to find the tune.
2. **While it plays:** it matches each new note's SID settings against the tune's small **instrument map**, and sends the mapped MIDI note.
3. **If the tune isn't known:** with Unknown tunes on, it [learns the drums](#learning-on-the-board) from how the notes behave.

The maps are made ahead of time, in development: each tune is run in VICE, its sounds are sorted into drums and other instruments, and the result is reviewed by ear. The board only does lookups.

| Situation | Behaviour |
|---|---|
| Tune in the database | Mapped drums play |
| Tune not in the database | Silent, or learned with Unknown tunes on, and remembered for the next time |
| Sound not in the tune's map, such as a game effect | Ignored |
| A sound effect takes over a voice | The notes it replaces are lost, as they are on the SID |

Later: bass and lead from the maps, as roles with rules of their own. Until then, SID Direct sends those voices as they are.

### The instrument map

One map covers a whole tune file, including its subtunes, so the board does not need to know which subtune is playing. If two subtunes use the same signature for different instruments, the builder reports a conflict.

| Part | Contents |
|---|---|
| Header | Tune ID, map version, PAL/NTSC, flags |
| Fingerprints | Hashes of several short pieces of the tune's memory |
| Instruments | For each: signature, any extra check, role, MIDI drum note or melodic instrument ID, velocity. Toms can have a different note for each starting pitch. |

#### Signatures

The basic signature is how a sound starts: its waveform and control bits, attack/decay and sustain/release. Each field has a mask, so fields that vary can be ignored.

#### When two instruments look the same

Different instruments can share a basic signature. For example, a tom and a bass may start with the same waveform and envelope and differ only in how the pitch moves afterwards.

**Finding the clash.** The builder compares the whole of every note that shares a signature: waveform sequence, pitch movement, pulse width and length. If the notes fall into distinct groups, the signature is ambiguous. If the groups have the same MIDI mapping, no action is needed. Otherwise it adds the first check below that separates them:

| Order | Extra check | Extra delay | Limit |
|---|---|---|---|
| 1 | Starting frequency range | None | Suits fixed-pitch drums. Melodic ranges can overlap. |
| 2 | Player's instrument number, read from `ram[]` | None | Needs an address for each tune, and a player that keeps the number in memory |
| 3 | Starting pulse width, filter routing or voice number | None | Accept only if consistent through every subtune |
| 4 | Waveform or pitch change at the next update | One player update | Adds about 20 ms for a player that updates once per frame |

Check 2 uses the player's own record of which instrument is playing, so it can separate sounds whose SID settings are identical. The builder finds the address by looking for a byte, for each voice, that always agrees with the note groups at the moment a note starts. The map stores the address and the expected values. A game's copy may keep this number at a different address, and parts of a tune can be moved by different amounts, so store an address for each known version. Confirm that the value is still valid when the board reads it, especially in turbo.

**If they still cannot be separated:** when every candidate is a drum, the map may name one shared drum sound to send. Otherwise send nothing and count the note as ambiguous. The builder lists these cases for review.

The reverse also happens: one instrument may produce several signatures, for example when the player changes its envelope. Those entries share an instrument ID.

#### Layered sounds

One signature can produce two events. Some players start a bass note with a drum sound on the same voice, and that should trigger both. A melody note may also start with noise that is not meant as a drum. The builder separates them by the pitch of the noise: fixed for a drum, following the note for a melody. Melodic ones are listed for review and not played as drums.

### Recognising the tune

The active modes keep a copy of the C64's RAM in `ram[]`, so finding a tune needs no extra bus access.

1. **Scan** when SID activity starts after silence. Run a rolling hash over a 32-byte window, one byte at a time through memory, a few bytes per step on core 1.
2. **Select** about 1 in 32 positions, using the hash value itself. The same data is then selected wherever it sits in memory.
3. **Look up** each selected hash in a sorted index (in SRAM in the first version, copied from flash at boot).
4. **Accept** a tune when enough of its hashes match and it is clearly ahead of any other candidate.
5. **Load** its map into SRAM, so playing needs no flash reads.
6. **Rescan** after a reset, or when too many notes stop matching the map. Release active notes when the tune changes.

The builder must choose hashes of data that:

- does not change while the tune plays, checked over every subtune
- is not shared with other tunes, since many tunes use the same player code
- is song data in preference to code, since code changes when a tune is relocated

Hashing whole 256-byte pages is not enough. The disk versions of Commando and Armalyte hold their music at offsets that are not whole pages from the HVSC version, and no page matched. A map can hold hashes from several versions of a tune, including ones captured from the game on the board.

### Drums in the volume register

Some players make drums by writing a generated wave to the volume register, at about 7kHz in Arkanoid. A drum is then a burst of `$D418` writes, not a note on a voice.

- Start a burst after a gap of about 1 ms with no volume writes.
- Identify it by the **step between the first two values**, modulo 16. The first value alone does not work, because the wave's starting phase varies. Two drums can share a step, and the time between those values then separates them.
- Use the burst's length only for review on the host, since it is not known when the drum starts.
- Send every burst as a hit, even when the same drum repeats after 20–40 ms. End the previous note first.
- Reduce bursts to one event in the capture path. Queuing every write would add about 7,000 events a second.

### Replacing the C64's own drums

This is the only part of the feature that changes what the C64 plays, so it happens only when MIDI or Mute is selected for that kind of drum. The two kinds of drum need different methods.

#### Sampled drums: hold quick volume changes

**Not built.**

Pass a new volume to the SID only when it has not changed again for 10 ms. A drum writes a new value about every 0.14 ms, so none of it gets through, and the music keeps its normal volume. Nothing in the C64's memory is changed.

- Dropping only the writes that come soon after another is not enough: the first write of each burst would still get through and leave the volume wrong.
- Apply the rule to the volume bits only. Pass filter mode changes in the upper four bits straight away.
- A normal fade is delayed by 10 ms, which should not be noticeable.
- Use it only while a tune whose map lists volume register drums is playing. The same technique is used for speech and other samples, which must not be silenced.
- Send the held value from the CPU core between instructions, once its time has passed.
- This holds back writes, so test its effect on timing separately from capture.

#### Drums on the SID's voices: a silent waveform

**Built** ([sidMute.h](src/midi/sidMute.h)). The setting is **SID drums: Both or MIDI** on the options page (`D` changes it) or `!midi drums both|midi`. Both is the default. Nothing in the C64's memory changes, and no table address is needed for each tune. (The first plan was to change the player's instrument tables.)

A drum is known by its waveform and envelope when the gate opens, so the SID is sent something else from its first write:

| Sound | What the SID gets | Example |
|---|---|---|
| A drum and nothing else | Waveform and gate 0 until the voice's next note | Snare, tom |
| A drum inside a note | The note, without its noise | A bass with a hi-hat on it |

- **What is muted** comes from the tune's map, or from what the board learns with Unknown tunes on. A learned drum is still heard the first few times.
- **Never muted:** a drum that needs a pitch or voice check (Commando's hi-hat `42/0FC4`), one shared with a melody, and drums in the volume register. The MIDI drums still play, so those are doubled.
- **Players that set the envelope after the gate** can't be followed, since the envelope at the gate is still the last note's. Nothing is muted in Commando, Monty on the Run, Zoids, International Karate or Deflektor. `!midi` says so.
- **Both suits some tunes better.** The noise that starts Bionic Commando's notes would go in MIDI mode, but it's part of the note.
- With 80 columns the setting does nothing, like the rest of the SID drums.

**Checked on the computer** with 43 tunes: 5 notes lost a sound with no MIDI drum in its place.

**Timing** ([sidmute.s](src/tests/C64/timing/sidmute.s)): on the 6510 no write is late. On the 65816 at 1MHz there is time for about 12 clocks before the bus write, so the lookup is 10 instructions of assembler (`hotSidMute()`). About one write in 13,000 is still a cycle late there, in some runs. A REU transfer straight into the SID's control registers can end a cycle late on either CPU. So `sidmute` can report `$FF` with MIDI selected, and must report `$00` with Both.

### The database

Store it in the board's 16MB flash, like the [ROM library](src/romConfig.h). The library ends at `0xAC5000`, leaving about 5.2MB. The firmware's build packs the maps with [tools/sidmapc.py](tools/sidmapc.py) and puts them there, in the same ELF and UF2 as the code. The linker gives them an address of their own, so none of the timing sensitive code moves. The ROM library in between is not touched.

To try a new map without a new firmware, `tools/sidmapc.py --upload` sends the maps alone, over the debug probe or USB. The next firmware replaces them with its own.

The first format ([sidMaps.h](src/midi/sidMaps.h)) is a 32-byte header, a 272-byte map per tune, then each hash (4 bytes) and its tune (1 byte). The seven tunes take 8.3KB. They are copied to SRAM at boot, so the limit is SRAM, not flash: 16 tunes and 2,048 hashes in all, of which 1,308 are used. A bigger database has to keep the maps in flash and read only the tune that is found.

As a planning estimate, 4 fingerprints at 6 bytes each plus a 100-byte map is about 124 bytes per tune, or roughly 40,000 tunes in that space. Measure real map sizes before relying on this. Start with a small set of well-known games.

The database has a format version and checksum. If either is wrong, or there are no maps, `!midi` and the boot log say why, and only the learning of unknown tunes works.

Maps contain hashes and instrument settings, not music data or player code. Keep HVSC files, game images and full traces outside Git.

### Getting maps onto the board

Adding a map must not need a computer in the end. In this order:

1. **In the firmware's file (done)**, so that a new board has them all from the start.
2. **Save what was learned (done)**: see [Remembering a learned tune](#remembering-a-learned-tune). A reviewed map always wins.
3. **Load a map file from the C64's own disk**, with a small C64 program that hands it to the board. New maps can then be passed round as a disk image. The board checks the version and checksum before it writes anything.

### Building maps (development)

This is done on a computer with the Python tools, by whoever adds a tune to the library: [sidmap.py](tools/sidmap.py) drafts a map, [sidtune.py](tools/sidtune.py) adds the fingerprint and [sidmapc.py](tools/sidmapc.py) packs them all. Nobody needs them to play.

| Step | Work |
|---|---|
| 1. Inventory | List tunes with file hash, subtunes, song lengths, PAL/NTSC and HVSC release. Group duplicate versions. |
| 2. Capture | Run every subtune in VICE and record ordered SID writes with cycle times, plus memory for fingerprints. Confirm that repeated writes of the same value are kept. |
| 3. Find instruments | Replay the trace through the board's own note detection code, compiled for the host. Group notes by signature, then split groups whose notes behave differently. |
| 4. Assign roles | Suggest drum, bass or lead from the whole tune: noise, pitch fall, number of different pitches, length, register and repetition. Include a confidence value. |
| 5. Review | Show each uncertain instrument with a short audio example. Corrections are saved and survive a rebuild. |
| 6. Package | Choose fingerprints, check for conflicts across the database, and write the UF2. |

Using the same note detection code on the host and board means a map is tested against the behaviour it will meet.

Review is per instrument, not per note, so a tune should need only a few decisions. Unreviewed instruments below the confidence threshold are left unmapped.

**Capture from the board.** For an unknown tune, the board could export its tune hashes and unmatched signatures over the console. This covers games whose music is missing from HVSC or differs from it.

#### Sources

| Source | Use |
|---|---|
| [HVSC](https://www.hvsc.de/) | Main source of tunes and song lengths |
| VICE | Running tunes and capturing SID writes |
| Tracker source files, such as GoatTracker songs | Known instrument numbers for every note, for checking steps 3 and 4 |
| Original games | Checking that in-game music matches the HVSC fingerprint |
| [DeepSID](https://deepsid.chordian.net/) | Optional, for looking up tunes and players by hand |

## SID Direct

**Proposed. Nothing is built.** An external synthesiser follows the C64's three SID voices while the original SID keeps playing. Turning a pulse width control on the C64 moves the same control on the synth. A filter sweep follows the voices that the program has routed to the filter.

It needs no tune database, player identification or learning, so it works with any program from the first note.

### First release

- One SID, three independent monophonic MIDI channels, on the selected port.
- Gate, pitch, pulse width, filter routing, cutoff and resonance first. Waveform and envelope controls for receivers that can use them.
- Never mute, rewrite or delay a SID write.
- Not included: samples, percussion on its own channel, MIDI input, and exact reproduction of the sound.
- Keep the saved numbers of the existing MIDI sources.

### Direct settings

On the MIDI page, when the source is SID Direct:

| Setting | Values | Default |
|---|---|---|
| Voice 1 / 2 / 3 channel | 1–16, each different, or Off | 1 / 2 / 3 |
| Receiver profile | Notes only, Pulse, Extended | Pulse |
| Bend range | ±2, ±12, ±24 semitones. It must match the synth's | ±12 |
| SID clock | PAL, NTSC, or the machine's if known. Show the frequency in use | The machine's |
| Attack velocity | 1–127, fixed. The SID's volume is a separate control | 100 |
| Master volume as expression (CC11) | Off, On | Off |

Warn about channel 10, which many synths keep for drums. Check the settings before saving. Release the notes on the old channels before a change takes effect.

### MIDI 1.0 only

Every profile uses only Note On, Note Off, Pitch Bend and Control Change, on any port. No SysEx, special driver or Chimera-specific receiver. A synth that ignores every controller must still get playable notes and matching releases.

The numbers follow the [MIDI Association's controller table](https://midi.org/midi-1-0-control-change-messages). CC11 is expression, and CC71–75 are timbre (used for resonance), release, attack, brightness (used for cutoff) and decay. CC20–23 are unassigned in MIDI 1.0: their use here is a suggestion for a synth's MIDI Learn, so check the patch's own assignments first. A controller is three bytes: `0xB0 | (channel - 1)`, number, value. Pulse width at its midpoint on channel 1 is `B0 14 40` in hex. The CC numbers here are decimal.

### Setting up the synth

1. Start with voice 1 only. Choose a monophonic patch with a pulse oscillator, and turn its own pulse width modulation off.
2. Set its bend range to the board's.
3. Assign CC20 to pulse width, CC74 to cutoff and CC71 to resonance, with a low-pass filter and moderate resonance. CC71 and CC74 are often already right.
4. Check that each control moves by itself. Then turn on the other voices.

**Three voices need three parts:** a multitimbral synth with a part on each channel, or three synths. One part listening to every channel would bend all three voices together. With a synth that has only one part, turn two voices off in the menu. **On a computer,** the music program must give each track its own MIDI channel. Logic can. GarageBand plays whatever arrives on the selected track, and no setting for this was found in Apple's guide or release notes (December 2026; try it with the installed version). So with GarageBand, send one voice at a time, and record the tune once for each voice on a track of its own. That needs no other program.

### Register translation

Register definitions are in the [Commodore 64 Programmer's Reference Guide](https://www.commodore.ca/wp-content/uploads/2018/11/c64-programmers_reference_guide-07-appendices.pdf#page=90). The voices start at `$D400`, `$D407` and `$D40E`. Keep the raw values and whether each has been written, and ignore reserved bits.

| Register | Field | Output |
|---|---|---|
| Base + 0, 1 | 16-bit frequency, low byte first | Note number and 14-bit pitch bend |
| Base + 2, 3 | 12-bit pulse width | CC20 = width >> 5 |
| Base + 4 | Gate, bit 0 | Note On / Note Off |
| Base + 4 | Test, bit 3 | Silence while set |
| Base + 4 | Waveform, bits 4–7 | Extended: CC21 = upper nibble × 8 |
| Base + 5 | Attack / decay | Pulse and Extended: CC73 / CC75 |
| Base + 6 | Sustain / release | Extended: CC22. Pulse and Extended: CC72 |
| `$D415`, `$D416` | Shared 11-bit cutoff | CC74 = cutoff >> 4 |
| `$D417` | Resonance, upper nibble | CC71 |
| `$D417` | Voice routing, bits 0–2 | Which voices get the filter controls |
| `$D418` | Low, band and high-pass, bits 4–6 | Extended: CC23 = mode mask × 16. Zero means bypass |
| `$D418` | Voice 3 off, bit 7 | Mute voice 3, only when it bypasses the filter |
| `$D418` | Master volume, low nibble | Optional CC11 on all enabled channels |

Scale each envelope, resonance and volume nibble with `round(value × 127 / 15)`. Envelope values are relative, as synths' timing curves differ. CC64 is a pedal switch and must stay unused.

| Profile | Sends |
|---|---|
| **Notes only** | Notes and bend |
| **Pulse** | Also pulse width, cutoff, resonance, attack, decay and release, for one fixed patch, even when the SID's waveform isn't a pulse |
| **Extended** | Also waveform, filter mode and sustain. The receiver divides CC21 by 8 and CC23 by 16 and reads them as bit masks. Combined waveforms and filter modes need a receiver that supports them |

Sync, ring modulation and external input are left for later.

#### Gate and pitch

1. **Process writes in order.** See both gate edges even when they come within one service interval. Writing the same gate state again does not retrigger. A falling gate releases the note at once. Never release a voice twice.
2. **On a rising gate,** use the latest frequency and control values. If the frequency is zero, there is no waveform, TEST is set or the voice is muted, wait until it can play. If a playing voice becomes unplayable, release it, and resume only if the gate is still high. A held gate has no timeout.
3. **Paired registers** can come in either order. Combine writes for up to 1 ms from the first, and send as soon as the pair is complete. At a gate edge, use the values so far before handling later writes. If only one byte changes, keep the other. After a gap in the capture, wait for fresh values.
4. **Pitch:** `Hz = frequencyWord × SIDclockHz / 16777216` and `pitch = 69 + 12 × log2(Hz / 440)`. The SID's clock stays the same in turbo. The board uses a fixed-point approximation, checked against this on the computer.
5. **Note and bend:** take the nearest note, 0–127. For a bend range R send `clamp(round(8192 + 8192 × (pitch − note) / R), 0, 16383)`, low seven bits first. Send controls and bend before the Note On. Leave out pitches that MIDI can't express, and count them.
6. **While the gate is high,** keep the note and change only the bend. If the range runs out, release the note and start a new one at the nearest pitch, and count it, as it can be heard. Always release the note that was really sent. Centre the bend when done.

Arpeggios follow the same rules, unless they are [split into chords](#chords-and-octaves). Players that retrigger without the gate, and changes during a note's release, may sound different on the synth.

#### Pulse width and filter

- `width = ((PW_HI & 15) << 8) | PW_LO`. Widths 0, 2048 and 4095 give 0, 64 and 127. Set the patch so that 64 is a square wave. Some synths cover only half of the range, or the other way round: note it with the patch.
- `cutoff = (FC_HI << 3) | (FC_LO & 7)`. Send cutoff and resonance to each routed voice. When the routing changes, send the present values even if the registers didn't change.
- **Bypass:** CC23 zero in Extended. For a fixed low-pass patch, cutoff 127 and resonance 0 is close. A voice routed to the filter with no mode selected is silent until one is chosen.
- A low-pass patch only approximates the other modes, and three separate filters can't behave exactly like the SID's shared one.
- Don't send a value that hasn't changed after scaling. Never turn the volume writes of a sample into a stream of MIDI.

### Scheduling

Serial MIDI carries 3,125 bytes a second. Three voices sending bend, pulse width, cutoff and resonance 100 times a second would need 3,600, before any notes.

- **Rate of each control:** at most 50 times a second on serial, 100 on USB. On serial, at most 2,000 bytes a second for all of them together. Gate edges don't wait for this.
- **Keep only the latest value** not yet sent for each control. Take the voices in turn. Order: releases, then a new note's controls and Note On, then pitch, then the rest. A later value must never overtake an earlier gate edge.
- **Reserve room for the release** before sending a Note On. Mark a value or note as sent only once the port has taken it. If the output stalls, drop controls first, then new notes, and never releases.
- **On lost events, reset, disable or port change:** drop what is waiting, release the notes and clear the state. If USB is disconnected, remember what to release and do it on reconnection. Never send a channel-wide reset.
- **Count and show:** notes, retriggers, dropped controls and notes, lost events, and the longest service time. A key on the MIDI page releases SID Direct's notes.

### Reading the capture

Use [SidCapture](src/sidCapture.h) and the [MIDI output](src/midi/midi.cpp) as the drums do. Core 0 only captures. SID Direct has a read position of its own on core 1 and leaves the console's alone. Check for events lost by the capture and for falling behind it.

The 256 events carry a 19-bit time in microseconds, taken when the write was queued. Allow for turbo running ahead of the bus, for the time wrapping every 0.52 seconds, and for long silences. The interrupt must not allocate, block, print, use floating-point logarithms or loop without a limit. Check where the code lands with [midicheck.py](tools/midicheck.py).

### Chords and octaves

**Proposed.** Many tunes fake a chord by jumping one voice between its notes every frame. As one MIDI voice that is a fast warble. The board can find such chords and give each note its own place.

| Setting | Values | Default |
|---|---|---|
| Chords | Off, Split | Off |
| Where the notes go | MIDI channels, or the extra SIDs of a planned expansion | MIDI channels |
| The voice that plays the chord | Its warble as it is, one steady note, or silent | Its warble |
| Octave | Off, Up, Down: a copy of the voice, to fatten it | Off |

- **On MIDI channels:** each note gets a channel, with the same controls as the voice. A polyphonic synth can also take all three on one channel, if they share one bend.
- **On extra SIDs:** each gets one note and a copy of the voice's other registers.
- Leave out noise and drums, and voices with sync or ring modulation.
- One steady note, or silence, changes what the real SID plays. That needs a method like [the drums' muting](#replacing-the-c64s-own-drums), and comes after the rest. Holding a pitch has not been tried.
- One octave for each voice adds as much MIDI again. On serial, count it in the byte budget.

### More SIDs

SID Direct should follow more than one SID in the end: a tune written for two or three, or the extra SIDs on the second board. Each SID has three voices and a filter of its own, so two SIDs need 6 channels and three need 9.

- Give every captured write its SID's number. The capture now treats `$D400`–`$D7FF` as mirrors of one SID, so the extra addresses must be separated first.
- Serial MIDI can't carry nine voices with all their controls. Send notes and bend first, and the controls at a lower rate. USB has more room.
- Offer Off, 1, 2 or 3 SIDs, and channel numbers that skip 10.

### Direct tests

Use made-up register writes and live controls. No tune files are needed.

| Test | Must |
|---|---|
| Nothing in the middle | From a cold start, with every setting made in the boot menu, play GarageBand over USB-C and a DIN synth |
| MIDI | A standard monitor decodes the serial and USB output. Midpoint pulse width on channel 1 is `B0 14 40`, and maximum decay is `B0 4B 7F`. Notes and releases are right on a receiver with no controllers assigned |
| Pitch | At 985,248Hz, 7493 gives note 69 with the bend near the centre. PAL and NTSC agree with the formula within 1 cent, including zero and the ends of the range |
| Gate | Two notes with a falling edge between them stay separate in one batch. Repeated gate-high writes start nothing. Every note sent gets its release |
| Pulse width | Sweeps both ways, in both byte orders, have the right ends and centre and never go backwards. A steady pitch does not retrigger |
| Filter | Route voices 1 and 3, sweep the cutoff, then change to voice 2 without changing it. Check bypass, no mode, and voice 3 off |
| Isolation | All three voices can hold the same pitch. Bending or releasing one leaves the others alone |
| Stress | Time wrap, long silence, lost events, fast volume writes, a full serial port and USB reconnection leave no stuck notes, and every loss is counted |
| Effect on the C64 | Capture off, drums and Direct, on both CPUs at 1MHz and turbo: the timing tests pass, and no writes are lost in normal use |
| Latency, single note | 95% within 5 ms on USB and 15 ms on serial, from the gate to the end of the Note On. Measure bursts separately |

Before it ships, the [User Guide](USER_GUIDE.md) needs a patch tested on a real synth, the channels, each port's limits and the measured results.

## On the board

```text
writeToC64(), I/O branch                core 1
        |                                  |
  SID write --> event queue --> voice state --+--> SID drums: new note --> map or learned sounds --+
                                              |                              ^                     |
                                              |    ram[] --> tune hashes ----+                     |
                                              |                                                    v
                                              +--> SID Direct: gate, pitch, controls --> MIDI queue --> port
```

### Capturing SID writes

Built and tested: [src/sidCapture.cpp](src/sidCapture.cpp). [`writeToC64()`](src/emulator.cpp) calls the hook for every I/O write to `$D4xx`–`$D7xx`, after the bus write has been queued. The 6510, its JIT, the 65816 in both modes, and REU transfers all go through it.

- **Decode:** the 32-byte mirrors are resolved. Registers `$19`–`$1F` cannot be written and are left out, which also excludes the test programs' result register at `$D7FF`.
- **80 columns:** nothing is captured with the 80-column mode on, and `!sid` says so.
- **Work in the hook:** store the time, register and value in a 256-event queue. No waiting or searching.
- **Time:** when the write was queued, in microseconds. In turbo the CPU can be a few bus cycles ahead of the bus.
- **Overflow:** the CPU never waits. The event is dropped and counted. The analyser must then release active notes and resume from the next clean update.
- **Off:** the only cost is the existing test of the page, widened from `$D6` to `$D4`–`$D7`. With 80 columns on, SID writes also pass a short check that skips the capture.
- **Memory:** `.bss` is now full. The queue is in the unused end of the CPU overlay, which has 68 bytes left. The map, voice state and MIDI queue need room found elsewhere.

`!sid on`, `!sid off`, `!sid` and `!sid stream` control it on the console. [tools/sidcap.py](tools/sidcap.py) runs a program on the board and in VICE and compares the writes. See [first measurements](#first-measurements).

### Core 1's workload

Core 1's loop follows the bus clock and also runs the copper, console and USB. Hashing, matching and MIDI must be split into short steps that do not make it miss a cycle. Measure the time available in each mode before fixing the scan speed.

### Detecting a new note

- Track three voices, each with its current registers and active MIDI note.
- A new note normally starts when the gate bit goes from 0 to 1. The builder flags tunes that start notes in other ways.
- Players write a voice's registers in different orders, and some set the envelope after the gate. Take the signature at the end of the player's update, which is a short gap with no SID writes. The map stores the gap length if the default does not suit the player.
- Ignore the brief test-bit or zero-envelope writes some players make just before a note (hard restart).
- Allow several updates per frame.

### Memory

SRAM is nearly full, and the layout is frozen because the 1MHz timing depends on it. The drums' interrupt code is copied into the cartridge memory block at boot and has 24 bytes left of its 13,856. SID Direct can't go beside it, so only one of the two is loaded, at boot, in the same place. That is why they are separate MIDI sources. Playing both at once needs room found first.

### Sending MIDI

- Match every Note On with a Note Off. Track each note's port, channel and number.
- Drums use a short fixed length. Melodic notes end when the gate closes, another note starts on the voice, or a timeout expires.
- Release notes on reset, tune change, mode change, overflow and disconnection. Reserve queue space for releases.
- Do not send channel-wide resets on a channel shared with other software.

## Tests and targets

For the SID drums. [SID Direct has its own](#direct-tests). These are starting targets, to be revised after the first measurements. Tracker files and reviewed maps provide the expected results. Report tunes that have neither as coverage only, with no accuracy claim.

| Check | Target |
|---|---|
| Capture | No missing, repeated or reordered SID writes compared with the test program's known sequence, in every supported mode |
| Nothing in the middle | From power on, choose the port and source in the boot menu and play a tune. Hear it in GarageBand over USB-C with no other program running, and on a DIN synth with nothing in the USB port. The settings survive a power cycle |
| Tune recognition | No wrong matches in the test set. Report unknown tunes separately. |
| Recognition time | Under 1 second from the first SID write (about 1.5 seconds so far, through the console) |
| Drum accuracy | At least 98% of mapped hits sent, and at least 98% of sent hits correct, with no sound effects playing |
| Instrument mix-ups | No more than 1% of sent notes use the wrong instrument. Report ambiguous notes separately, and how often each extra check is needed. |
| Sound effects | Report false hits per minute during gameplay |
| Latency, identified at the first update | 95% within 5 ms, from the note's first SID write to the start of MIDI transmission |
| Latency, needing the next update | 95% within one player update plus 5 ms |
| Silence, and unknown tunes with that setting off | No MIDI output |
| Reliability | No stuck notes after reset, tune change, mode change or forced overflow |
| Muting | Every drum that can be muted is silent and still recognised, with no other note changed |
| Effect on the C64 | Existing timing tests pass with the feature off and sending, in every supported mode |

The self-checking C64 program [sidwr.s](src/tests/C64/timing/sidwr.s) writes a known SID sequence. Run the detection and matching code in the host tests using saved traces.

## Order of work

Done: the capture, tune recognition, SID drums, learning, remembering what was learned, muting, the maps in the firmware's file, Serial RX/TX, USB-C to computer and USB-C MIDI.

1. **Hardware synths over DIN.** Build the MIDI circuit, select it with GPIO 7, and play the SID drums on a real drum machine or synth. Everything the cart needs for this but the slot selection is already there.
2. **Learned tunes:** perhaps a way to save them that needs no reset.
3. **SID Direct:** first a translator tested on the computer with a fake clock, then on the board. Notes only, then Pulse, then Extended. USB-C to GarageBand comes first, as that port works today. Then DIN, with its lower rate.
4. **USB-C MIDI:** try it with a powered hub, keyboards and synths.
5. **Chords and octaves,** on MIDI channels or the extra SIDs.
6. **More SIDs.**
7. **Load maps from disk,** and the bigger database: automate map building and review, then expand by player family.
8. **Sampled drums setting,** then bass and lead from the maps.

Recheck the drums and the C64 interfaces at each step. Stop and reconsider if one disturbs the 1MHz timing.

## Open questions

- **Can drums be found in tunes without a map?** The tune's hash only says which tune it is, so this has to come from how each note starts. A first look, over all subtunes of the four tunes with drums on the SID's voices: the one rule "noise is on at the first update" finds 2,617 of their 3,619 drum notes (72%), plus 115 notes that are not in the maps. It misses drums that start with a tone, such as Armalyte's main snare, Commando's kick and hi-hat, and Wizball's sweeps. In Arkanoid every burst in the volume register is a drum. Saying which drum it is from one note alone is harder: 66% of those found agree with the map as kick, snare, hi-hat or tom, even after listening to 80 ms of the note. Exact envelope settings hardly repeat between tunes: only one signature (`80/0A0A`, a snare) is in two maps. Better is to learn while the tune plays: see [Learning drums without a map](#learning-drums-without-a-map). A reviewed map would still win where there is one.
- Do the notes played by the original games match the HVSC versions? The music data does for Commando and Armalyte.
- How much time does core 1 have spare with the copper on?
- Can GarageBand play three voices at once on three tracks? If not, the MIDI page needs a quick way to change to the next voice.
- Can the hub and the C64 both be powered safely with the WeAct board between them?
- Is there enough SRAM and core 1 time for a USB host?
- Can SID Direct leave the drums out, so that both can play at once? It would need rules for which of them a noisy note belongs to, and memory for both.
- Should split chords go to MIDI channels, the extra SIDs, or either?
- Which addresses do the extra SIDs have when SID Direct follows them? `$D500` is proposed for the first.

## First measurements

### Capture and live drums on the board

25 December 2026, 40 columns, each program run on the board and in VICE.

| Check | Result |
|---|---|
| Every kind of write, 33,154 in 0.23 s ([sidwr.s](src/tests/C64/timing/sidwr.s)): 6510 and 65816, each at 1MHz, 20MHz and max, and the 6510 also at 64MHz | Same writes in the same order, none lost |
| 65816 native mode, 10,157 writes ([sidwr816.s](src/tests/C64/timing/sidwr816.s)): 1MHz, 20MHz and max | Same |
| Commando, Monty and Armalyte played for 20 s at 1MHz; the first two also at 20MHz and max | Same, and at most 19 events waiting |
| Live drums through the probe at 1MHz: Commando 58 hits, Armalyte 139, Wizball 94 | The same drums as the reviewed maps, in order. Event times within 1.1 ms of VICE. |

With the capture off and on, the 6510 at 1MHz gives the usual 678 jiffies and the same result in all 11 timing programs. Disk loads are correct at 1MHz and 20MHz. The 80-column line jobs and copper are on time.

- **Flash code moves too:** the first version made 5–9 line jobs late in 10 seconds with 80 columns at 1MHz, against 0–1 before. Its console messages had moved the 80-column code in flash. They are now kept out of the way (see [CMakeLists.txt](src/CMakeLists.txt)). Run `copper80` in `tools/c64test.py` after any change to flash code.

- **Finding the tune, on real games:** the disk versions of Commando, Armalyte and Wizball were each recognised by `c64midi.py follow` after loading, with no hash matching any other tune. Commando and Armalyte played drums. Wizball's title music has none, and none were sent. The answer comes about 1.5 seconds after the music starts.
- **By ear:** the drums in GarageBand were confirmed on the real games.

Not yet measured: the delay from the SID write to the sound in GarageBand, and Arkanoid, which needs its own interrupt and finer times than the stream carries.

### SID drums on the board

26 December 2026, with SID DRUMS as the MIDI setting. The matching ([sidDrums.h](src/midi/sidDrums.h)) runs on core 1 in a timer interrupt, from the capture's queue. [tools/sidmapc.py](tools/sidmapc.py) makes its tables from the reviewed maps.

| Check | Result |
|---|---|
| Host: every subtune of the five tunes, VICE's writes through the board's code | 6,283 hits, the same as the reviewed maps |
| Board at 1MHz, USB-C, 20 s of each tune ([tools/siddrumtest.py](tools/siddrumtest.py)) | Commando 143 of 143, Monty 82 of 82, Wizball subtune 7 30 of 30, Armalyte subtune 3 310 of 312, Arkanoid subtune 2 119 of 119 and subtune 1 284 of 286. None for Wizball's title music, which has none. |
| Board at 1MHz, serial port, 15 s | Commando 39 of 39, Armalyte 106 of 108 |
| Board at 20MHz, 6510 and 65816, 12 s | Commando 35 of 35 on each |
| The tune search running all the time, 1MHz | The benchmark and 3 cycle-exact timing programs pass |
| SID writes lost, notes left on | None |
| Longest interrupt on core 1 | 4 µs |
| 1MHz benchmark, the 11 timing programs, disk loads at 1MHz and turbo | Pass with the SID drums on |

- **The first drums can be missed** while the tune is being found: Armalyte's first 0.14 s, and Arkanoid's first hit.
- **Volume register drums** start after 1,000 cycles without a volume write. One of Arkanoid's snares follows a silence of 1,006 cycles, and the board missed it.
- **Drums that share a volume step** are told apart by the time between the first two values, within 15 cycles of the map's.

### Learning drums without a map

Host only, 26 December 2026, with [tools/sidlearn.py](tools/sidlearn.py), which also records a tune with its own drums silenced and the learned ones in their place: VICE's writes of 34 more HVSC tunes, up to 4 subtunes each, 100 seconds long. Each sound (a signature) is judged by its notes so far, and sent from then on. The rules were corrected on 20 of the tunes. The other 14 were labelled by hand from their waveforms before the rules ran on them. Those labels were not checked by ear.

| Test | Drum notes found | Wrong notes sent |
|---|---|---|
| Armalyte, Commando, Monty, Wizball, every subtune: against the maps approved by ear | 97%, and 96% with the right drum | 169 of 12,579 other notes, most in Commando's other subtunes |
| 14 new tunes, the rules before | 79% | 2,481 of 5,457 melody notes |
| 14 new tunes, corrected rules | 87% | 4,354 of 5,457 melody notes, nearly all in R-Type |

- **Learning costs little.** Half the sounds are known within about 2 seconds and 3 in 4 within 5. Sounds that are seldom played take longer.
- **The rules are the hard part.** Many players put a drum on a bass voice, with noise at a fixed pitch while the notes change. `sidmap.py` took those for melodies (Cybernoid, RoboCop, Last Ninja 2). Comparing the noise's own pitch within a semitone finds them.
- **R-Type** puts the same short click on nearly every melody note. The hand labels call these melody, so they make up most of the wrong notes in the table. By ear, the first minute of subtune 1 works well with drums on them (corrected rules, 722 hits). So the labels are too strict there, and the table overstates the wrong notes. A rule that removes such clicks was tried and is not needed for this tune.
- **By ear so far:** R-Type subtune 1, Delta subtune 12 and Last Ninja 2 are fine with the learned drums. Delta subtune 1 has no drums, and none were found.
- **Two drums on one instrument:** Cybernoid's kick and snare have the same signature, and learning by signature alone kept changing their names. Their noise starts 20 ms into the note, at a different pitch for each. Each pitch is learned as its own sound, and the hit is sent when the noise starts, which is also when the drum is first heard. Not if the noise goes with the notes over the whole instrument: that is a melody's (Delta).
- **Starting sooner:** noise followed by a low, falling tone is a kick after one hit, and a snare if noise then returns. Other sounds with a tone still wait for up to 8 notes. In Cybernoid subtune 1 this sent 98 of 99 kicks and 45 of 46 snares in the first minute, missing only the first of each. On the 14 new tunes it let in 10 more melody notes. By ear, with the tune's own drums silenced, the kick is right from the start.
- **Not tested:** the split by noise pitch on tunes other than Cybernoid.

### Learning on the board

The same rules in C ([sidLearn.h](src/midi/sidLearn.h)), with the Unknown tunes setting (`!midi unknown on`). A tune with a map always uses its map: learning starts only when the search has ended without finding one. The learner starts afresh after a second of silence, but the tune can be [remembered](#remembering-a-learned-tune). It keeps 32 sounds and judges one at most in each interrupt.

| Host check, VICE's writes through the board's code | Board's code | `sidlearn.py` |
|---|---|---|
| The four approved maps: drum notes sent with the right drum | 3,455 | 3,461 |
| Sent with another drum's name | 51 | 55 |
| Drum notes missed | 113 | 103 |
| Other notes sent | 169 | 169 |
| 14 new tunes: labelled drum notes sent | 5,100 | 5,123 |

On the board, 26 December 2026 (`tools/siddrumtest.py --unknown`: the notes heard against the same code on the host, for VICE's writes):

| Check | Result |
|---|---|
| 1MHz, USB-C, 18–20 s of each | Cybernoid 49 of 49, R-Type 160 of 160, Delta subtune 12 101 of 101, Last Ninja 2 subtune 4 223 of 223. None for Delta subtune 1, which has none. |
| 20MHz, 6510 and 65816, 10 s | R-Type 73 of 73 on each |
| Serial port, 12 s | R-Type 90 of 90 |
| The five tunes with maps, setting on | Their own maps' drums, as before |
| Setting off, an unknown tune | No MIDI output |
| Longest interrupt on core 1 | 33 µs, for one judgement (4 µs with the setting off) |
| Benchmark and 3 cycle-exact timing programs at 1MHz, with about 28,000 judgements and the tune search forced meanwhile | Pass |
| Benchmark, the 11 timing programs, disk loads at 1MHz and turbo, the MIDI interfaces, the 80 columns' checks | Pass |

Not tested on the board: a real game with no map, sound effects, and by ear.

### Remembering a learned tune

With Unknown tunes on, a tune with no map that has played for 10 seconds and has drums is kept ([sidMemory.h](src/midi/sidMemory.h)). The next time, its drums play almost from the first hit.

- **How it is recognised:** by the 4KB of RAM with most of the program's store instructions to the SID: the player, and as a rule its sounds. It is kept as 64 hashes with their address, so other programs' leftovers in RAM don't matter. Blocks that change while the tune plays don't count. 1 in 8 may differ. A player that only writes the SID through a pointer isn't found, and its tune isn't kept.
- **What is kept:** the last 16 notes of each sound, not the verdicts. The firmware that plays it judges them again, so better rules improve tunes that were learned before.
- **When it is written:** in a reset. Flash can't be written while a program runs, as neither it nor the PSRAM can be read meanwhile. A tune that ends waits in SRAM, and is written when the C64's RESET button is pressed (the board holds the line until it is done, about 20 ms), or on the way to the menu, `!save` or `!reset`. **What was learned since the last reset is lost when the C64 is switched off.**
- **Room:** 64 tunes of 8KB at `0xE00000`. When all are used, the one written first gives way. Neither the firmware's file nor the ROM library's touches them. **F** on the menu's SID drums page clears them, when that page is left with RETURN and the menu too: RUN/STOP never writes the flash. `!midi unknown forget` clears them at the next reset. The page and `!midi` show how many there are.
- **Two tunes with no silence between them:** the change is noticed within 2 seconds, so the first may be kept with up to 2 seconds of the second's sounds.

It runs in core 1's lowest priority interrupt, from flash, so none of the timing sensitive code changed. The write itself runs from SRAM: the SDK's flash functions return with the flash's clock too fast for our clock speed, and code in flash crashed there. `tools/midicheck.py` checks this.

| Check, 30 December 2026 | Result |
|---|---|
| Host: 35 HVSC tunes, first subtunes, each played twice | None taken for another. Not all have drums to keep |
| Board, International Karate, first 5 s | 2 hits when new, 10 after a reset; the first at 0.16 s, not 2.5 s |
| Board, 21 writes in RESET (65816 at 20 and 1MHz, 6510 at 48 and 1MHz) | All right, no faults |
| REU contents over a write in RESET | Kept |
| 6510 at 1MHz with the search forced without a pause | 678 jiffies; `reulat` and `armtimer` pass |
| 80 columns, 45 s of line jobs | 0 late |

Seen meanwhile, and in the firmware before it too: on the 65816 at 1MHz with the drums on MIDI, `sidmute` finds one REU write a cycle late in about half of its runs.

### The drum check

Toms from high to low with a bass drum, ending in a crash, over MIDI, once after each start of the board, so that the player hears that everything is connected ([drumCheck.h](src/midi/drumCheck.h)). Only with the SID drums: with another interface the port belongs to the C64's program.

- **When:** 2 seconds after the computer has connected (a music program needs a moment to see the port), or on the serial port 2 seconds after the start. Leaving the menu starts the board too. The C64's RESET button doesn't.
- **Never over music:** it waits until the SID has been quiet for a second. If 20 seconds pass first, or no computer connects, it isn't played.
- **Volume:** **DRUM CHECK** in the menu, 25% to 100% or off. It scales the velocities by 50, 71, 87 or 100%, as a drum kit's loudness goes by about their square.
- **How:** from core 1's lowest priority interrupt, in flash, as the learned tunes. None of the timing sensitive code changed.

`!midi test` on the console plays a beat at any time.

### The last tune

The menu's SID drums page says what became of the last tune: its name, learned with so many drums, still learning, can't be kept, no drums, or unknown ([lastTune.h](src/midi/lastTune.h); the texts are explained in the [user guide](USER_GUIDE.md#midi)).

- **Across the restart:** opening the menu restarts the board. So the answer is one number in POWMAN scratch register 3, which keeps its value until the power goes. A known tune is kept as its number in the maps, with 12 bits of their checksum: with other maps loaded since, the page only says "a known one".
- **What counts:** a tune with a map at once, any other music after 3 seconds. When the music stops, the last answer stays.
- **How:** from the same low priority interrupt as the learned tunes. None of the timing sensitive code changed.

### Sampled drums: named ahead of time, matched by their first values

Host only, 26 December 2026, on Turbo Outrun. A sample is stored data, so it writes the same volume values every time. The host collects a tune's samples and plays each one, numbered, for a person to name. The map stores a few values from near the start of each, and the board looks for them in the volume writes.

- **Short windows are enough:** 12 values in a row, about 1.7 ms, name most samples. A few rare ones need up to 13 ms. In 100 seconds of the title tune, 393 of 397 bursts were identified.
- **Search the whole stream, not only after a silence:** 140 more hits started right after another sample. The rule for Arkanoid (a silence, then the first step) would miss them. The same sample can also start a value or two later, so the window must not depend on its position.
- **Naming needs an ear.** Frequency and length alone took a sampled bass note for a tom.
- **Samples follow each other with no gap,** so silence alone does not separate them. Sample 6 was first cut out as a snare and tom together; it is a snare, then sample 3. Second-tune stretches of up to 25 seconds, all kick and snare, were skipped at first as too long. Cut where a repeated part begins.
- **The start can vary** by a value or two, or be nearly silent. Take each window where it is found in every hit, not always at the first value.
- **One sample can play at several speeds.** The values are the same and the pitch differs: the second tune's cowbell has five pitches and plays a small tune, and its snare has two. The time the window takes gives the speed, if a map needs it. Measure it inside the hit, without the silence after it.
- **Not every sample is a drum to replace.** Bass notes, effects and tuned percussion stay on the SID, with no MIDI note, and must not be muted along with the drums. Holding back all quick volume changes (above) would silence them, so it suits only tunes whose samples are all drums, such as Arkanoid.
- **Play both by default.** With the tune's own samples removed it sounded lacking. With the MIDI drums on top of the complete original it was preferred. Muting stays an option.

| Sample | Window | By ear | MIDI |
|---|---|---|---|
| 1 | `8 6 5 4 3 4 A 3 5 5 6 3` | Hi-hat | 42 |
| 2 | `8 A 6 8 3 A 7 5 7 5 3 6` | Kick | 36 |
| 4 | `A 8 7 5 4 8 6 E C E D A` | Snare | 38 |
| 5 | `8 6 9 8 7 7 9 9 A C D 9` | Bass note | None |
| 3 | `8 9 A 9 7 4 4 4 4 5 7 8` | Tom, second tune | 45 |
| 6 | `8 8 B B 4 4 5 7 7 7 6 8` | Snare, second tune | 38 |
| 7 | `8 9 7 4 9 9 8 7 4 8 B 7` | Cowbell, second tune | None: it plays a tune |
| B | `8 8 7 7 7 8 8 8 8 B 8 4` | Kick, second tune | 36 |
| C | `8 8 B B B A B 9 B B B 9` | Snare, second tune | 38 |
| 14 | Not needed | A longer sound, once in each tune | None |

All but 14 were named by ear, each played on its own.

The board's matcher ([sidDrums.h](src/midi/sidDrums.h)) keeps the last 12 volume values and compares them with the tune's windows at every write. A map has up to 8 samples ([Turbo_Outrun.map.json](tools/sidmaps/Turbo_Outrun.map.json)).

| Check, 26 December 2026 | Result |
|---|---|
| Host, 100 s of each tune, against a search of the whole stream | 665 of 665 hits and 429 of 429, none extra. The other five tunes' 6,283 hits unchanged. |
| Board, title tune, 1MHz, 20 s | 118 of 119: the first comes while the tune is being found |
| Board, title tune, 20MHz, 6510 and 65816, 12 s | 65 of 66 on each |
| Board, second tune, 1MHz | All 262 drums in 62 s, none lost. The C64's own samples used to stop at 42.5 s: the 6510 missed an NMI that came just after the last one's acknowledge (fixed; `src/tests/C64/timing/nmiack.s`). |

Not tested: the disk version of the game. The file's third tune has drums on the voices that are not mapped.

### Drum maps

Host only, 25 December 2026: VICE 3.10, PAL, HVSC files, with up to 203 seconds of each subtune. The draft maps come from [tools/sidmap.py](tools/sidmap.py). [tools/sidlisten.py](tools/sidlisten.py) records a tune with its own drums silenced and the mapped ones in their place, for review by ear. Drum here means a note with noise in its first 80 ms, or a quick, smooth pitch sweep while the gate is open. Melodic notes with a noisy attack are excluded. So these results show that a drum can be identified from its start. They do not show that the musical roles are right, which needs review by ear.

| Tune | Drums found | Identified at the first update |
|---|---|---|
| Commando | 3 signatures, 540 hits | All. One signature also needs the frequency check. |
| Monty on the Run | 4 signatures, 1,082 hits | All |
| Armalyte | 8 signatures, 2,700 hits | All but one hit |
| Wizball | 2 signatures, 284 hits, all in subtune 7 of 9: 48 noise hits and 236 short triangle-wave sweeps | All |
| Arkanoid | None on the SID voices. Six volume register drums, 3,056 bursts. | By the step, plus the time between the first two values for the two drums that share a step |

- **Signature clashes** between drums and other sounds were rare. The frequency or voice check resolved those found.
- **Noise that is not a drum:** four of Commando's melody sounds and one of Monty's start with a burst of noise, about 2,570 notes in all. The pitch of the noise tells them apart. In a melody it follows the note. In a drum it starts at one fixed pitch whatever note comes next, as in all 2,145 notes of Armalyte's kick, snare and tick. Counting pitches alone is not enough: it rejected Armalyte's whole beat, and a tom fill in Monty whose tone falls smoothly after the noise.
- **Tone and noise in turn:** Armalyte's main snare switches between a triangle wave and noise at every update.
- **Percussion without noise:** Wizball's sweeps have the gate open for about 25 ms and rise in pitch every 5 ms. A rule that only looks for noise misses them. Checked by ear over the first minute of subtune 7: toms for the sweeps and hi-hats for the noise fit the music.
- **Listening checks:** Commando subtune 1 was approved over its first minute, with a snare, a kick and a hi-hat. In Monty subtune 1, the tom fill at 34.7 seconds was confirmed after a correction. Armalyte subtune 3 was approved with a kick, a snare and a hi-hat. Arkanoid was approved with these labels, by volume step: 8 hi-hat, 14 snare, 1 and 13 kick, 5 high wood block, and low wood block for the second drum with step 13. The two wood blocks (a high tom and a side stick at first) are the run that opens subtune 1.
- **Muting:** patching the instrument tables in copies of four tunes silenced every mapped drum in the first 58 seconds: 178 in Commando, 141 in Monty, 142 in Wizball and 56 in Armalyte with an earlier map. No other note changed or moved. With the present map, all 399 in Armalyte's first minute were silenced and the bass under them kept. Other notes moved by less than 0.2 ms. This test used one silent value for all drums and took the MIDI timing from the unpatched tune, so recognising muted drums is still untested.
- **Arkanoid's sampled drums:** all bursts in both music subtunes end with the volume back at 15, so holding changes for 10 ms removes them and leaves the music's volume alone. This was checked in the captured writes. A recording with the tune's drum routine skipped had no bursts left and no other note changed. Many hits are two or three bursts 20–40 ms apart. Joined into one MIDI note, the intro of subtune 2 felt out of time, so each burst is sent.
- **Settling time:** Commando and Monty set the envelope after the gate, within 0.04 ms. The other three set it before.
- **Player's instrument number:** Commando keeps one byte per voice, at `$54FE`–`$5500`, that agrees with the signature. Monty does the same at `$84D6`–`$84D8`. In each, one voice had a single mismatch, on the last note of the capture. Armalyte has a matching byte too, apart from the first note on one voice. Wizball's second voice had 2 mismatches in 200 notes.
- **Finding the tune:** with the disk versions in memory, rolling hashes matched 91 of 120 for Commando and 104 of 120 for Armalyte. No wrong tune matched more than 1. The Wizball disk was still in its introduction, so it was not tested. No disk versions of Monty or Arkanoid were available.
- **Capture length:** a map built from the first minute can miss instruments that enter later, so the builder needs whole tunes.
