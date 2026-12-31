// SPDX-License-Identifier: GPL-3.0-or-later
// The boot options menu: hold C= at power on, or SHIFT+SHIFT+INST/DEL. This file has the options, what each boot mode
// allows, the ROM library's lists and the keys; optionsPage.cpp is the page on the C64's screen. See settings.h.
// Its constants are in .data and its variables in .bss, the frozen SRAM layout (tools/layoutcheck.py): new ones go to
// optionsPage.cpp, which is in flash.

#include <string.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "util/logging.h"
#include "resources.h"
#include "settings.h"
#include "vicFeed.h"
#include "midi/midi.h"
#include "midi/midiUsb.h"
#include "optionsMenu.h"
#include "cart.h"
#include "cart/df00.h"
// No vectorising: it aligns arrays it vectorises (sel) to 8, and the linker then moves them in .bss (the SRAM layout).
#pragma GCC optimize("no-tree-vectorize")

extern void scanKeyMatrix(uint8_t matrix[8]);  // main_active.cpp

// The texts the menu had when the SRAM layout was frozen, for their size and place only: this file's constants are in
// .data, and what is after them there and in .bss mustn't move (tools/layoutcheck.py). To add a constant to this file,
// take one of these out and see that the check still passes; optionsPage.cpp's are in flash and need no such care.
asm(".pushsection .rodata.menuPlace, \"a\", %progbits\n.balign 4\nmenuPlace: .space 12\n.popsection\n"
    ".pushsection .rodata.menuTexts.str1.4, \"aMS\", %progbits, 1\nmenuTexts:\n"
    ".balign 4\n.asciz \" %.32s\"\n"
    ".balign 4\n.asciz \"<%.24s>\"\n"
    ".balign 4\n.asciz \" %.24s \"\n"
    ".balign 4\n.asciz \"PASSIVE: 1MHZ 40 COLS 8K/16K CARTS\"\n"
    ".balign 4\n.asciz \"NO ROM LIBRARY (TOOLS/ROMSCAN.PY)\"\n"
    ".balign 4\n.asciz \"CHIMERA-64 OPTIONS\"\n"
    ".balign 4\n.asciz \"SPACE OR A-Z 0-9 ROM LIST\"\n"
    ".balign 4\n.asciz \"RETURN           SAVE AND BOOT\"\n"
    ".balign 4\n.asciz \"RUN/STOP         BOOT WITHOUT SAVING\"\n"
    ".balign 4\n.asciz \"CRSR UP/DOWN     CHOOSE AN OPTION\"\n"
    ".balign 4\n.asciz \"CRSR LEFT/RIGHT  CHANGE IT\"\n"
    ".balign 4\n.asciz \"V\"\n"
    ".balign 4\n.asciz \"CHOOSE %s (%d)\"\n"
    ".balign 4\n.asciz \"CRSR MOVE/PAGE  A-Z 0-9 JUMP\"\n"
    ".balign 4\n.asciz \"RETURN CHOOSE   RUN/STOP BACK\"\n"
    ".balign 4\n.asciz \"SAVING...\"\n"
    ".balign 4\n.asciz \"BOOTING...\"\n"
    ".popsection\n");

// ---- items ----
struct Choice { const char* label; uint16_t value; };

