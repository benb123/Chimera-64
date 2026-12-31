// SPDX-License-Identifier: GPL-3.0-or-later
// The boot options menu: what its page (optionsPage.cpp) needs of the options (optionsMenu.cpp), the keys, MIDI's texts.
#pragma once
#include <stdint.h>

enum Item { ITEM_BOOT, ITEM_SPEED, ITEM_TURBO, ITEM_REU, ITEM_KERNAL, ITEM_BASIC, ITEM_CART, ITEM_COL80, ITEM_JINGLE, ITEM_CHECK, ITEM_MIDI, ITEM_COUNT };
// One input at a time: an Action, or a letter/digit (its ASCII code, always > the Actions).
enum Action { NONE, UP, DOWN, LEFT, RIGHT, SAVE, BOOT, SPACE, F1 };

enum { OPT_CART_OK = 0x9F00, OPT_CART_OK_SIZE = 0xC0 };    // in ram[]: optionsMenu.cpp's, during the menu

int optInput();                               // the next key (or a held one repeating); NONE. Call it once a frame
const char* optLabel(int item);
const char* optValue(int item);               // the choice's text
int optCount(int item);                       // the choices, for the page's list (not MIDI's)
const char* optChoice(int item, int i);
bool optAllowed(int item, int i);             // with the boot mode chosen
int optCurrent(int item);
void optSet(int item, int i);
void optStep(int item, bool back);            // to the next allowed choice
bool optLocked(int item);                     // fixed in passive mode
bool optPassive();
bool optIsList(int item);                     // the ROM library's: letters and digits jump
bool optNoLibrary();
// SID JINGLE's and DRUM CHECK's choices: Off, 25%, 50%, 75%, 100%. Saved as OFF and VOLUME (settings.h), 0 and 0 is 100%.
enum { OPT_LEVELS = 5 };
__attribute__((always_inline)) static inline int optLevel(uint8_t off, uint8_t volume) { return off ? 0 : volume > 3 ? 4 : 4 - volume; }
__attribute__((always_inline)) static inline void optLevelSet(uint8_t& off, uint8_t& volume, int i) { off = i == 0; if (i) volume = (uint8_t)(4 - i); }
// What a cartridge of the list has at $DF00, where the REU is too (cart/df00.h)
enum Df00 { DF00_NONE, DF00_RAM, DF00_REU, DF00_ITSELF };   // nothing; EasyFlash: its RAM or the REU; the FC3's registers
Df00 optCartDf00(int i);                      // the list's I
bool optCartDf00Own(int i);                   // changed on the board: not what the ROM library says
bool optCartDf00Change(int i);                // RAM <-> REU; false: not an EasyFlash cartridge
bool optCartCant(int i);                          // listed, but not to be chosen: its kind isn't emulated
bool optCartBanked();                         // the chosen cartridge is a bank switched one: no MIDI with it
Df00 optDf00();                               // the chosen one's, in the chosen mode: RAM or ITSELF have the REU off

// midi/midiMenu.cpp
const char* midiMenuPort(uint8_t port);
const char* midiMenuPortHelp(uint8_t port, int line);   // 3 lines
uint8_t midiMenuChosenPort();
uint8_t midiMenuChosen();                     // the interface; MIDI_SEQUENTIAL when none was
uint8_t midiMenuNextPort(uint8_t port, bool back);
uint8_t midiMenuLearned();                    // midi.cpp: how many tunes the SID drums remember
void midiMenuLastTune(char* t, unsigned size); // what the SID drums made of it: a line for the page
void midiMenuForget();                        // none any more: written to the flash now

// optionsPage.cpp: the page, until RETURN (true: save) or RUN/STOP
bool optionsPageRun();
