// SPDX-License-Identifier: GPL-3.0-or-later
// The boot options menu's page: every option on one page in a metal frame (optionsGfx.h), taller than the screen. It
// scrolls to what is chosen; with no key for 5 seconds it goes down and up by itself. SPACE opens an option: the rows
// below it slide down and its choices appear. The Pico has the bus (no 6510): it writes the C64's RAM and the VIC-II's
// registers in the border, and changes $D011/$D018 in two lines of the frame (optionsView.h). A few sounds from the SID.
//
// Nothing here may flash: no clearing and redrawing, no display off and on, the border always black.
//
// Its own file, so that its code and constants are in flash (ld/section_copy_to_ram_rodata.incl): optionsMenu.cpp's
// constants are in the frozen SRAM layout. Its variables are in ram[], which only the emulator uses (as diag.cpp's).
// tests/test_optionspage.cpp runs it against a simulated VIC-II.

#include <string.h>
#include <stdio.h>
#ifndef OPTIONS_HOST
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "interface/busAccess.h"
#include "util/logging.h"
#include "resources.h"
#include "midi/midi.h"
#endif
#include "settings.h"
#include "optionsMenu.h"
#include "optionsView.h"
#include "optionsGfx.h"

#ifndef OPTIONS_HOST
// The old 80 column colours page's texts, for their size only: the linker merges the flash files' strings into one block in
// front of most of vicFeed.cpp's code, and the 80 columns' timing at 1MHz depends on where that is (CMakeLists.txt).
asm(".pushsection .rodata.pagePlace.str1.4, \"aMS\", %progbits, 1\npagePlace:\n"
    ".balign 4\n.asciz \"<%s>\"\n"
    ".balign 4\n.asciz \"SPACE ON 80 COLUMNS: ITS COLOURS\"\n"
    ".balign 4\n.asciz \"80 COLUMN COLOURS\"\n"
    ".balign 4\n.asciz \"THE 80 COLUMN SCREEN, IN MINIATURE\"\n"
    ".balign 4\n.asciz \"CRSR CHOOSE/CHANGE  D DEFAULTS\"\n"
    ".balign 4\n.asciz \"RETURN OR RUN/STOP  BACK\"\n"
    ".balign 4\n.asciz \"TEXT\"\n"
    ".balign 4\n.asciz \"BACKGROUND\"\n"
    ".balign 4\n.asciz \"    **** COMMODORE 64 BASIC V2 ****\"\n"
    ".balign 4\n.asciz \"64K RAM SYSTEM  38911 BASIC BYTES FREE\"\n"
    ".balign 4\n.asciz \"READY.\"\n"
    ".balign 4\n.asciz \"BLACK\"\n"
    ".balign 4\n.asciz \"WHITE\"\n"
    ".balign 4\n.asciz \"RED\"\n"
    ".balign 4\n.asciz \"CYAN\"\n"
    ".balign 4\n.asciz \"PURPLE\"\n"
    ".balign 4\n.asciz \"GREEN\"\n"
    ".balign 4\n.asciz \"BLUE\"\n"
    ".balign 4\n.asciz \"YELLOW\"\n"
    ".balign 4\n.asciz \"ORANGE\"\n"
    ".balign 4\n.asciz \"BROWN\"\n"
    ".balign 4\n.asciz \"LIGHT RED\"\n"
    ".balign 4\n.asciz \"DARK GREY\"\n"
    ".balign 4\n.asciz \"GREY\"\n"
    ".balign 4\n.asciz \"LIGHT GREEN\"\n"
    ".balign 4\n.asciz \"LIGHT BLUE\"\n"
    ".balign 4\n.asciz \"LIGHT GREY\"\n"
    ".popsection\n");
#endif

extern uint8_t charROM[4 * 1024];

enum { BLACK = 0, WHITE = 1, RED = 2, CYAN = 3, GREEN = 5, BLUE = 6, YELLOW = 7, ORANGE = 8, BROWN = 9, LIGHT_RED = 10, DARK_GREY = 11, GREY = 12, LIGHT_BLUE = 14, LIGHT_GREY = 15 };
enum { METAL = 8 | WHITE };                    // colour RAM bit 3: multicolour characters

// ---- the C64's memory (the VIC-II's bank 0; $1000-$1FFF is the character ROM to it) ----
static const uint16_t SCREEN1 = 0x0400, SCREEN2 = 0x0C00, CHARS = 0x2000, SPRITES = 0x2800, COLOUR = 0xD800;
static const uint8_t D018_1 = 0x18, D018_2 = 0x38;
enum { IMG_RUST = 0, IMG_INK = 4, IMG_PAPER, IMG_FRAME, IMG_RAIL, IMG_NONE = IMG_RAIL + 6, IMG_CUT, IMG_HELP = IMG_CUT + 4, IMG_ICON = IMG_HELP + 8, IMG_COUNT = IMG_ICON + 8 };
static uint8_t pointer(int image) { return (uint8_t)(SPRITES / 64 + image); }

// ---- the page's rows ----
enum Kind : uint8_t { TITLE, GROUP, OPTION, HELP, CHOICE, NOTE, PORT, PORT_NOTE, MIDI_NOTE, HEADING, C80_CHOICE, C80_COLOUR, BLANK, END };
struct Row { Kind kind; uint8_t item; int16_t n; };
enum { MAX_ROWS = 330 };                       // (a list of 128 ROMs is 129; each choice has a note at most)

struct State {
  OptionsView view;
  Row row[MAX_ROWS];
  int rows, childAt, children;                 // the open option's rows, all of them; the first is at childAt
  int cur;                                     // the option chosen
  bool open;
  int pick;                                    // in it: the choice, MIDI's interface, the 80 columns' line (0-5)
  uint8_t port;                                // MIDI's page's
  bool unknown, only;                          // and its SID drums of unknown tunes; silent on the SID
  uint8_t learned; bool forget, forgetKept;    // how many it remembers; to be forgotten: here, and as the page was left
  char last[40];                               // the last tune, in words
  bool c80Default;
  uint8_t c80[3];                              // text, background, border
  int moving, shown;                           // 1 opening, -1 closing: SHOWN lines of its rows are out
  bool closeAfter;                             // (scrolling to its header first)
  uint8_t bar[38]; int bars;                   // the reversed characters in use (BAR)
  int pending;                                 // a key pressed meanwhile
  uint32_t keyAt, holdUntil;
  bool idle; int dir;
  int cut;                                     // the page folding away at the end: rows from here are gone
  const char* bottom[2];
  uint8_t bottomColour;
  const char* const* help;                     // the view TALL: the key help's 8 words
  struct { int8_t image, down; } cut4[4];      // and the images cut at the page's edges (sprites 1, 2, 6, 7): moved DOWN lines
  struct { uint8_t image, colour; char word[5]; } icon[8];              // the features in the upper border
  // what goes out in the border
  uint8_t s1[1000], s2[1000], col[1000], colNow[1000];
  uint8_t reg[0x2F]; bool regSet[0x2F];
  // the raster
  bool raster; uint32_t lineNs, syncUs; int syncLine, lines, late, missed;
  // the sound playing
  const struct Sound* sound; int soundAt; uint8_t soundOn;   // (its volume)
};
#define S (*(State*)(ram + 0x8000))
static_assert(0x8000 + sizeof(State) <= OPT_CART_OK && OPT_CART_OK + OPT_CART_OK_SIZE <= 0x9FC0,
              "the menu's part of ram[]: $9FC0 and up are the registers and the sprite pointers sent");