static const Choice BOOT_MODES[] = {
  { "Off (vanilla C64)", BOOT_VANILLA },
  { "Passive (real 6510+REU)", BOOT_PASSIVE },
  { "Virtual 6510", BOOT_VIRTUAL_6510 },
  { "Virtual 65816 (SCPU)", BOOT_VIRTUAL_65816 },
};
static const Choice SPEEDS[] = {
  { "1 MHz", SPEED_1MHZ },
  { "2 MHz", SPEED_2MHZ },
  { "4 MHz", SPEED_4MHZ },
  { "8 MHz", SPEED_8MHZ },
  { "20 MHz (SuperCPU)", SPEED_20MHZ },
  { "24 MHz", SPEED_24MHZ },
  { "32 MHz", SPEED_32MHZ },
  { "40 MHz", SPEED_40MHZ },
  { "48 MHz", SPEED_48MHZ },
  { "64 MHz", SPEED_64MHZ },
  { "Max", SPEED_MAX },
};
static const Choice TURBO_CONTROLS[] = {
  { "Off (always the speed)", TURBO_CTL_OFF },
  { "C128 ($D030 bit 0)", TURBO_CTL_C128 },
  { "U64 ($D031 speed)", TURBO_CTL_U64REG },
  { "U64 ($D031 + $D030 bit 0)", TURBO_CTL_U64BIT },
};
static const Choice REU_SIZES[] = {
  { "Off", 0 }, { "256KB (1764)", 256 }, { "512KB (1750)", 512 }, { "8MB", 8192 },
};

#define MAX_LIB 128   // per list (KERNALs, BASICs, carts)
struct RomList {
  int count;              // entries: [0] = the C64's own / none, [1..] library slots
  uint8_t slot[MAX_LIB + 1];
  uint32_t crc[MAX_LIB + 1];
  char name[MAX_LIB + 1][32];
};
static RomList kernals, basics, carts;

// A after B (by byte; the names are upper case). Not strcmp(): newlib's would be linked into the SRAM code.
static bool nameAfter(const char* a, const char* b) {
  for (; *a && *a == *b; a++, b++) {}
  return (uint8_t)*a > (uint8_t)*b;
}

static void buildRomList(RomList& l, bool (*wanted)(uint8_t), const char* none) {
  uint8_t slots[MAX_LIB];
  const int n = romLibraryList(wanted, slots, MAX_LIB);
  l.count = 1;
  l.slot[0] = ROMCFG_NO_SLOT;
  l.crc[0] = 0;
  strncpy(l.name[0], none, 31);
  for (int i = 0; i < n; i++) {
    l.slot[l.count] = slots[i];
    romLibraryInfo(slots[i], l.name[l.count], nullptr, &l.crc[l.count]);
    l.count++;
  }
  // By name (insertion sort, after [0]); the slots stay as they are, so saved choices (slot + CRC) still match.
  for (int i = 2; i < l.count; i++) {
    const uint8_t s = l.slot[i];
    const uint32_t c = l.crc[i];
    char nm[32];
    memcpy(nm, l.name[i], 32);
    int j = i - 1;
    for (; j >= 1 && nameAfter(l.name[j], nm); j--) {
      l.slot[j + 1] = l.slot[j];
      l.crc[j + 1] = l.crc[j];
      memcpy(l.name[j + 1], l.name[j], 32);
    }
    l.slot[j + 1] = s;
    l.crc[j + 1] = c;
    memcpy(l.name[j + 1], nm, 32);
  }
}

static int romIndex(const RomList& l, const RomRef& r) {
  for (int i = 1; i < l.count; i++) {
    if (l.slot[i] == r.slot && l.crc[i] == r.crc32) return i;
  }
  return 0;
}

static int choiceIndex(const Choice* c, int n, uint16_t value) {
  for (int i = 0; i < n; i++) if (c[i].value == value) return i;
  return 0;
}

// ITEM_COL80's label and values are vicFeed.cpp's (in flash): this file's constants are in .data, which must keep
// its size (the SRAM layout).
static const char* ITEM_LABELS[ITEM_COL80] = { "BOOT MODE", "SPEED", "TURBO CTRL", "REU", "KERNAL", "BASIC", "CARTRIDGE" };
static const char jingleLabel[] __in_flash("sidLabel") = "SID JINGLE";
static const char checkLabel[] __in_flash("checkLabel") = "DRUM CHECK";
static const char levels[OPT_LEVELS][5] __in_flash("levels") = { "Off", "25%", "50%", "75%", "100%" };
static const char* itemLabel(int item) {
  if (item == ITEM_JINGLE) return jingleLabel;
  if (item == ITEM_CHECK) return checkLabel;
  if (item == ITEM_MIDI) return midiMenuLabel();
  return item == ITEM_COL80 ? w80MenuLabel() : ITEM_LABELS[item];
}
static int sel[ITEM_COL80];   // (ITEM_COL80's choice: settings.col80 itself; this array keeps its size, .bss)

