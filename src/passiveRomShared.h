// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PASSIVEROMSHARED_H_
#define PASSIVEROMSHARED_H_

// The state passiveRomBoot.cpp (flash: set up, console) and passiveRom.cpp (core 1) share. In .late_bss.

#include <stdint.h>

struct PassiveRomStats {               // core 1 counts, the console prints ('p')
  volatile uint32_t instructions, romReads, romLate, reuReads, reuLate, reuWrites;
  volatile uint32_t portWrites, mapChanges, resets, syncs, reconciled, lostCount, overruns;
  volatile uint32_t portRace;       // replaced-bank reads answered before the shadow had applied an earlier $00/$01 write
  volatile uint32_t cartSwitches;   // Simons' BASIC: 8K/16K mode changes ($DE00 read / write)
  volatile uint32_t stallDups;      // reads the sniffer gave twice (a VIC-II stall), dropped by the shadow
  volatile uint32_t addrGlitches;   // read addresses let go (one in an instruction that otherwise agreed)
  volatile uint32_t gapMax, gapsOver8;
  volatile uint32_t awayUsMax, awayBudget;  // the longest time out of the shadow (us), the budget of the call after it  // cycles behind as the shadow comes back from the console: the most, how often > 8
  volatile uint32_t portLearned;    // the port's value learned from a store of A as read from $01
};

// The bus around the shadow's last loss (console 'p' prints it and arms the next).
#define LOSS_BEFORE 8
#define LOSS_CYCLES 40
#define RACE_BEFORE 28
struct PassiveRomLoss {
  uint32_t cyc[LOSS_CYCLES];           // addr << 16 | data << 8 | flags (1 write, 2 _IRQ, 4 _NMI); the instruction at
  uint16_t pc;                         //  [LOSS_BEFORE]
  uint8_t a, x, y, s, p, pend;
  bool taint[3];                       // A, X, Y unknown
  volatile bool valid;
};

struct PassiveRomShared {
  const uint8_t* volatile kernal;      // the replacement images (romKernal / romBASIC), nullptr: not replaced
  const uint8_t* ownKernal;            // the C64's own KERNAL as copied at boot (romKernal), served only while typing
                                       // (no library KERNAL, no cartridge fitted); nullptr: none
  const uint8_t* basic;
  const uint8_t* cartLo;               // an emulated 8K / 16K cart's ROML ($8000) and ROMH ($A000), or nullptr
  const uint8_t* cartHi;
  volatile uint8_t cartMode;           // 0 none, 8 / 16: the cart's _EXROM/_GAME mode (Simons' BASIC changes it)
  bool simons;                         // Simons' BASIC: a $DE00-$DEFF read is 8K mode, a write 16K
  // The port's map, as the shadow (core 0) knows it (core 1 reads it for Simons' BASIC).
  volatile bool mapKnown;
  volatile uint8_t mapM;               // LORAM bit 0, HIRAM 1, CHAREN 2
  const uint8_t* volatile bankRom[8];  // per 8KB bank: the image answering its reads now (the PIO's table agrees)
  uint32_t okPCs;                      // pio_sniff_rom's PCs at which an answer is still in time (a bit per PC)
  uint16_t setGame, jmpDecided;        // the bank table's two instructions
  bool reu, reuOK;
  volatile bool welcomePending;
  volatile bool resetSeen;             // _RST LOW seen
  volatile uint16_t lastLostPC;
  PassiveRomLoss loss;
  // The last race (a read answered from the map before a port write's): core 1 notes the ring index and how far
  // behind the shadow was, core 0 copies the bus around it (cyc[RACE_BEFORE] the read), the console prints it.
  volatile uint32_t raceAt, raceLag;
  PassiveRomLoss race;
  PassiveRomStats stats;
  // Typing from the console ('>' lines, passiveRomBoot.cpp): a queue of PETSCII codes, put into the keyboard buffer
  // by a routine in the served KERNAL while armed (KEY_* in passiveRomShared.h). Core 0 fills the queue and arms;
  // core 1 sees each key stored ($0277+X, the key's value), moves on to the next and disarms when none is left.
  uint8_t keyQ[256];
  volatile uint8_t keyHead;            // core 0
  volatile uint8_t keyTail;            // core 1
  volatile uint8_t keyCur;             // the key the routine stores now
  volatile bool keyArmed;              // the hook is in
  volatile uint32_t keysTyped;
  // Core 0's (passiveRomBoot.cpp: kept here, out of the frozen .data / .bss).
  bool typing;                         // inside a '>' line
  bool keyPatched;                     // the routine and its pointer are in the KERNAL
  bool kernalOnDemand;                 // ownKernal is being served for it (kernal = ownKernal until the routine is out)
  int8_t escLen;                       // inside {...}: its length + 1 (0: not)
  char escBuf[8];
  uint32_t keyIdleSince;
  uint8_t keySaved[19];                // the KERNAL's bytes under the routine (17) and its pointer (2)
};

// The typing routine's place in the KERNAL (the stock RS-232 code, the same in JiffyDOS: it never runs unless an
// RS-232 channel is open, and it is only there while keys are waiting). The hook is one byte: $FF58's JMP ($0314)
// becomes JMP ($EF14) (its high byte), so no instruction fetch can see half of it; $EF14 points to the routine:
//   EF59 LDX $C6 / CPX $0289 / BCS EF67 / LDA #key / STA $0277,X / INC $C6 / EF67 JMP ($0314)
#define KEY_HOOK_HI   0x1F5Au          // offsets in the 8KB image ($E000)
#define KEY_PTR       0x0F14u
#define KEY_ROUTINE   0x0F59u
#define KEY_IMM       (KEY_ROUTINE + 8u)
extern PassiveRomShared passiveRomShared;

#endif