// ---- texts ----
static const char* const GROUPS[3] = { "PROCESSOR", "MEMORY AND ROMS", "SCREEN AND SOUND" };
static const char* const COLOUR_NAMES[16] = {
  "Black", "White", "Red", "Cyan", "Purple", "Green", "Blue", "Yellow",
  "Orange", "Brown", "Light red", "Dark grey", "Grey", "Light green", "Light blue", "Light grey",
};
// What the list's cartridge I has at $DF00 (nullptr: nothing to choose), F1: with the key. Another than the ROM library's:
// that too, or a library uploaded again looks as if it did nothing (the board's choice comes first).
static const char* df00Text(int i, bool f1) {
  static const char* const T[2][2][2] = {
    { { "$DF00: 256B RAM", "$DF00: 256B RAM    F1 changes it" }, { "$DF00: 256B RAM (library: REU)", "$DF00: 256B RAM (library: REU) F1" } },
    { { "$DF00: the REU", "$DF00: the REU     F1 changes it" }, { "$DF00: the REU (library: RAM)", "$DF00: the REU (library: RAM)  F1" } } };
  const Df00 d = optCartDf00(i);
  return d == DF00_RAM || d == DF00_REU ? T[d == DF00_REU][optCartDf00Own(i)][f1] : nullptr;
}
static const char* helpText(int item) {
  static const char* const HELP_TEXT[ITEM_COUNT] = {
    "Which processor runs the C64", "The most it runs at. 1 MHz = a C64", "How programs switch the speed",
    "Extra memory, for programs using it", "The C64's operating system", "The C64's BASIC language",
    "None: a real one still works", "An 80 column screen for BASIC", "The boot tune and the menu's sounds",
    "MIDI drum fill at start (SID drums)", "Music keyboards, synths, computers",
  };
  if (item == ITEM_BOOT && optPassive()) return "Passive: 1MHz 40 cols 8K/16K carts";
  if (item == ITEM_REU && optDf00() == DF00_RAM) return "Off: the cartridge's RAM is at $DF00";
  if (item == ITEM_REU && optDf00() == DF00_ITSELF) return "Off: the cartridge uses $DF00 itself";
  if (optLocked(item)) return "Fixed in passive mode";
  if (item == ITEM_CART && (optDf00() == DF00_RAM || optDf00() == DF00_REU)) return df00Text(optCurrent(ITEM_CART), true);
  if (optIsList(item) && optNoLibrary()) return "No ROM library (tools/romscan.py)";
  return HELP_TEXT[item];
}
static const char* noteText(int item, int i) {               // under a choice; nullptr: none
  static const char* const MODES[4] = {
    "The board does nothing", "1 MHz, 40 columns, 8K/16K carts", "The C64's processor, 1 to 64 MHz", "As a SuperCPU: 20 MHz, up to max" };
  static const char* const TURBO[4] = {
    "Programs can't change it", "1 MHz until a program turns it up", "Programs pick any speed up to it", "The same, with bit 0 as its switch" };
  if (item == ITEM_CART) return optCartCant(i) ? "Not supported yet" : df00Text(i, S.pick == i);
  return item == ITEM_BOOT ? MODES[i & 3] : item == ITEM_TURBO ? TURBO[i & 3] : nullptr;
}

// ---- the page, from what is chosen and open ----
static void add(Kind k, int item = 0, int n = 0) { if (S.rows < MAX_ROWS) S.row[S.rows++] = { k, (uint8_t)item, (int16_t)n }; }
static void addChildren(int item) {
  if (item == ITEM_MIDI) {
    add(HEADING, item, 0);
    for (int i = 0; i < MIDI_PORT_COUNT; i++) add(PORT, item, i);
    for (int i = 0; i < 3; i++) add(PORT_NOTE, item, i);
    add(HEADING, item, 1);
    for (int i = 1; i < MIDI_COUNT; i++) add(CHOICE, item, i);
    for (int i = 0; i < 4; i++) add(MIDI_NOTE, item, i);
    add(HEADING, item, 2);
  } else if (item == ITEM_COL80) {
    for (int i = 0; i < 2; i++) add(C80_CHOICE, item, i);
    add(BLANK);
    add(HEADING, item, 3);
    for (int i = 0; i < 4; i++) add(C80_COLOUR, item, i);
  } else {
    for (int i = 0; i < optCount(item); i++) {
      if (!optAllowed(item, i) && !(item == ITEM_CART && optCartCant(i))) continue;
      add(CHOICE, item, i);
      if (noteText(item, i)) add(NOTE, item, i);
    }
  }
  add(BLANK);
}
// A blank row after each section's bar, each option and what is open in it. (Not every second row: evenly spaced lines of
// text flicker as they scroll, test_optionspage.cpp.)
// The open option's rows are as many as SHOWN lines hold; the view's gap is what is left of them.
static void build() {
  static const uint8_t FIRST[3] = { ITEM_BOOT, ITEM_REU, ITEM_COL80 };
  S.rows = 0; S.view.gapRow = -1; S.view.gap = 0;
  for (int i = 0; i < 3; i++) add(TITLE, 0, i);
  for (int item = 0, g = 0; item < ITEM_COUNT; item++) {
    if (g < 3 && FIRST[g] == item) { add(GROUP, 0, g++); add(BLANK); }
    add(OPTION, item);
    add(HELP, item);
    add(BLANK);
    if (S.open && item == S.cur) {
      S.childAt = S.rows;
      addChildren(item);
      S.children = S.rows - S.childAt;
      if (S.moving) {
        if (S.rows > S.childAt + S.shown / 8) S.rows = S.childAt + S.shown / 8;
        S.view.gap = S.shown & 7;
        S.view.gapRow = S.rows;
      }
    }
  }
  add(END, 0, 0); add(END, 0, 1);
}
static bool isPick(const Row& r) {
  switch (r.kind) {
    case CHOICE: return S.pick == r.n;
    case C80_CHOICE: return S.pick == r.n;
    case C80_COLOUR: return S.pick == r.n + 2;
    default: return false;
  }
}
static int findRow(bool header) {              // the option's, or in it the choice's
  int at = 0;
  for (int i = 0; i < S.rows; i++) {
    const Row& r = S.row[i];
    if (r.kind == OPTION && r.item == S.cur) { at = i; if (header || !S.open) return i; }
    if (S.open && i > at && at && isPick(r)) return i;
  }
  return at;
}

static bool canOpen(int item) { return !optLocked(item) || item == ITEM_COL80 || item == ITEM_MIDI; }