// ---- each mode's options ----
// Passive (the C64's own 6510) runs at 1MHz with no 80 columns, and maps 8K/16K carts only (no EasyFlash or
// other bank switched carts). Choosing it fixes those; choosing a virtual CPU again brings back what that CPU
// had (settings.speed6510 etc., saved with the rest). (No new statics here: this file's .data/.bss keep their size.)
static bool isPassive() { return BOOT_MODES[sel[ITEM_BOOT]].value == BOOT_PASSIVE; }
static bool isVirtual(uint16_t m) { return m == BOOT_VIRTUAL_6510 || m == BOOT_VIRTUAL_65816; }
static bool locked(int item) {   // fixed in passive mode: shown without < >, left/right do nothing
  return isPassive() && (item == ITEM_SPEED || item == ITEM_TURBO || item == ITEM_COL80 || item == ITEM_MIDI);
}
// Each cart's CART_ flags, found once: romLibraryInfo() takes ~6ms (it checks the ROM), and the page asks for all of them
// every frame: it missed 8 frames of 9. In ram[], behind the page's own (which sets it all back at its end).
static uint8_t* const cartOK = ram + OPT_CART_OK;
static_assert(MAX_LIB + 1 <= OPT_CART_OK_SIZE, "a byte a cart");
enum { CART_PASSIVE = 1, CART_EASYFLASH = 2, CART_FC3 = 4, CART_LIB_REU = 8, CART_CANT = 16 };   // CANT: a kind cart.cpp doesn't have
static void findPassiveCarts() {
  cartOK[0] = CART_PASSIVE;   // none
  for (int i = 1; i < carts.count; i++) {
    uint8_t t = 0;
    romLibraryInfo(carts.slot[i], nullptr, &t, nullptr);
    cartOK[i] = t == ROM_TYPE_CART8K || t == ROM_TYPE_CART16K ? CART_PASSIVE : 0;
    if (t != ROM_TYPE_CRT) continue;
    const uint16_t hw = romCrtType(carts.slot[i]);
    if (hw == CRT_HW_EASYFLASH) cartOK[i] = CART_EASYFLASH | (romDf00Reu(carts.slot[i]) ? CART_LIB_REU : 0);
    if (hw == CRT_HW_FINAL_III) cartOK[i] = CART_FC3;
    const char* why;
    if (!cartSupported(romLibraryHeader(carts.slot[i]), &why)) cartOK[i] = CART_CANT;
  }
}
static bool passiveCartOK(int i) { return cartOK[i] & CART_PASSIVE; }
static int cartIndex(const RomRef& r) { const int i = romIndex(carts, r); return cartOK[i] & CART_CANT ? 0 : i; }   // (saved before it was refused: none)

// ---- $DF00: an EasyFlash cartridge's RAM or the REU (cart/df00.h) ----
extern uint8_t cartSram[];
static Df00Work* df00Work() { return (Df00Work*)(cartSram + EF_RAM_OFFSET); }
static const uint8_t* savedPage() { return (const uint8_t*)(XIP_BASE + SETTINGS_FLASH_OFFSET); }
static void savedBits(uint8_t* bits) {
  uint32_t magic;
  memcpy(&magic, savedPage(), 4);
  if (magic == SETTINGS_MAGIC) memcpy(bits, savedPage() + DF00_PAGE_OFFSET, DF00_BYTES);
  else memset(bits, 0xFF, DF00_BYTES);
}
bool df00IsReu(uint8_t slot) {
  if (df00WorkOK(df00Work())) return df00BitIsReu(df00Work()->bits, slot, romDf00Reu(slot));
  uint8_t bits[DF00_BYTES];
  savedBits(bits);
  return df00BitIsReu(bits, slot, romDf00Reu(slot));
}
void settingsPage(uint8_t* page) {
  memset(page, 0xFF, 256);
  uint8_t* const bits = page + DF00_PAGE_OFFSET;
  if (df00WorkOK(df00Work())) memcpy(bits, df00Work()->bits, DF00_BYTES); else savedBits(bits);
  df00TakeRef(&settings.cart, bits, romDf00Reu(settings.cart.slot));
  settings.magic = SETTINGS_MAGIC;
  settings.version = SETTINGS_VERSION;
  settings.crc32 = romCrc32((const uint8_t*)&settings, offsetof(ChimeraSettings, crc32));
  memcpy(page, &settings, sizeof settings);
}
Df00 optCartDf00(int i) {   // (every frame: no CRCs; optionsMenuRun() has made the work copy)
  if (cartOK[i] & CART_FC3) return DF00_ITSELF;
  if (!(cartOK[i] & CART_EASYFLASH)) return DF00_NONE;
  return df00BitIsReu(df00Work()->bits, carts.slot[i], cartOK[i] & CART_LIB_REU) ? DF00_REU : DF00_RAM;
}
bool optCartDf00Own(int i) {
  const Df00 d = optCartDf00(i);
  return (d == DF00_RAM || d == DF00_REU) && (d == DF00_REU) != (bool)(cartOK[i] & CART_LIB_REU);
}
bool optCartDf00Change(int i) {
  if (!(cartOK[i] & CART_EASYFLASH)) return false;
  df00SetBit(df00Work()->bits, carts.slot[i], optCartDf00(i) == DF00_RAM, cartOK[i] & CART_LIB_REU);
  df00WorkSeal(df00Work());
  return true;
}
bool optCartCant(int i) { return !isPassive() && cartOK[i] & CART_CANT; }
bool optCartBanked() { return !passiveCartOK(sel[ITEM_CART]); }
Df00 optDf00() { return isVirtual(BOOT_MODES[sel[ITEM_BOOT]].value) ? optCartDf00(sel[ITEM_CART]) : DF00_NONE; }
static bool reuOff() { const Df00 d = optDf00(); return d == DF00_RAM || d == DF00_ITSELF; }   // (the size set is kept)
static const int NSPEEDS = sizeof(SPEEDS) / sizeof(Choice), NTURBOS = sizeof(TURBO_CONTROLS) / sizeof(Choice);

// Leaving `mode`: keep its options.
static void rememberMode(uint16_t mode) {
  if (!isVirtual(mode)) return;
  const bool is816 = mode == BOOT_VIRTUAL_65816;
  (is816 ? settings.speed65816 : settings.speed6510) = (uint8_t)(SPEEDS[sel[ITEM_SPEED]].value + 1);
  (is816 ? settings.turbo65816 : settings.turbo6510) = (uint8_t)(TURBO_CONTROLS[sel[ITEM_TURBO]].value + 1);
  settings.virtualCol80 = (uint8_t)(settings.col80 + 1);
  settings.virtualCart = { carts.slot[sel[ITEM_CART]], {0, 0, 0}, carts.crc[sel[ITEM_CART]] };
  settings.virtualCartSet = 1;
}