// ---- drawing a row ----
// The characters: 0-63 the C64's, with the capitals; LOWER the small letters; 64-127 and from 192 the metal's; BAR those of
// the chosen line, reversed: only the ones in it now (at most 36 differ), as all of them reversed don't fit.
enum { LOWER = 128, BAR = LOWER + 26 };
static_assert(BAR + sizeof S.bar == 192 && GFX_CHARS <= 128, "the metal's characters are next");
static uint8_t screencode(char c) {
  if (c >= 'a' && c <= 'z') return (uint8_t)(LOWER + c - 'a');
  if (c >= 'A' && c <= 'Z') return (uint8_t)(c - 64);
  if (c >= ' ' && c <= '?') return (uint8_t)c;
  return c == '@' ? 0 : c == '^' ? 30 : c == '_' ? 31 : ' ';      // ^ up arrow, _ left arrow
}
static const uint8_t* glyph(uint8_t code) { return charROM + (code < 64 ? code * 8 : 2048 + (code - LOWER + 1) * 8); }
static uint8_t reversed(uint8_t code) {
  int i = 0;
  while (i < S.bars && S.bar[i] != code) i++;
  if (i == (int)sizeof S.bar) return code;
  if (i == S.bars) S.bar[S.bars++] = code;
  return (uint8_t)(BAR + i);
}
// A ROM's name (the library's are capitals), as one would write it. Words with digits and the short ones stay as they are.
static const char* romText(const char* s, char* t, int size) {
  static const char* const WORDS[] = { "JiffyDOS", "SpeedDOS", "SuperCPU", "KERNAL", "BASIC", "GEOS", "EXOS", "the", "of", "and", "for", "a", "Max", "Man",
                                       "Pac", "Ice", "Mon", "Up", "Bug" };
  const char* c = s;
  while (*c && !(*c >= 'a' && *c <= 'z')) c++;
  if (*c) return s;                            // (not a library's)
  int n = 0;
  while (*s && n < size - 1) {
    if (!(*s >= 'A' && *s <= 'Z') && !(*s >= '0' && *s <= '9')) { t[n++] = *s++; continue; }
    const int at = n;
    bool digits = false;
    while (((*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9')) && n < size - 1) { digits |= *s <= '9'; t[n++] = *s++; }
    if (digits) continue;
    const char* word = nullptr;
    for (const char* w : WORDS) {
      int i = 0;
      while (i < n - at && w[i] && (w[i] & 0x5F) == t[at + i]) i++;
      if (i == n - at && !w[i]) word = w;
    }
    if (word && (at || *word < 'a')) memcpy(t + at, word, (size_t)(n - at));
    else if (word || n - at > 3) for (int i = at + 1; i < n; i++) t[i] |= 0x20;
  }
  t[n] = 0;
  return t;
}
struct Cells { uint8_t ch[40], col[40]; };
static void put(Cells& c, int x, const char* s, uint8_t colour, int width = 0, bool reverse = false) {
  for (int n = 0; x + n < 40 && (*s || n < width); n++) {
    const uint8_t code = screencode(*s ? *s++ : ' ');
    c.ch[x + n] = reverse ? reversed(code) : code;
    c.col[x + n] = colour;
  }
}
static void metal(Cells& c, int row) {
  for (int x = 0; x < 40; x++) { c.ch[x] = GFX_ROW[row][x]; c.col[x] = c.ch[x] == 32 ? (uint8_t)WHITE : (uint8_t)METAL; }
}
static void drawRow(const Row& r, Cells& c) {
  char t[48], name[33];
  memset(c.ch, ' ', 40); memset(c.col, WHITE, 40);
  if (r.kind == TITLE) { metal(c, r.n); if (r.n == 1) put(c, 10, " CHIMERA-64 OPTIONS ", WHITE, 20); return; }
  if (r.kind == END) { metal(c, 4 + r.n); return; }
  if (r.kind == GROUP) {
    metal(c, 3);
    snprintf(t, sizeof t, " %s ", GROUPS[r.n]);
    put(c, 3, t, CYAN);
    return;
  }
  c.ch[0] = GFX_RAIL[0]; c.ch[39] = GFX_RAIL[1]; c.col[0] = c.col[39] = METAL;
  const bool here = r.item == S.cur, on = here && !S.open;
  switch (r.kind) {
    case OPTION: {
      put(c, 1, here && S.open ? "-" : canOpen(r.item) ? "+" : " ", here ? YELLOW : GREEN);
      put(c, 3, optLabel(r.item), here ? WHITE : CYAN, 10);
      const char* const v = here && S.open && r.item == ITEM_MIDI ? "" : optIsList(r.item) ? romText(optValue(r.item), name, sizeof name) : optValue(r.item);
      snprintf(t, sizeof t, on && !optLocked(r.item) ? "<%.24s>" : " %.24s ", v);
      put(c, 13, t, here ? YELLOW : WHITE, 26, on);
      break;
    }
    case HELP: put(c, 3, helpText(r.item), GREEN, 36); break;
    case CHOICE: {
      const bool sel = S.pick == r.n;
      snprintf(t, sizeof t, " %.33s", r.item == ITEM_MIDI ? midiInterface((uint8_t)r.n).label :
               optIsList(r.item) ? romText(optChoice(r.item, r.n), name, sizeof name) : optChoice(r.item, r.n));
      put(c, 2, t, sel ? YELLOW : r.item == ITEM_CART && optCartCant(r.n) ? GREEN : WHITE, 36, sel);
      break;
    }
    case NOTE: put(c, 5, noteText(r.item, r.n), GREEN); break;
    case PORT:
      put(c, 2, S.port == r.n ? ">" : " ", YELLOW);
      put(c, 3, midiMenuPort((uint8_t)r.n), S.port == r.n ? YELLOW : WHITE);
      break;
    case PORT_NOTE: put(c, 4, midiMenuPortHelp(S.port, r.n), GREEN, 35); break;
    case MIDI_NOTE:
      if (r.n == 1 && S.pick == MIDI_SID_DRUMS) {
        put(c, 2, S.only ? "SID drums: MIDI          D changes it" : "SID drums: Both          D changes it", YELLOW);
        break;
      }
      if (r.n == 2 && S.pick == MIDI_SID_DRUMS) {              // (midi.cpp's wanted(), midiBoot(): then nothing listens)
        const char* const off = settings.col80 ? "OFF: they need 80 COLUMNS off" : optCartBanked() ? "OFF: not with this CARTRIDGE" : nullptr;
        put(c, 2, off ? off : S.last, WHITE, 37);
        break;
      }
      if (r.n == 3 && S.pick == MIDI_SID_DRUMS) {
        if (!S.learned) snprintf(t, sizeof t, "Learned tunes: none");
        else if (S.forget) snprintf(t, sizeof t, "Learned tunes: forget    F keeps them");
        else snprintf(t, sizeof t, "Learned tunes: %-2d      F forgets them", S.learned);
        put(c, 2, t, S.learned ? YELLOW : GREEN);
        break;
      }
      put(c, 2, midiInterface((uint8_t)S.pick).notes[r.n], GREEN, 37); break;
    case HEADING: {
      if (r.n == 2 && S.pick == MIDI_SID_DRUMS) {              // (in place of what it doesn't go with)
        put(c, 2, S.unknown ? "Unknown tunes: on        U changes it" : "Unknown tunes: off       U changes it", YELLOW);
        break;
      }
      static const char* const TEXT[4] = { "PORT (left/right)", "CARTRIDGE (up/down)", "Not with FC3, EasyFlash, Simons BASIC", "COLOURS (D: defaults)" };
      put(c, 2, TEXT[r.n], CYAN);
      break;
    }
    case C80_CHOICE: {
      const bool sel = S.pick == r.n, set = settings.col80 == r.n;
      put(c, 2, set ? ">" : " ", YELLOW, 1, sel);
      put(c, 3, optChoice(ITEM_COL80, r.n), sel || set ? YELLOW : WHITE, 28, sel);
      break;
    }
    case C80_COLOUR: {
      static const char* const TEXT[4] = { "Text", "Background", "Border", "Shown in" };
      const bool sel = S.pick == r.n + 2;
      put(c, 3, TEXT[r.n], sel ? WHITE : CYAN, 11);
      snprintf(t, sizeof t, sel ? "<%s>" : " %s ", r.n == 3 ? settings.col80Colour ? "All colours" : "One colour" : COLOUR_NAMES[S.c80[r.n] & 15]);
      put(c, 14, t, sel ? YELLOW : WHITE, 14, sel);
      break;
    }
    default: break;
  }
}

// ---- a frame, made up ahead ----
static void reg(int r, uint8_t v) { S.reg[r] = v; }
static void sprite(int n, int x, int line, int image) {      // LINE: its first on the screen
  const int y = line - 1;
  if (y < 0 || y > 250) return;
  x += 24;
  reg(n * 2, (uint8_t)x); reg(n * 2 + 1, (uint8_t)y);
  if (x & 256) S.reg[0x10] |= (uint8_t)(1 << n);
  S.reg[0x15] |= (uint8_t)(1 << n);
  ram[0x9FF8 + n] = pointer(image);            // (sent with the rest)
}
static bool onShow(int line, int height) { return line + height > OptionsView::TOP && line <= S.view.split(); }
// A sprite that may be over the page's edge. TALL, it would show in the open border, and those at the bottom must be over
// before the key help's sprites: it stays in lines 57-246 (not 55: $D001 = 54, 55 match in lines 310, 311 too), and its image
// is a copy moved the rest of the way.
static void edgeSprite(int n, int x, int line, int image) {
  enum { FIRST = 57, LAST = 226 };
  const int to = line < FIRST ? FIRST : line > LAST ? LAST : line, slot = n < 3 ? n - 1 : n - 4;
  if (!S.view.tall || to == line) { sprite(n, x, line, image); return; }
  S.cut4[slot] = { (int8_t)image, (int8_t)(line - to) };
  sprite(n, x, to, IMG_CUT + slot);
}
static void icons();
static void compose() {
  const OptionsView& v = S.view;
  const int blank = v.blankRow();
  S.bars = 0;
  memset(S.s1, ' ', 1000); memset(S.s2, ' ', 1000); memset(S.col, WHITE, 1000);
  for (int k = 0; k <= S.view.shown(); k++) {
    const int i = v.top() + k;
    if (i >= S.rows || i >= S.cut) continue;
    Cells c;
    drawRow(S.row[i], c);
    memcpy(S.s1 + k * 40, c.ch, 40);
    memcpy(S.col + k * 40, c.col, 40);
  }
  for (int i = 0; i < 2 && !v.tall; i++) {
    Cells c;
    memset(c.ch, ' ', 40); memset(c.col, S.bottomColour, 40);
    uint8_t colour = S.bottomColour;
    int x = 2;
    for (const char* t = S.bottom[i]; *t && x < 40; t++) {
      if (*t == '|') { colour = colour == WHITE ? S.bottomColour : (uint8_t)WHITE; continue; }
      const char one[2] = { *t, 0 };
      put(c, x++, one, colour);
    }
    memcpy(S.s2 + (blank + 1 + i) * 40, c.ch, 40);
    memcpy(S.col + (blank + 1 + i) * 40, c.col, 40);
  }
  // Sprites: 1, 2 rust; 3, 4, 5 the 80 columns' little screen; 6, 7 the rails across the gap. Not 0: a write can be lost
  // in its first line.
  S.reg[0x10] = S.reg[0x15] = 0;
  for (int n = 0; n < 8; n++) ram[0x9FF8 + n] = pointer(IMG_NONE);
  for (auto& c : S.cut4) c.image = -1;
  if (v.tall) icons();
  const int end = (S.rows - 2) * 8;
  for (int i = 0; i < 4; i++) {
const int y = (i < 2 ? 0 : end) + GFX_RUST_AT[i][1], line = v.lineOf(y);
    if (onShow(line, 21) && y + 21 <= S.cut * 8) edgeSprite(1 + (i & 1), GFX_RUST_AT[i][0], line, IMG_RUST + i);
  }
  if (S.open && !S.moving && S.cur == ITEM_COL80) {
    const int line = v.lineOf((S.childAt + 3) * 8) + 3;
    if (onShow(line, 42) && (!v.tall || (line >= 57 && line + 42 <= OptionsView::BOTTOM)) && S.cut >= S.childAt + 9) for (int i = 0; i < 3; i++) sprite(3 + i, 256, line, IMG_INK + i);
    for (int i = 0; i < 3; i++) reg(0x27 + 3 + i, S.c80[i]);
  }
  if (const int l = v.gapStart()) for (int i = 0; i < 2; i++) edgeSprite(6 + i, i ? 312 : 0, l, IMG_RAIL + i * 3 + v.gap / 2 - 1);
}

// ---- the features, in the upper border (TALL) ----
// What the options chosen come to when the C64 starts: grey = off. No icon says that something is plugged in.
static void icons() {
  enum { CPU510, CPU816, REU, MIDI, WIFI, VDC, DRUMS, SCREEN40, SCREEN80, ROM };          // (GFX_ICON)
  const auto set = [](int n, int image, int colour, const char* word) {
    S.icon[n].image = (uint8_t)image; S.icon[n].colour = (uint8_t)colour;
    snprintf(S.icon[n].word, sizeof S.icon[n].word, "%s", word);
  };
  const int boot = optCurrent(ITEM_BOOT);      // off, passive, 6510, 65816
  const bool on = boot > 0, cpu = boot > 1;
  char t[5] = {};
  const char* v = optValue(ITEM_SPEED);        // "20 MHz (SuperCPU)", "Max"
  int n = 0;
  while (n < 2 && v[n] >= '0' && v[n] <= '9') { t[n] = v[n]; n++; }
  if (n) t[n] = 'M';
  set(0, boot == 3 ? CPU816 : CPU510, !on ? DARK_GREY : cpu ? LIGHT_BLUE : LIGHT_GREY, !cpu ? "1M" : n ? t : "MAX");   // (the real one: grey metal)
  memset(t, 0, sizeof t);
  v = optValue(ITEM_REU);                      // "512KB (1750)", "8MB", "Off"
  const bool reu = on && v[0] >= '0' && v[0] <= '9';
  for (n = 0; reu && n < 4 && v[n] && v[n] != ' '; n++) t[n] = v[n];
  set(1, REU, reu ? GREEN : DARK_GREY, reu ? t : "OFF");
  const bool port = cpu && !optCartBanked() && settings.midi && settings.midiPort;
  const bool drums = port && settings.midi == MIDI_SID_DRUMS && !settings.col80;
  const bool modem = port && settings.midi == MIDI_SWIFTLINK;
  const bool midi = port && !modem && (drums || settings.midi != MIDI_SID_DRUMS);
  set(2, MIDI, midi ? LIGHT_GREY : DARK_GREY, !midi ? "MIDI" : settings.midiPort >= MIDI_PORT_USB ? "USB" : "DIN");
  set(3, WIFI, modem && settings.midiPort == MIDI_PORT_SERIAL ? CYAN : DARK_GREY, "WIFI");
  set(4, VDC, DARK_GREY, "VDC");               // (the board's end of the link to it isn't there yet)
  set(5, DRUMS, drums ? RED : DARK_GREY, "");                    // (always channel 10: no word)
  const bool col80 = cpu && settings.col80;
  set(6, col80 ? SCREEN80 : SCREEN40, on ? LIGHT_BLUE : DARK_GREY, col80 ? "80" : "40");
  n = 0;
  memset(t, 0, sizeof t);
  if (on) for (int i = 0; i < 3; i++) if (optCurrent(ITEM_KERNAL + i)) t[n++] = "KBC"[i];
  set(7, ROM, n ? GREY : DARK_GREY, n ? t : "C64");         // (its word: iconWordColour())
}

// ---- out to the C64 ----
static void poke(uint16_t a, uint8_t b) {      // RAM: only what changes (the Pico has a copy, which the emulator reads)
  if (ram[a] == b) return;
  ram[a] = b;
  writeByte(a, b);
}
static void io(uint16_t a, uint8_t b) { writeIOByte(a, b); }

// ---- sounds: voice 1's pitch, a step a frame ----
struct Sound { uint8_t wave, decay, count; uint8_t pitch[24]; };            // (pitch: $D401)
static const Sound MOVED = { 0x10, 0x03, 2, { 0x24, 0x20 } };
static const Sound CHANGED = { 0x10, 0x04, 5, { 0x30, 0x30, 0x40, 0x40, 0x40 } };
static const Sound OPENED = { 0x10, 0x09, 9, { 0x10, 0x14, 0x18, 0x1C, 0x20, 0x26, 0x2C, 0x34, 0x3C } };
static const Sound CLOSED = { 0x10, 0x09, 8, { 0x3C, 0x32, 0x2A, 0x22, 0x1C, 0x17, 0x13, 0x10 } };
// Out of the menu: the jingle (C64Prg/boot_sid.inc) played backwards: its three strikes an octave down each, every one
// swelling (a slow attack) up to where it stops (no waveform). { frame, register, value }, in order. The envelopes have two
// frames after each to get back to 0, so that the next swell starts on time.
static const Sound GOING = { 0, 0, 22, {} };                                // (its frames)
static const uint8_t BACKWARDS[][3] = {
  { 0, 24, 0x0F }, { 0, 2, 0x85 }, { 0, 3, 0x03 }, { 0, 0, 0x68 }, { 0, 1, 0xAF }, { 0, 7, 0xA1 }, { 0, 8, 0x6D },
  { 0, 14, 0xDA }, { 0, 15, 0x2B }, { 0, 19, 0x9F }, { 0, 18, 0x11 }, { 5, 12, 0x8F }, { 5, 11, 0x15 }, { 7, 5, 0x5F },
  { 7, 4, 0x41 }, { 10, 4, 0x00 }, { 10, 11, 0x00 }, { 10, 18, 0x00 }, { 12, 0, 0xB4 }, { 12, 1, 0x57 }, { 12, 7, 0xD1 },
  { 12, 8, 0x36 }, { 12, 14, 0xED }, { 12, 15, 0x15 }, { 12, 12, 0x6F }, { 12, 19, 0x6F }, { 12, 11, 0x15 },
  { 12, 18, 0x11 }, { 13, 5, 0x4F }, { 13, 4, 0x41 }, { 15, 4, 0x00 }, { 15, 11, 0x00 }, { 15, 18, 0x00 }, { 17, 0, 0xDA },
  { 17, 1, 0x2B }, { 17, 7, 0x68 }, { 17, 8, 0x1B }, { 17, 14, 0xF7 }, { 17, 15, 0x0A }, { 17, 12, 0x7F }, { 17, 19, 0x7F },
  { 17, 11, 0x15 }, { 17, 18, 0x11 }, { 19, 5, 0x4F }, { 19, 4, 0x41 }, { 21, 4, 0x00 }, { 21, 11, 0x00 }, { 21, 18, 0x00 } };
static void play(const Sound& s) { if (!settings.muteBootSid) { S.sound = &s; S.soundAt = -1; } }
static void soundFrame() {
  if (settings.muteBootSid) {
    if (S.soundOn) { io(0xD404, 0); io(0xD418, 0); S.soundOn = 0; }
    S.sound = nullptr;
    return;
  }
  const uint8_t volume = jingleSidVolume(settings.jingleVolume, 8);
  if (S.soundOn != volume) { io(0xD418, volume); S.soundOn = volume; }
  if (!S.sound) return;
  const Sound& s = *S.sound;
  if (&s == &GOING && S.soundAt >= 0) {
    if (S.soundAt < s.count) for (const auto& w : BACKWARDS) if (w[0] == S.soundAt) io((uint16_t)(0xD400 + w[1]), w[1] == 24 ? jingleSidVolume(settings.jingleVolume, w[2]) : w[2]);
    if (S.soundAt++ >= s.count) S.sound = nullptr;
    return;
  }
  if (S.soundAt < 0) {                         // a frame with the envelope at its fastest: the next note starts at once
    io(0xD404, s.wave); io(0xD405, 0); io(0xD406, 0);
  } else if (S.soundAt < s.count) {
    io(0xD400, 0); io(0xD401, s.pitch[S.soundAt]);
    if (!S.soundAt) { io(0xD405, s.decay); io(0xD404, (uint8_t)(s.wave | 1)); }
  } else {
    io(0xD404, s.wave); io(0xD405, 0);
    S.sound = nullptr;
    return;
  }
  S.soundAt++;
}

// ---- the raster ----
// Waits for a line of the lower border and notes when it began. False: no raster (the page then has no splits).
static bool syncBorder() {
  const uint32_t t0 = time_us_32();
  uint8_t l;
  while ((l = readIOByte(0xD012)) < OptionsView::BOTTOM + 1) if (time_us_32() - t0 > 40000u) return false;   // (only 248-255 are)
  uint8_t next;
  while ((next = readIOByte(0xD012)) == l) if (time_us_32() - t0 > 40000u) return false;
  S.syncUs = time_us_32() - 1;
  S.syncLine = next < OptionsView::BOTTOM ? 256 : next;
  return true;
}
// TALL: the same below the key help, lines 273-311 (its sprites take the bus: a line's start isn't seen there).
static bool syncBelow() {
  const uint32_t t0 = time_us_32();
  for (;;) {
    if (time_us_32() - t0 > 40000u) return false;
    const uint8_t l = readIOByte(0xD012);
    if (l < 17 || l > 53 || !(readIOByte(0xD011) & 0x80)) continue;
    const uint8_t from = readIOByte(0xD012);
    uint8_t next;
    while ((next = readIOByte(0xD012)) == from) if (time_us_32() - t0 > 40000u) return false;
    if (next != from + 1) continue;
    S.syncUs = time_us_32() - 1;
    S.syncLine = 256 + next;
    return true;
  }
}
static void measureRaster() {
  S.raster = syncBorder();
  if (!S.raster) return;
  const uint32_t t0 = S.syncUs; const int l0 = S.syncLine;
  sleep_us(1000);                              // (past line 255)
  if (!(S.raster = syncBorder())) return;
  const uint32_t us = S.syncUs - t0;           // PAL 19.95ms, NTSC 16.7
  S.lines = us > 18300 ? 312 : 263;
  S.lineNs = us * 1000u / (uint32_t)(S.lines + S.syncLine - l0);
  S.view.tall = S.lines == 312;                // (NTSC's lower border is too short on many screens)
}
static uint32_t lineAt(int line) { return S.syncUs + (uint32_t)(S.lines - S.syncLine + line) * S.lineNs / 1000u; }   // of the coming frame
// Writes REGS in LINE of the coming frame, from its cycle ~22 on: past where a badline would start, long before the next's.
static void __attribute__((noinline)) at(int line, const uint8_t (*regs)[2], int count, uint32_t cycle = 22) {
  const uint32_t when = lineAt(line) + cycle;
  while ((int32_t)(time_us_32() - when) < -40) {}
  const uint32_t irqs = save_and_disable_interrupts();
  while ((int32_t)(time_us_32() - when) < 0) {}
  if ((int32_t)(time_us_32() - when) > 12) S.late++;
  for (int i = 0; i < count; i++) writeIOByte((uint16_t)(0xD000 + regs[i][0]), regs[i][1]);
  restore_interrupts(irqs);
}

// The key help in the border: 4 words of 6 characters in 2 lines, a key and what it does, each 2 sprites wide.
static const uint8_t HELP_X[4] = { 16, 72, 176, 232 };
static void helpImages() {
  for (int n = 0; n < 8; n++) {
    uint8_t d[64] = {};
    for (int row = 0; row < 2; row++) {
      const char* const w = S.help[row * 4 + n / 2];
      const int len = (int)strlen(w);
      for (int i = 0; i < 3; i++) if ((n & 1) * 3 + i < len)
        for (int y = 0; y < 8; y++) d[(row * 11 + y) * 3 + i] = glyph(screencode(w[(n & 1) * 3 + i]))[y];
    }
    for (int i = 0; i < 63; i++) poke((uint16_t)(SPRITES + (IMG_HELP + n) * 64 + i), d[i]);
  }
}
static void cutImages() {
  for (int s = 0; s < 4; s++) {
    if (S.cut4[s].image < 0) continue;
    for (int y = 0; y < 21; y++) for (int i = 0; i < 3; i++) {
      const int from = y - S.cut4[s].down;
      poke((uint16_t)(SPRITES + (IMG_CUT + s) * 64 + y * 3 + i), from >= 0 && from < 21 ? ram[SPRITES + S.cut4[s].image * 64 + from * 3 + i] : 0);
    }
  }
}
enum { ICON_WORD = 14 };                       // its line in the image; the one above it is empty
static void iconImages() {
  for (int n = 0; n < 8; n++) {
    uint8_t d[63] = {};
    for (int i = 0; i < 63; i++) {
      const uint8_t b = GFX_ICON[S.icon[n].image][i], hi = b & 0xAA;
      d[i] = S.icon[n].colour == DARK_GREY ? hi : b;                             // (off: one grey, its shadows black)
    }
    int x = (24 - (int)strlen(S.icon[n].word) * 5) / 2 + 1;
    for (const char* w = S.icon[n].word; *w; w++, x += 5) for (int l = 0; l < 7; l++) {
      const uint32_t b = (uint32_t)GFX_SMALL[(*w & 63) * 8 + l] << 19 >> x;      // (screen codes: capitals and digits)
      for (int i = 0; i < 3; i++) d[(ICON_WORD + l) * 3 + i] |= (uint8_t)(b >> (16 - i * 8));
    }
    for (int i = 0; i < 63; i++) poke((uint16_t)(SPRITES + (IMG_ICON + n) * 64 + i), d[i]);
  }
}
static uint8_t iconWordColour(int n) { return S.icon[n].colour == GREY ? (uint8_t)LIGHT_GREY : S.icon[n].colour; }   // (grey letters are hard to read)
static bool isSpriteReg(int i) { return i <= 0x10 || i == 0x15 || i == 0x17 || i == 0x1C || i == 0x1D || i == 0x25 || i == 0x26 || (i >= 0x27 && i <= 0x2E); }
static void vicReg(int i, int b) { ram[0x9FC0 + i] = (uint8_t)b; io((uint16_t)(0xD000 + i), (uint8_t)b); }
// Line 5 on: the icons (not before: line 285 is 29 too). They are lines 30-50.
static void iconsOn() {
  int high = 0;
  vicReg(0x1C, 0xFF); vicReg(0x1D, 0); vicReg(0x17, 0); vicReg(0x25, BLUE); vicReg(0x26, WHITE);      // (metal: white, its colour, blue)
  for (int n = 0; n < 8; n++) {
    const int x = 24 + 8 + n * 40;
    if (x > 255) high |= 1 << n;
    vicReg(n * 2, x & 255); vicReg(n * 2 + 1, OptionsView::ICONS - 1); vicReg(0x27 + n, S.icon[n].colour);
  }
  vicReg(0x10, high); vicReg(0x15, 0xFF);
}
// Line 51 on: the page's own sprites, from line 57 on (edgeSprite()).
static void pageSprites() {
  for (int n = 0; n < 8; n++) poke((uint16_t)(SCREEN1 + 0x3F8 + n), ram[0x9FF8 + n]);
  for (int i = 0; i < 0x2F; i++) if (isSpriteReg(i) && i != 0x15) vicReg(i, S.reg[i]);
  vicReg(0x15, S.reg[0x15]);
}
static void topEvent() { const uint8_t w[1][2] = { { 0x11, S.view.d011() } }; at(OptionsView::TOP - 1, w, 1, 62); }   // in the side border
// The split, then the key help's sprites: the page's are over (edgeSprite()), these start in line 251.
static void helpEvents() {
  const uint8_t w[2][2] = { { 0x11, S.view.d011Split() }, { 0x18, D018_2 } };
  at(S.view.split(), w, 2);
  uint8_t r[30][2]; int n = 0, high = 0;
  const auto add = [&](int a, int b) { r[n][0] = (uint8_t)a; r[n++][1] = (uint8_t)b; if (a != 0x11) ram[0x9FC0 + a] = (uint8_t)b; };
  add(0x11, OptionsView::d011Open());
  add(0x1C, 0); add(0x1D, 0); add(0x17, 0);
  for (int i = 0; i < 8; i++) {
    const int x = 24 + HELP_X[i / 2] + (i & 1) * 24;
    if (x > 255) high |= 1 << i;
    add(i * 2, x & 255); add(i * 2 + 1, OptionsView::HELP - 1);
    add(0x27 + i, i & 2 ? S.bottomColour : WHITE);
  }
  add(0x10, high); add(0x15, 0xFF);
  at(OptionsView::BOTTOM + 1, r, n);
}

// Shows what compose() made, reads the keys, makes the two changes on the way down the screen. Returns the key.
static int frame() {
  const OptionsView& v = S.view;
  const uint32_t before = S.syncUs;
  const bool ok = S.raster && (v.tall ? syncBelow() : syncBorder());
  // A frame missed has no changes on its way down, so it looks different: nothing between two of them may take so long.
  if (ok && S.syncUs - before > (uint32_t)S.lines * S.lineNs / 1000u * 3u / 2u) S.missed++;
  if (!ok) sleep_us(10000);
  reg(0x11, v.d011()); reg(0x18, D018_1);
  io(0xD011, (uint8_t)(S.reg[0x11] | (ok && v.tall ? OptionsView::NO_PICTURE : 0))); io(0xD018, D018_1);
  for (int i = 0; i < 0x2F; i++) {
    if (ok && v.tall && isSpriteReg(i)) continue;
    if (i == 0x11 || i == 0x18 || (i >= 0x12 && i <= 0x14) || (i >= 0x19 && i <= 0x1A) || i == 0x1E || i == 0x1F) continue;
    if (S.regSet[i] && ram[0x9FC0 + i] == S.reg[i]) continue;
    ram[0x9FC0 + i] = S.reg[i]; S.regSet[i] = true;
    io((uint16_t)(0xD000 + i), S.reg[i]);
  }
  if (ok && v.tall) vicReg(0x15, 0);
  for (int n = 0; n < 8; n++) poke((uint16_t)(SCREEN1 + 0x3F8 + n), ok && v.tall ? pointer(IMG_ICON + n) : ram[0x9FF8 + n]);
  for (int n = 0; n < S.bars; n++) for (int y = 0; y < 8; y++) poke((uint16_t)(CHARS + (BAR + n) * 8 + y), (uint8_t)~glyph(S.bar[n])[y]);
  // On the way to line 55: the icons, the page's sprites, the picture. They may come while the screen is written.
  enum { TOP_DONE = 4 };
  int top = ok && v.tall ? 0 : TOP_DONE;
  static const uint8_t TOP_LINE[TOP_DONE] = { 5, OptionsView::ICONS + ICON_WORD - 1, OptionsView::ICONS + 21, OptionsView::TOP - 1 };
  const auto toTop = [&](bool wait) {
    while (top < TOP_DONE) {
      const uint32_t when = lineAt(TOP_LINE[top]);
      if (!wait && (int32_t)(time_us_32() - when) < 0) return;
      while ((int32_t)(time_us_32() - when) < 0) {}
      if (top == 0) iconsOn();
      else if (top == 1) { const uint8_t w[2][2] = { { 0x1C, 1 << 5 }, { 0x2E, iconWordColour(7) } }; at(TOP_LINE[1], w, 2); for (const auto& r : w) ram[0x9FC0 + r[0]] = r[1]; }   // the words: one colour, finer (5, the drum, has none: it goes on)
      else if (top == 2) { if ((int32_t)(time_us_32() - when) > 90) S.late++; pageSprites(); }
      else topEvent();
      top++;
    }
  };
  int key = NONE;
  if (v.tall) { cutImages(); helpImages(); iconImages(); key = optInput(); }
  for (int i = 0; i < 25 * 40; i++) {
    if (top < TOP_DONE && !(i & 7)) toTop(false);
    poke((uint16_t)(SCREEN1 + i), S.s1[i]);
    poke((uint16_t)(SCREEN2 + i), S.s2[i]);
    if (S.colNow[i] != S.col[i]) { S.colNow[i] = S.col[i]; io((uint16_t)(COLOUR + i), S.col[i]); }
  }
  soundFrame();
  waitWriteCompleted();
  toTop(true);
  if (!v.tall) key = optInput();
  if (ok) {
    if (const int l = v.gapEvent()) { const uint8_t w[1][2] = { { 0x11, v.d011Below() } }; at(l, w, 1); }
    if (v.tall) { helpEvents(); return key; }
    const uint8_t w[2][2] = { { 0x11, v.d011Split() }, { 0x18, D018_2 } };
    at(v.split(), w, 2);
  }
  return key;
}

// ---- moving ----
static int lastPos() { const int p = S.rows * 8 + S.view.gap - S.view.height(); return p > 0 ? p : 0; }
static int clampPos(int p) { return p < 0 ? 0 : p > lastPos() ? lastPos() : p; }
static bool seen(int row) { return row * 8 >= S.view.pos && row * 8 + 8 <= S.view.pos + S.view.height(); }
enum { GLIDE = 48 };   // The most a long move or a long section's closing shows, in lines: only the last of it. All of it
                       // flickers: lines of text and space passing by (test_optionspage.cpp).
static int wantedPos() {
  const int row = findRow(S.moving != 0 || S.closeAfter);
  int p = S.view.pos;
  if (S.moving > 0) {                          // opening: its rows in view, but not at its header's cost
    const int end = (S.childAt + S.children + 1) * 8 - S.view.height(), head = (row - 1) * 8;
    if (p < end) p = end;
    if (p > head) p = head;
    return clampPos(p);
  }
  if (S.open && !S.closeAfter && !S.moving && S.cur == ITEM_MIDI)          // its notes, at the end
    return clampPos((S.childAt + S.children - 1) * 8 - S.view.height());
  if (S.open && !S.closeAfter && !S.moving && S.children <= S.view.shown()) {      // it fits: all of it, and no more moving
    const int end = (S.childAt + S.children) * 8 - S.view.height();
    if (p < end) p = end;
    if (p > S.childAt * 8) p = S.childAt * 8;
    return clampPos(p);
  }
  if (row <= 8) return 0;
  if (p < (row + 4) * 8 - S.view.height()) p = (row + 4) * 8 - S.view.height();
  if (p > (row - 3) * 8) p = (row - 3) * 8;
  return clampPos(p);
}
static void scroll(uint32_t now) {
  if (S.idle) {
    if ((int32_t)(now - S.holdUntil) < 0) return;
    const int p = clampPos(S.view.pos + S.dir);
    if (p == S.view.pos) S.dir = -S.dir; else S.view.pos = p;
    if (p == 0 || p == lastPos()) { S.dir = p ? -1 : 1; S.holdUntil = now + 2000; }
    return;
  }
  const int want = wantedPos();
  int d = want - S.view.pos;
  if (d > GLIDE) S.view.pos = want - GLIDE;    // (a long way)
  if (d < -GLIDE) S.view.pos = want + GLIDE;
  d = want - S.view.pos;
  int step = (d < 0 ? -d : d) / 6 + 1;
  if (step > 4) step = 4;                      // (faster, what passes by starts to flicker: test_optionspage.cpp)
  if (step > (d < 0 ? -d : d)) step = d < 0 ? -d : d;
  S.view.pos = clampPos(S.view.pos + (d < 0 ? -step : step));
}
static int openSpeed() { return S.children > 12 ? 4 : 2; }

static void bottomLines() {
  // |the keys| are white, what they do is cyan
  static const char* const CLOSED_KEYS[2] = { "|SPACE| show choices   |CRSR| move/change", "|RETURN| save+boot  |RUN/STOP| boot only" };
  static const char* const LOCKED[2] = { "|CRSR| move", CLOSED_KEYS[1] };                         // (nothing to open)
  static const char* const LIST[2] = { "|CRSR| move/page         |A-Z 0-9| jump", "|RETURN| choose          |RUN/STOP| back" };
  static const char* const CHOICES[2] = { "|CRSR| up/down move", LIST[1] };
  static const char* const MIDI_KEYS[2] = { "|CRSR| up/down cartridge    |L/R| port", LIST[1] };
  static const char* const C80[2] = { "|CRSR| choose/change      |D| defaults", "|RETURN| or |RUN/STOP|            back" };
  static const char* const C80_ON[2] = { C80[0], LIST[1] };                                      // (on Off or On)
  const char* const* t = !S.open ? canOpen(S.cur) ? CLOSED_KEYS : LOCKED : S.cur == ITEM_MIDI ? MIDI_KEYS : S.cur == ITEM_COL80 ? S.pick < 2 ? C80_ON : C80 : optIsList(S.cur) ? LIST : CHOICES;
  S.bottom[0] = t[0]; S.bottom[1] = t[1]; S.bottomColour = CYAN;
  // In the border: words of up to 6 letters
  static const char* const WORDS[7][8] = {
    { "SPACE", "expand", "CRSR", "move", "RETURN", "save", "R/STOP", "boot" },
    { "", "", "CRSR", "move", "RETURN", "save", "R/STOP", "boot" },
    { "CRSR", "move", "A-Z", "jump", "RETURN", "choose", "R/STOP", "back" },
    { "CRSR", "move", "", "", "RETURN", "choose", "R/STOP", "back" },
    { "UP/DN", "cart", "L/R", "port", "RETURN", "choose", "R/STOP", "back" },
    { "CRSR", "change", "D", "reset", "RETURN", "back", "R/STOP", "back" },
    { "CRSR", "change", "D", "reset", "RETURN", "choose", "R/STOP", "back" } };
  S.help = WORDS[t == CLOSED_KEYS ? 0 : t == LOCKED ? 1 : t == LIST ? 2 : t == CHOICES ? 3 : t == MIDI_KEYS ? 4 : t == C80 ? 5 : 6];
}

// ---- opening and closing ----
static void openItem() {
  S.open = true;
  if (S.cur == ITEM_MIDI) { S.port = midiMenuChosenPort(); S.pick = midiMenuChosen(); S.unknown = settings.sidUnknown == 1; S.only = settings.sidDrumsOnly == 1; S.learned = midiMenuLearned(); midiMenuLastTune(S.last, sizeof S.last); S.forget = S.forgetKept; }
  else if (S.cur == ITEM_COL80) {
    S.pick = settings.col80 ? 1 : 0;
    S.c80Default = !((settings.col80Ink | settings.col80Paper | settings.col80Frame) & 0x80);
    S.c80[0] = settings.col80Ink & 0x80 ? settings.col80Ink & 15 : WHITE;
    S.c80[1] = settings.col80Paper & 0x80 ? settings.col80Paper & 15 : BLACK;
    S.c80[2] = settings.col80Frame & 0x80 ? settings.col80Frame & 15 : settings.col80Border ? LIGHT_BLUE : S.c80[1];
  } else S.pick = optCurrent(S.cur);
  S.moving = 1; S.shown = 0;
  build();                                     // (how many rows it has)
  play(OPENED);
}
static void closeItem(bool take) {
  if (S.cur == ITEM_COL80) {                   // (its choices are always kept)
    if (S.c80Default) settings.col80Ink = settings.col80Paper = settings.col80Frame = settings.col80Border = 0;
    else {
      settings.col80Ink = (uint8_t)(0x80 | S.c80[0]);
      settings.col80Paper = (uint8_t)(0x80 | S.c80[1]);
      settings.col80Frame = (uint8_t)(0x80 | S.c80[2]);
    }
  } else if (take && S.cur == ITEM_MIDI) { settings.midi = (uint8_t)S.pick; settings.midiPort = S.port; settings.sidUnknown = S.unknown; settings.sidDrumsOnly = S.only; S.forgetKept = S.forget && S.pick == MIDI_SID_DRUMS; }
  else if (take) optSet(S.cur, S.pick);
  S.closeAfter = true;
  play(CLOSED);
}
static void moveSection() {                    // a frame of it
  if (S.closeAfter) {
    const int head = findRow(true);
    if (!seen(head)) return;                   // scroll() is on its way there
    S.closeAfter = false;
    S.moving = -1;
    const int room = (S.view.shown() + 1 - (S.childAt - S.view.top())) * 8;   // (rows below the screen just go)
    S.shown = S.children * 8 < room ? S.children * 8 : room;
    if (S.shown > GLIDE) S.shown = GLIDE;      // (a long one: the last of it)
    if (S.shown < 0) S.shown = 0;
  }
  if (!S.moving) return;
  const int was = S.shown;
  S.shown += S.moving * openSpeed();
  if (S.moving > 0 && was) {                   // at the page's end it scrolls as the section opens. A long way: open enough
    const int end = (S.childAt + S.children + 1) * 8 - S.view.height(), head = (findRow(true) - 1) * 8, to = end < head ? end : head;
    const int need = to - (S.rows * 8 + S.view.gap - S.view.height() - was);                  // for scroll() to get there
    if (to - S.view.pos > GLIDE && S.shown < need) S.shown = need & ~3;
  }
  if (S.moving < 0 && S.shown <= 0) { S.moving = 0; S.open = false; }
  else if (S.moving > 0 && (S.shown >= S.children * 8 || (S.childAt + S.shown / 8 > S.view.top() + S.view.shown() && S.view.pos == wantedPos()))) {
    S.moving = 0;                              // (past the end of the screen, for good: all of it)
  }
}

// ---- the keys ----
static char upperChar(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static void jumpTo(char c, int from) {
  const int n = optCount(S.cur);
  for (int k = 1; k <= n; k++) {
    const int i = (from + k + n) % n;
    if (optAllowed(S.cur, i) && upperChar(optChoice(S.cur, i)[0]) == c) { S.pick = i; return; }
  }
}
static void keyInList(int in) {
  const int n = optCount(S.cur), was = S.pick;
  const auto next = [&](int d) { do S.pick = (S.pick + d + n) % n; while (!optAllowed(S.cur, S.pick) && S.pick != was); };
  if (in == UP) next(-1);
  else if (in == DOWN) next(1);
  else if (in == LEFT || in == RIGHT) {        // a page, to the ends
    const int step = in == LEFT ? -1 : 1;
    for (int i = S.pick + step, left = 18; i >= 0 && i < n && left; i += step) if (optAllowed(S.cur, i)) { S.pick = i; left--; }
  } else if (in == F1) { if (S.cur == ITEM_CART && optCartDf00Change(S.pick)) play(CHANGED); }
  else if (in > F1 && optIsList(S.cur)) jumpTo((char)in, S.pick);
  else { if (in == SAVE || in == SPACE) closeItem(true); else if (in == BOOT) closeItem(false); return; }
  if (S.pick != was) play(MOVED);
}
static void keyInMidi(int in) {
  if (in == LEFT || in == RIGHT) { S.port = midiMenuNextPort(S.port, in == LEFT); play(CHANGED); }
  else if (in == UP || in == DOWN) { S.pick = (S.pick - 1 + (in == UP ? MIDI_COUNT - 2 : 1)) % (MIDI_COUNT - 1) + 1; play(MOVED); }
  else if (in == 'U' && S.pick == MIDI_SID_DRUMS) { S.unknown = !S.unknown; play(CHANGED); }
  else if (in == 'D' && S.pick == MIDI_SID_DRUMS) { S.only = !S.only; play(CHANGED); }
  else if (in == 'F' && S.pick == MIDI_SID_DRUMS && S.learned) { S.forget = !S.forget; play(CHANGED); }
  else if (in == SAVE || in == SPACE) closeItem(true);
  else if (in == BOOT) closeItem(false);
}
static void keyInCol80(int in) {
  if (in == UP || in == DOWN) { S.pick = (S.pick + (in == UP ? 5 : 1)) % 6; play(MOVED); }
  else if (in == SAVE || in == BOOT) {
    if (in == SAVE && S.pick < 2 && !optLocked(ITEM_COL80)) settings.col80 = (uint8_t)S.pick;   // RETURN on Off or On takes it, as in the others
    closeItem(true);
  }
  else if (in == 'D') { S.c80[0] = WHITE; S.c80[1] = S.c80[2] = BLACK; S.c80Default = true; settings.col80Colour = settings.col80Cells = 0; play(CHANGED); }
  else if (in == LEFT || in == RIGHT || in == SPACE) {
    if (S.pick < 2) { if (!optLocked(ITEM_COL80) && settings.col80 != S.pick) { settings.col80 = (uint8_t)S.pick; play(CHANGED); } }
    else if (S.pick == 5) { settings.col80Colour = settings.col80Cells = !settings.col80Colour; play(CHANGED); }   // the text's own colours
    else { uint8_t& c = S.c80[S.pick - 2]; c = (uint8_t)((c + (in == LEFT ? 15 : 1)) & 15); S.c80Default = false; play(CHANGED); }
  }
}
// A key: false when it ends the menu.
static bool key(int in, bool& save) {
  const bool hidden = S.idle && !seen(findRow(false));
  S.idle = false;
  if (hidden && in != SAVE && in != BOOT) return true;       // only back to where you were: nothing unseen changes
  if (S.open) {
    if (S.cur == ITEM_MIDI) keyInMidi(in); else if (S.cur == ITEM_COL80) keyInCol80(in); else keyInList(in);
    return true;
  }
  if (in == SAVE || in == BOOT) { save = in == SAVE; return false; }
  if (in == UP || in == DOWN) { S.cur = (S.cur + (in == DOWN ? 1 : ITEM_COUNT - 1)) % ITEM_COUNT; play(MOVED); }
  else if (in == LEFT || in == RIGHT) { if (!optLocked(S.cur)) { optStep(S.cur, in == LEFT); play(CHANGED); } }
  else if (in == SPACE) { if (canOpen(S.cur)) openItem(); }
  else if (in == F1) { if (S.cur == ITEM_CART && optCartDf00Change(optCurrent(ITEM_CART))) play(CHANGED); }
  else if (optIsList(S.cur)) { openItem(); jumpTo((char)in, -1); }
  return true;
}

// ---- start and end ----
static void image(int n, const uint8_t* d) { for (int i = 0; i < 64; i++) poke((uint16_t)(SPRITES + n * 64 + i), d ? d[i] : 0); }
static void loadGraphics() {
  for (int i = 0; i < BAR; i++) if (i < 64 || i >= LOWER) for (int y = 0; y < 8; y++) poke((uint16_t)(CHARS + i * 8 + y), glyph((uint8_t)i)[y]);   // the C64's own
  for (int i = 0; i < GFX_CHARS; i++) {
    const int c = i < 64 ? 64 + i : 128 + i;
    for (int y = 0; y < 8; y++) poke((uint16_t)(CHARS + c * 8 + y), GFX_CHAR[i * 8 + y]);
  }
  for (int i = 0; i < 4; i++) image(IMG_RUST + i, GFX_RUST[i]);
  uint8_t d[64];
  memset(d, 0, 64);                            // the 80 columns' screen: text over background over border, each one colour
  static const uint8_t INK[4][4] = { { 5, 0x1B, 0x6E, 0xC0 }, { 7, 0x36, 0xDD, 0xB0 }, { 9, 0x3D, 0x80, 0 }, { 11, 0x20, 0, 0 } };
  for (const auto& l : INK) for (int i = 0; i < 3; i++) d[l[0] * 3 + i] = l[1 + i];
  image(IMG_INK, d);
  memset(d, 0, 64);
  for (int y = 3; y < 18; y++) { d[y * 3] = 0x3F; d[y * 3 + 1] = 0xFF; d[y * 3 + 2] = 0xFC; }
  image(IMG_PAPER, d);
  memset(d, 0xFF, 63); d[63] = 0;
  image(IMG_FRAME, d);
  for (int side = 0; side < 2; side++) for (int g = 0; g < 3; g++) {
    memset(d, 0, 64);
    for (int y = 0; y < g * 2 + 2; y++) d[y * 3] = side ? 0x3A : 0xAC;     // as the rails' characters
    image(IMG_RAIL + side * 3 + g, d);
  }
  image(IMG_NONE, nullptr);
}

bool optionsPageRun() {
#ifndef OPTIONS_HOST
  asm volatile(".reloc ., R_ARM_NONE, pagePlace");   // (keeps them linked)
#endif
  memset((void*)&S, 0, sizeof S);
  S.view = OptionsView();
  S.cut = MAX_ROWS;
  memset(S.colNow, 0xFF, sizeof S.colNow);
  // The display is off (the boot): it goes on with all in place.
  io(0xD011, 0); io(0xD020, BLACK); waitWriteCompleted();
  io(0xDD02, 0x3F); waitWriteCompleted();
  io(0xDD00, 0x97); waitWriteCompleted();
  loadGraphics();
  // (measured first: TALL or not)
  reg(0x16, 0x18); reg(0x1C, 0xC6); reg(0x1D, 0x38); reg(0x17, 0x38);      // multicolour; sprites 1, 2, 6, 7 too; 3-5 doubled
  reg(0x20, BLACK); reg(0x21, BLACK); reg(0x22, DARK_GREY); reg(0x23, LIGHT_GREY);
  reg(0x25, BROWN); reg(0x26, DARK_GREY); reg(0x28, ORANGE); reg(0x29, ORANGE); reg(0x2D, LIGHT_GREY); reg(0x2E, LIGHT_GREY);
  measureRaster();
  for (int n = 0; n < 8; n++) poke((uint16_t)(SCREEN2 + 0x3F8 + n), pointer(S.view.tall ? IMG_HELP + n : IMG_NONE));
  build(); bottomLines(); compose();

  // The key that opened the menu is let go of first
  bool save = false, held = true;
  uint32_t now = time_us_32() / 1000u;
  S.keyAt = now;
  for (bool go = true; go; ) {
    int in = frame();
    now = time_us_32() / 1000u;
    if (held) { held = in != NONE || now - S.keyAt < 100u; if (held) in = NONE; }
    if (in != NONE) S.keyAt = now;
    if (S.moving || S.closeAfter) { if (in != NONE) S.pending = in; in = NONE; }
    else if (in == NONE && S.pending) { in = S.pending; S.pending = NONE; }
    if (in != NONE) go = key(in, save);
    else if (!S.idle && !S.moving && !S.closeAfter && now - S.keyAt >= 5000u && lastPos() > 0) {
      S.idle = true; S.dir = S.view.pos >= lastPos() ? -1 : 1; S.holdUntil = now;
    }
    moveSection();
    build();
    scroll(now);
    bottomLines();
    compose();
  }

  // The page folds away, row by row from the bottom
  S.bottom[0] = save ? "Saving..." : "Booting..."; S.bottom[1] = ""; S.bottomColour = WHITE;
  static const char* const LAST[2][8] = { { "Boot", "", "", "", "", "", "", "" }, { "Saving", "", "", "", "", "", "", "" } };
  S.help = LAST[save];
  play(GOING);
  const int from = S.view.top() + S.view.shown() + 1;
  for (S.cut = from < S.rows ? from : S.rows; S.cut > S.view.top(); ) { S.cut--; compose(); frame(); }
  while (S.sound) frame();
  LOG("Options page: %d late changes, %d frames missed\n", S.late, S.missed);

  // As the boot left it: spaces, display off, the VIC-II and the SID as after a reset
  if (S.view.tall) syncBelow(); else syncBorder();
  io(0xD011, 0); waitWriteCompleted();
  static const uint8_t RESET_REGS[][2] = { { 0x15, 0 }, { 0x10, 0 }, { 0x17, 0 }, { 0x1B, 0 }, { 0x1C, 0 }, { 0x1D, 0 }, { 0x16, 8 }, { 0x18, 0x14 } };
  for (const auto& r : RESET_REGS) io((uint16_t)(0xD000 + r[0]), r[1]);
  for (int i = 0; i < 25; i++) io((uint16_t)(0xD400 + i), 0);
  for (int i = 0; i < 1000; i++) io((uint16_t)(COLOUR + i), LIGHT_BLUE);
  for (uint16_t a = SCREEN1; a < SCREEN1 + 0x400; a++) poke(a, 0x20);
  for (uint16_t a = SCREEN2; a < SCREEN2 + 0x400; a++) poke(a, 0x20);
  for (uint16_t a = CHARS; a < SPRITES + IMG_COUNT * 64; a++) poke(a, 0x20);
  waitWriteCompleted();
  const bool forget = save && S.forgetKept;    // (RUN/STOP writes nothing to the flash)
  memset(ram + 0x8000, 0x20, 0x3000);          // (the C64's RAM has kept its own there)
  if (forget) midiMenuForget();
  return save;
}