// Entering `mode`: passive's fixed options, or the virtual CPU's own.
static void enterMode(uint16_t mode) {
  if (mode == BOOT_PASSIVE) {
    sel[ITEM_SPEED] = choiceIndex(SPEEDS, NSPEEDS, SPEED_1MHZ);
    sel[ITEM_TURBO] = choiceIndex(TURBO_CONTROLS, NTURBOS, TURBO_CTL_OFF);
    settings.col80 = 0;
    if (!passiveCartOK(sel[ITEM_CART])) sel[ITEM_CART] = 0;
  } else if (isVirtual(mode)) {
    const bool is816 = mode == BOOT_VIRTUAL_65816;
    const uint8_t sp = is816 ? settings.speed65816 : settings.speed6510;
    const uint8_t tc = is816 ? settings.turbo65816 : settings.turbo6510;
    if (sp) sel[ITEM_SPEED] = choiceIndex(SPEEDS, NSPEEDS, speedFor(mode, sp - 1));
    else if (is816) sel[ITEM_SPEED] = choiceIndex(SPEEDS, NSPEEDS, SPEED_20MHZ);
    if (tc) sel[ITEM_TURBO] = choiceIndex(TURBO_CONTROLS, NTURBOS, tc - 1);
    if (settings.virtualCol80) settings.col80 = settings.virtualCol80 - 1;
    if (settings.virtualCartSet) sel[ITEM_CART] = cartIndex(settings.virtualCart);
  }
}

static int itemCount(int item) {
  if (item == ITEM_JINGLE || item == ITEM_CHECK) return OPT_LEVELS;
  if (locked(item)) return 1;
  if (item == ITEM_MIDI) return MIDI_COUNT;
  switch (item) {
    case ITEM_BOOT:   return sizeof(BOOT_MODES) / sizeof(Choice);
    case ITEM_SPEED:  return sizeof(SPEEDS) / sizeof(Choice);
    case ITEM_TURBO:  return sizeof(TURBO_CONTROLS) / sizeof(Choice);
    case ITEM_REU:    return sizeof(REU_SIZES) / sizeof(Choice);
    case ITEM_KERNAL: return kernals.count;
    case ITEM_BASIC:  return basics.count;
    case ITEM_COL80:  return 2;
    default:          return carts.count;
  }
}

static const char* itemValue(int item) {
  if (item == ITEM_JINGLE || item == ITEM_CHECK) return levels[optCurrent(item)];
  if (item == ITEM_MIDI) return midiMenuValue(!isPassive());
  switch (item) {
    case ITEM_BOOT:   return BOOT_MODES[sel[item]].label;
    case ITEM_SPEED:  return SPEEDS[sel[item]].label;
    case ITEM_TURBO:  return TURBO_CONTROLS[sel[item]].label;
    case ITEM_REU:    return REU_SIZES[reuOff() ? 0 : sel[item]].label;
    case ITEM_KERNAL: return kernals.name[sel[item]];
    case ITEM_BASIC:  return basics.name[sel[item]];
    case ITEM_COL80:  return w80MenuValue(settings.col80);
    default:          return carts.name[sel[item]];
  }
}

// ---- keys ----
// Letters and digits in the C64 keyboard matrix (PA bit driven LOW = row, PB bit read = column).
static const char KEY_CHARS[8][8] = {
  { 0,   0,   0,   0,   F1,  0,   0,   0   },  // PA0: DEL RETURN CRSR-LR F7 F1 F3 F5 CRSR-UD
  { '3', 'W', 'A', '4', 'Z', 'S', 'E', 0   },  // PA1: ... LSHIFT
  { '5', 'R', 'D', '6', 'C', 'F', 'T', 'X' },  // PA2
  { '7', 'Y', 'G', '8', 'B', 'H', 'U', 'V' },  // PA3
  { '9', 'I', 'J', '0', 'M', 'K', 'O', 'N' },  // PA4
  { 0,   'P', 'L', 0,   0,   0,   0,   0   },  // PA5: + P L - . : @ ,
  { 0,   0,   0,   0,   0,   0,   0,   0   },  // PA6: POUND * ; HOME RSHIFT = UP-ARROW /
  { '1', 0,   0,   '2', 0,   0,   'Q', 0   },  // PA7: 1 LEFT-ARROW CTRL 2 SPACE C= Q RUN/STOP
};

static int readInput() {
  uint8_t m[8];
  scanKeyMatrix(m);
  const bool shift = (m[1] & (1 << 7)) || (m[6] & (1 << 4));     // LSHIFT / RSHIFT
  if (m[0] & (1 << 1)) return SAVE;                              // RETURN
  if (m[7] & (1 << 7)) return BOOT;                              // RUN/STOP
  if (m[0] & (1 << 7)) return shift ? UP : DOWN;                 // CRSR up/down
  if (m[0] & (1 << 2)) return shift ? LEFT : RIGHT;              // CRSR left/right
  if (m[7] & (1 << 4)) return SPACE;
  for (int r = 0; r < 8; r++) {
    for (int c = 0; c < 8; c++) {
      if ((m[r] & (1 << c)) && KEY_CHARS[r][c]) return KEY_CHARS[r][c];
    }
  }
  return NONE;
}

// The next input to act on: a new key, or a held one repeating (the cursor keys and letters; not RETURN,
// RUN/STOP or SPACE). Called once a frame.
static int nextInput() {
  static int last = NONE;
  static uint32_t heldSince = 0, lastRepeat = 0;
  const int in = readInput();
  const uint32_t now = to_ms_since_boot(get_absolute_time());
  int act = NONE;
  if (in != last) {
    act = in;
    heldSince = lastRepeat = now;
  } else if (in != NONE && in != SAVE && in != BOOT && in != SPACE && in != F1 && now - heldSince > 400 &&
             now - lastRepeat > 120) {
    act = in;
    lastRepeat = now;
  }
  last = in;
  return act;
}

// ---- for the page (optionsMenu.h) ----
int optInput() { return nextInput(); }
const char* optLabel(int item) { return itemLabel(item); }
const char* optValue(int item) { return itemValue(item); }
bool optLocked(int item) { return locked(item) || (item == ITEM_REU && reuOff()); }
bool optPassive() { return isPassive(); }
bool optIsList(int item) { return item == ITEM_KERNAL || item == ITEM_BASIC || item == ITEM_CART; }
bool optNoLibrary() { return kernals.count == 1 && basics.count == 1 && carts.count == 1; }
int optCount(int item) { return itemCount(item); }
const char* optChoice(int item, int i) {
  switch (item) {
    case ITEM_BOOT:   return BOOT_MODES[i].label;
    case ITEM_SPEED:  return SPEEDS[i].label;
    case ITEM_TURBO:  return TURBO_CONTROLS[i].label;
    case ITEM_REU:    return REU_SIZES[i].label;
    case ITEM_KERNAL: return kernals.name[i];
    case ITEM_BASIC:  return basics.name[i];
    case ITEM_CART:   return carts.name[i];
    case ITEM_COL80:  return w80MenuValue(i);
    default:          return levels[i];
  }
}
bool optAllowed(int item, int i) {
  if (item == ITEM_CART) return isPassive() ? passiveCartOK(i) : !(cartOK[i] & CART_CANT);          // (none is always OK)
  if (item == ITEM_SPEED) return speedFor(BOOT_MODES[sel[ITEM_BOOT]].value, SPEEDS[i].value) == SPEEDS[i].value;   // (65816: no 64MHz)
  return true;
}
int optCurrent(int item) { return item == ITEM_COL80 ? settings.col80 : item == ITEM_JINGLE ? optLevel(settings.muteBootSid, settings.jingleVolume) : item == ITEM_CHECK ? optLevel(settings.drumCheckOff, settings.drumCheckVolume) : sel[item]; }
void optSet(int item, int i) {
  if (item == ITEM_JINGLE) { optLevelSet(settings.muteBootSid, settings.jingleVolume, i); return; }
  if (item == ITEM_CHECK) { optLevelSet(settings.drumCheckOff, settings.drumCheckVolume, i); return; }
  if (item == ITEM_COL80) { settings.col80 = (uint8_t)i; return; }
  if (item != ITEM_BOOT) { sel[item] = i; return; }
  rememberMode(BOOT_MODES[sel[ITEM_BOOT]].value);
  sel[ITEM_BOOT] = i;
  enterMode(BOOT_MODES[i].value);
}
void optStep(int item, bool back) {
  if (item == ITEM_MIDI) { midiMenuChange(back); return; }
  const int n = itemCount(item);
  int i = optCurrent(item);
  do i = (i + (back ? n - 1 : 1)) % n; while (!optAllowed(item, i));
  optSet(item, i);
}

bool optionsMenuRun() {
  asm volatile(".reloc ., R_ARM_NONE, menuPlace\n.reloc ., R_ARM_NONE, menuTexts");   // (keeps them linked)
  LOG("Options menu...\n");
  // Nothing answers USB in here. The computer kept trying, which filled TinyUSB's queue: with a debugger attached its
  // assertion then stopped both cores (a black screen). midiAfterMenu() puts us on the bus again.
  midiUsbLeave();
  buildRomList(kernals, romIsKernal, "C64 (built in)");
  buildRomList(basics, romIsBasic, "C64 (built in)");
  buildRomList(carts, romIsCart, "None");
  savedBits(df00Work()->bits);
  df00TakeRef(&settings.cart, df00Work()->bits, romDf00Reu(settings.cart.slot));
  df00WorkSeal(df00Work());
  findPassiveCarts();

  sel[ITEM_BOOT]   = choiceIndex(BOOT_MODES, itemCount(ITEM_BOOT), settings.bootMode);
  sel[ITEM_SPEED]  = choiceIndex(SPEEDS, itemCount(ITEM_SPEED), speedFor(settings.bootMode, settings.speed));
  sel[ITEM_TURBO]  = choiceIndex(TURBO_CONTROLS, itemCount(ITEM_TURBO), settings.turboControl);
  sel[ITEM_REU]    = choiceIndex(REU_SIZES, itemCount(ITEM_REU), settings.reuSizeKB);
  sel[ITEM_KERNAL] = romIndex(kernals, settings.kernal);
  sel[ITEM_BASIC]  = romIndex(basics, settings.basic);
  sel[ITEM_CART]   = cartIndex(settings.cart);
  rememberMode(settings.bootMode);   // the current mode's options are its own
  if (settings.bootMode == BOOT_PASSIVE) enterMode(BOOT_PASSIVE);   // (and passive's fixed ones shown as they are)

  const bool save = optionsPageRun();

  rememberMode(BOOT_MODES[sel[ITEM_BOOT]].value);   // (saved with the rest)
  settings.bootMode  = (uint8_t)BOOT_MODES[sel[ITEM_BOOT]].value;
  settings.speed     = (uint8_t)SPEEDS[sel[ITEM_SPEED]].value;
  settings.turboControl = (uint8_t)TURBO_CONTROLS[sel[ITEM_TURBO]].value;
  settings.reuSizeKB = REU_SIZES[sel[ITEM_REU]].value;
  settings.kernal = { kernals.slot[sel[ITEM_KERNAL]], {0, 0, 0}, kernals.crc[sel[ITEM_KERNAL]] };
  settings.basic  = { basics.slot[sel[ITEM_BASIC]],   {0, 0, 0}, basics.crc[sel[ITEM_BASIC]] };
  settings.cart   = { carts.slot[sel[ITEM_CART]],     {0, 0, 0}, carts.crc[sel[ITEM_CART]] };

  LOG("Options: boot %u speed %u REU %uKB KERNAL \"%s\" BASIC \"%s\" cart \"%s\"%s\n",
      settings.bootMode, settings.speed, settings.reuSizeKB, itemValue(ITEM_KERNAL), itemValue(ITEM_BASIC),
      itemValue(ITEM_CART), save ? " (save)" : "");

  return save;
}
