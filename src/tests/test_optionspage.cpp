// SPDX-License-Identifier: GPL-3.0-or-later
// The options menu's page (optionsPage.cpp) as it is in the firmware, against a simulated VIC-II, cycle by cycle: what
// each frame puts on the screen must be what the page made up for it, in the frame meant, with the border black, while
// keys open, close, scroll and change things, PAL and NTSC. And nothing may flash: how much of the picture changes back
// and forth is measured. Give it a directory to have some frames as pictures (.ppm). (run_host_tests.sh)
#define OPTIONS_HOST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <string>
#include <math.h>
#include <vector>

// ---- the C64: a VIC-II, its memory, the time ----
uint8_t ram[65536], charROM[4096];
static uint8_t mem[65536], vic[0x40], colram[1024], sid[32]; static int loudest;   // (the last volume but 0)
static int cyclesPerLine = 63, linesPerFrame = 312, line_, cy = 1, vcbase, rc = 7, vmli;
static bool disp, dma;
static uint64_t cycles;
static double clockUs = 1.01498, extra;
static uint8_t rowCh[40], rowCol[40], screen_[312][320], sprScreen[312][320];   // every raster line's
static uint8_t (*const pic)[320] = screen_ + 55, (*const sprPix)[320] = sprScreen + 55;
static bool border = true; static int modeInPicture;
static int sprLine[8]; static bool sprOn[8]; static uint8_t sprData[8][3];
static int frames, borderNotBlack;
static void frameDone();
static bool tallView();
static bool badline() { return line_ >= 48 && line_ <= 247 && (line_ & 7) == (vic[0x11] & 7) && vic[0x11] & 0x10; }
static uint16_t matrix() { return (uint16_t)((vic[0x18] >> 4) * 1024); }
static bool held() { return (dma && cy >= 12 && cy < 55) || (vic[0x15] && (cy >= (vic[0x15] & 1 ? 55 : 58) || cy < 11)); }
static void drawLine(int y) {                         // a raster line
  uint8_t (*const pic)[320] = screen_, (*const sprPix)[320] = sprScreen;
  if (border) { memset(pic[y], vic[0x20] & 15, 320); memset(sprPix[y], 0, 320); return; }
  const uint8_t* const chars = mem + (vic[0x18] >> 1 & 7) * 2048;
  for (int x = 0; x < 320; x++) {
    int c = vic[0x21], front = 0;
    if (disp) {
      const uint8_t b = chars[rowCh[x / 8] * 8 + rc], k = rowCol[x / 8];
      if (vic[0x16] & 0x10 && k & 8) { const int v = b >> (6 - (x & 6)) & 3; c = v == 0 ? vic[0x21] : v == 1 ? vic[0x22] : v == 2 ? vic[0x23] : k & 7; front = v > 1; }
      else if (b >> (7 - (x & 7)) & 1) { c = k; front = 1; }
    }
    (void)front;
    if ((vic[0x11] & 0x60) == 0x60) c = 0;
    if (!disp && c != (vic[0x21] & 15)) c = 0;
    pic[y][x] = (uint8_t)(c & 15); sprPix[y][x] = 0;
    for (int n = 0; n < 8; n++) {
      if (!sprOn[n]) continue;
      int sx = x + 24 - (vic[n * 2] | (vic[0x10] >> n & 1) << 8);
      if (vic[0x1D] >> n & 1) { if (sx < 0) continue; sx /= 2; }
      if (sx < 0 || sx > 23) continue;
      const uint32_t d = (uint32_t)sprData[n][0] << 16 | sprData[n][1] << 8 | sprData[n][2];
      int v;
      if (vic[0x1C] >> n & 1) { v = d >> (22 - (sx & ~1)) & 3; if (!v) continue; v = v == 1 ? vic[0x25] : v == 2 ? vic[0x27 + n] : vic[0x26]; }
      else { if (!(d >> (23 - sx) & 1)) continue; v = vic[0x27 + n]; }
      pic[y][x] = (uint8_t)(v & 15); sprPix[y][x] = 1;
      break;
    }
  }
}
static void tick() {
  const bool b = badline();
  if (b && cy >= 12 && cy <= 14 && !dma) { dma = disp = true; }
  if (cy == 14 && dma) { rc = 0; vmli = vcbase; }
  if (cy == 15 && dma) for (int i = 0; i < 40; i++) { rowCh[i] = mem[matrix() + ((vmli + i) & 1023)]; rowCol[i] = colram[(vmli + i) & 1023] & 15; }
  if (cy == 54) drawLine(line_);
  if (cy == 17 || cy == 63) { if (line_ == (vic[0x11] & 8 ? 251 : 247)) border = true; else if (line_ == (vic[0x11] & 8 ? 51 : 55) && vic[0x11] & 0x10) border = false; }
  if (cy == 54 && vic[0x20]) borderNotBlack++;
  if (cy == 55) for (int n = 0; n < 8; n++) if (vic[0x15] >> n & 1 && vic[n * 2 + 1] == (line_ & 255) && sprLine[n] < 0) sprLine[n] = 0;
  if (cy == 58) {
    for (int n = 0; n < 8; n++) {
      const int lines = vic[0x17] >> n & 1 ? 42 : 21;
      sprOn[n] = sprLine[n] >= 0 && sprLine[n] < lines;
      if (sprOn[n]) { memcpy(sprData[n], mem + mem[matrix() + 0x3F8 + n] * 64 + sprLine[n] / (lines / 21) * 3, 3); sprLine[n]++; } else sprLine[n] = -1;
    }
    if (rc == 7) { if (disp) vcbase += 40; if (!b) disp = false; }
    if (disp) rc = (rc + 1) & 7;
  }
  cycles++;
  if (++cy > cyclesPerLine) {
    cy = 1; dma = false;
    if (++line_ == (tallView() ? 272 : 247)) frameDone();
    if (line_ == linesPerFrame) { line_ = 0; vcbase = 0; frames++; }
  }
}
static void spend(double us) { extra += us / clockUs; while (extra >= 1) { tick(); extra--; } }
static int maxWriteLine;                              // how far into the frame's top the writes went
static void busCycle() { while (held()) tick(); tick(); }
static void writeByte(uint16_t a, uint8_t b) { busCycle(); mem[a] = b; if (vic[0x11] & 0x10 && line_ < 200 && line_ > maxWriteLine) maxWriteLine = line_; }
static bool drawnOnce;
static void writeIOByte(uint16_t a, uint8_t b) {
  busCycle();
  if (a == 0xD011 && (b ^ vic[0x11]) & 0x60 && line_ >= 47 && line_ < 251 && cy > 15 && cy < 56) modeInPicture++;
  if (a < 0xD400) vic[a & 0x3F] = b; else if (a < 0xD800) { sid[a & 31] = b; if ((a & 31) == 24 && b) loudest = b; }
  else if (a < 0xDC00) { colram[a - 0xD800] = b; if (vic[0x11] & 0x10 && line_ < 200 && line_ > maxWriteLine) maxWriteLine = line_; }
}
static uint8_t readIOByte(uint16_t a) {
  busCycle();
  const uint8_t v = a == 0xD012 ? (uint8_t)line_ : a == 0xD011 ? (uint8_t)((vic[0x11] & 0x7F) | (line_ >> 8 << 7)) : 0;
  busCycle();
  return v;
}
static void waitWriteCompleted() { tick(); }
static uint32_t time_us_32() { spend(0.15); return (uint32_t)(cycles * clockUs); }
static void sleep_us(uint32_t us) { spend(us); }
static uint32_t save_and_disable_interrupts() { return 0; }
static void restore_interrupts(uint32_t) {}
#define LOG(...) do {} while (0)

// ---- the options, as optionsMenu.cpp has them, simpler ----
#include "../midi/midi_types.h"
#include "../settings.h"
#include "../optionsMenu.h"
ChimeraSettings settings;
static MidiInterfaceInfo MI[MIDI_COUNT];
static const MidiInterfaceInfo& midiInterface(uint8_t i) { return MI[i]; }
static int sel_[ITEM_COUNT] = { 3, 4, 1, 2, 3, 0, 0, 0, 0, 0, 0 };
static int roms = 7;
static const int COUNT[ITEM_COUNT] = { 4, 11, 4, 4, 0, 0, 0, 2, OPT_LEVELS, OPT_LEVELS, 0 };
static const char* const LABEL[ITEM_COUNT] = { "BOOT MODE", "SPEED", "TURBO CTRL", "REU", "KERNAL", "BASIC", "CARTRIDGE", "80 COLUMNS", "SID JINGLE", "DRUM CHECK", "MIDI" };
static const char* const TEXT[ITEM_COUNT][11] = {
  { "Off (vanilla C64)", "Passive (real 6510+REU)", "Virtual 6510", "Virtual 65816 (SCPU)" },
  { "1 MHz", "2 MHz", "4 MHz", "8 MHz", "20 MHz (SuperCPU)", "24 MHz", "32 MHz", "40 MHz", "48 MHz", "64 MHz", "Max" },
  { "Off (always the speed)", "C128 ($D030 bit 0)", "U64 ($D031 speed)", "U64 ($D031 + $D030 bit 0)" },
  { "Off", "256KB (1764)", "512KB (1750)", "8MB" }, {}, {}, {}, { "Off (no copper)", "On, copper (CTRL+_ X)" }, { "Off", "25%", "50%", "75%", "100%" }, { "Off", "25%", "50%", "75%", "100%" }, {} };
static char romName[129][32];
const char* optLabel(int i) { return LABEL[i]; }
bool optIsList(int i) { return i >= ITEM_KERNAL && i <= ITEM_CART; }
int optCount(int i) { return optIsList(i) ? roms : COUNT[i]; }
const char* optChoice(int i, int n) { return optIsList(i) ? romName[n] : TEXT[i][n]; }
int optCurrent(int i) { return i == ITEM_COL80 ? settings.col80 : i == ITEM_JINGLE ? optLevel(settings.muteBootSid, settings.jingleVolume) : i == ITEM_CHECK ? optLevel(settings.drumCheckOff, settings.drumCheckVolume) : sel_[i]; }
static bool reuOff();
const char* optValue(int i) { spend(40); return i == ITEM_MIDI ? "USB: Sequential" : i == ITEM_REU && reuOff() ? "Off" : optChoice(i, optCurrent(i)); }   // (some time for the page's own work)
static int cantCart = -1;                                         // the list's cartridge of a kind not emulated
bool optCartCant(int i) { return i == cantCart; }
bool optAllowed(int i, int n) { if (i == ITEM_CART && n == cantCart) return false; return i != ITEM_SPEED || n != 9 || sel_[0] != 3; }
void optSet(int i, int n) { if (i == ITEM_COL80) settings.col80 = (uint8_t)n; else if (i == ITEM_JINGLE) optLevelSet(settings.muteBootSid, settings.jingleVolume, n); else if (i == ITEM_CHECK) optLevelSet(settings.drumCheckOff, settings.drumCheckVolume, n); else sel_[i] = n; }
void optStep(int i, bool back) { if (i == ITEM_MIDI) return; int n = optCount(i), k = optCurrent(i); do k = (k + (back ? n - 1 : 1)) % n; while (!optAllowed(i, k)); optSet(i, k); }
bool optPassive() { return sel_[0] == 1; }
static bool reuOff();
bool optLocked(int i) { return (optPassive() && (i == ITEM_SPEED || i == ITEM_TURBO || i == ITEM_COL80 || i == ITEM_MIDI)) || (i == ITEM_REU && reuOff()); }
bool optNoLibrary() { return false; }
static bool df00Reu, df00Lib; enum { EF_CART = 5 };             // the list's fifth cartridge is an EasyFlash one, the sixth the FC3
Df00 optCartDf00(int i) { return i == EF_CART ? df00Reu ? DF00_REU : DF00_RAM : i == EF_CART + 1 ? DF00_ITSELF : DF00_NONE; }
bool optCartDf00Own(int i) { return i == EF_CART && df00Reu != df00Lib; }
bool optCartDf00Change(int i) { if (i != EF_CART) return false; df00Reu = !df00Reu; return true; }
bool optCartBanked() { return sel_[ITEM_CART] >= EF_CART && sel_[ITEM_CART] <= EF_CART + 1; }
Df00 optDf00() { return sel_[0] < 2 ? DF00_NONE : optCartDf00(sel_[ITEM_CART]); }
static bool reuOff() { return optDf00() == DF00_RAM || optDf00() == DF00_ITSELF; }
const char* midiMenuPort(uint8_t p) { static const char* const N[4] = { "Off", "Serial (RX/TX pins)", "USB-C to computer", "USB-C MIDI (keyboards, synths)" }; return N[p]; }
const char* midiMenuPortHelp(uint8_t p, int l) { return p == 2 ? l == 0 ? "A Mac or PC sees a MIDI port," : l == 1 ? "Chimera-64. No other hardware." : "" : p == 3 ? l == 0 ? "They need a POWERED USB hub: the" : l == 1 ? "C64 can't power them. No computer" : "or modem on USB-C then." : ""; }
uint8_t midiMenuChosenPort() { return 2; }
uint8_t midiMenuChosen() { return 1; }
static uint8_t learned; static int forgets;
uint8_t midiMenuLearned() { return learned; }
void midiMenuForget() { forgets++; }
void midiMenuLastTune(char* t, unsigned size) { snprintf(t, size, "Last tune: Monty on the Run"); }
uint8_t midiMenuNextPort(uint8_t p, bool b) { return (uint8_t)((p + (b ? 2 : 1)) % 3); }

#include "../optionsPage.cpp"
static bool tallView() { return S.view.tall; }

// ---- the checks ----
static int bad, checked, keyFrame, wantFrame = -1, missed;
static uint8_t want[192][320]; static bool wantSet;
static std::string dir; static std::vector<std::string> pictures;
static const uint8_t PALETTE[16][3] = { {0,0,0},{255,255,255},{129,51,56},{117,206,200},{142,60,151},{86,172,77},{46,44,155},{237,241,113},{142,80,41},{85,56,0},{196,108,113},{74,74,74},{123,123,123},{169,255,159},{112,109,235},{178,178,178} };
static float lum(int c) { return (float)(PALETTE[c][0] * .2126 + PALETTE[c][1] * .7152 + PALETTE[c][2] * .0722) / 255; }
static void savePicture(const std::string& n) {
  if (dir.empty()) return;
  FILE* const f = fopen((dir + "/" + n + ".ppm").c_str(), "wb");
  if (!f) return;
  if (S.view.tall) {                                    // with the borders
    fprintf(f, "P6 768 544 255\n");
    for (int y = 0; y < 544; y++) for (int x = 0; x < 768; x++) { const int sx = x / 2 - 32; fwrite(PALETTE[sx < 0 || sx > 319 ? 0 : screen_[16 + y / 2][sx]], 1, 3, f); }
    fclose(f);
    return;
  }
  fprintf(f, "P6 640 384 255\n");
  for (int y = 0; y < 384; y++) for (int x = 0; x < 640; x++) fwrite(PALETTE[pic[y / 2][x / 2]], 1, 3, f);
  fclose(f);
}
// Flashing: a block of 16 x 16 pixels (about half a degree seen from a normal distance: finer detail that moves isn't
// flashing) that gets lighter and darker again by a tenth of white, 3 times or more in a second. In any second, the largest
// part of the picture doing so (WCAG 2.3.1 allows a quarter of the central field of view, about 7% of a screen).
static float extreme[12][20]; static int8_t way[12][20]; static uint8_t swings[12][20];
static int second; static double flashing, brightStep; static float brightWas = -1;
static void flicker() {
  float sum = 0;
  for (int by = 0; by < 12; by++) for (int bx = 0; bx < 20; bx++) {
    float l = 0;
    for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) l += lum(pic[by * 16 + y][bx * 16 + x]);
    sum += l; l /= 256;
    float& e = extreme[by][bx];
    if (way[by][bx] >= 0 ? l > e : l < e) e = l;
    else if (way[by][bx] >= 0 ? e - l > .1f : l - e > .1f) { way[by][bx] = way[by][bx] >= 0 ? -1 : 1; e = l; swings[by][bx]++; }
  }
  sum /= 192 * 320;
  if (brightWas >= 0 && fabs((double)(sum - brightWas)) > brightStep) brightStep = fabs((double)(sum - brightWas));
  brightWas = sum;
  if (++second == 50) {
    int n = 0;
    for (auto& r : swings) for (uint8_t& v : r) { n += v >= 6; v = 0; }
    if (n / 240. > flashing) flashing = n / 240.;
    second = 0;
  }
}
// The view TALL: around the page all is black but the key help, which is there to the pixel; the rust is where it belongs.
static uint8_t wantHelp[312][320]; static int8_t wantRust[192][320]; static long rustSeen, rustCut;
static void tallExpect() {
  memset(wantHelp, 0, sizeof wantHelp); memset(wantRust, -1, sizeof wantRust);
  static const int X[4] = { 16, 72, 176, 232 };
  for (int w = 0; w < 8; w++) for (int i = 0; S.help[w][i]; i++) for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++)
    if (glyph(screencode(S.help[w][i]))[y] >> (7 - x) & 1) wantHelp[251 + w / 4 * 11 + y][X[w & 3] + i * 8 + x] = w & 1 ? S.bottomColour : 1;
  for (int n = 0; n < 8; n++) {                         // the icons: 13 lines in three shades, a word; the drum: 21
    const int c = S.icon[n].colour, x0 = 8 + n * 40, len = (int)strlen(S.icon[n].word);
    for (int y = 0; y < 21; y++) for (int x = 0; x < 24; x++) {
      const uint8_t* const d = GFX_ICON[S.icon[n].image] + y * 3; const int q = (d[0] << 16 | d[1] << 8 | d[2]) >> (22 - (x & ~1)) & 3;
      wantHelp[30 + y][x0 + x] = c == 11 ? (q >= 2 ? 11 : 0) : q == 0 ? 0 : q == 1 ? 6 : q == 2 ? c : 1;
    }
    for (int i = 0; i < len; i++) for (int y = 0; y < 7; y++) for (int x = 0; x < 5; x++)
      if (GFX_SMALL[(S.icon[n].word[i] & 63) * 8 + y] >> (4 - x) & 1) wantHelp[44 + y][x0 + (24 - len * 5) / 2 + 1 + i * 5 + x] = c == 12 ? 15 : c;
  }
  if (keyFrame == 0) memset(wantHelp, 0, 55 * 320);      // the display was off: the border opens in line 55 of the first frame
  const int end = (S.rows - 2) * 8;
  for (int i = 3; i >= 0; i--) {
    const int top = (i < 2 ? 0 : end) + GFX_RUST_AT[i][1], line = S.view.lineOf(top);
    if (top + 21 > S.cut * 8) continue;
    for (int y = 0; y < 21; y++) for (int x = 0; x < 24; x++) {
      const uint8_t* const d = GFX_RUST[i] + y * 3; const int c = (d[0] << 16 | d[1] << 8 | d[2]) >> (22 - (x & ~1)) & 3;
      if (c && line + y >= 55 && line + y < 247) { if (line + y < 57) continue; rustSeen++; if (line < 57 || line > 226) rustCut++; wantRust[line + y - 55][GFX_RUST_AT[i][0] + x] = c == 1 ? 9 : c == 2 ? 8 : 11; }
    }
  }
}
static void tallCheck() {
  for (int l = 0; l < 272; l++) for (int x = 0; x < 320; x++) {
    if (l < 16) { if (screen_[l][x] && bad++ < 8) printf("frame %d: line %d x %d not black\n", keyFrame, l, x); }
    else if (l >= 55 && l < 247) { if (wantRust[l - 55][x] >= 0 && screen_[l][x] != wantRust[l - 55][x] && bad++ < 8) printf("frame %d (pos %d): rust, line %d x %d shows %d, not %d\n", keyFrame, S.view.pos, l, x, screen_[l][x], wantRust[l - 55][x]); }
    else if (screen_[l][x] != wantHelp[l][x] && bad++ < 8) printf("frame %d (pos %d): border, line %d x %d shows %d, not %d\n", keyFrame, S.view.pos, l, x, screen_[l][x], wantHelp[l][x]);
  }
}
static void frameDone() {
  if (!wantSet) return;
  checked++;
  if (frames != wantFrame) missed++;
  else for (int y = 0; y < 192; y++) for (int x = 0; x < 320; x++)
    if (!sprPix[y][x] && pic[y][x] != want[y][x]) { if (bad++ < 8) printf("frame %d (pos %d gap %d row %d): line %d x %d shows %d, not %d\n", keyFrame, S.view.pos, S.view.gap, S.view.gapRow, y + 55, x, pic[y][x], want[y][x]); }
  if (S.view.tall) { if (frames == wantFrame) tallCheck(); }
  else for (int y = 168; y < 192; y++) for (int x = 0; x < 320; x++) if (sprPix[y][x]) { if (bad++ < 8) printf("frame %d: a sprite in the key help, line %d\n", keyFrame, y + 55); }
  for (const std::string& p : pictures) savePicture(p);
  pictures.clear();
  flicker();
}
// Called by the page once a frame, after its writes: what this frame should show; the script's keys.
struct Step { int frames; int key; const char* picture; };
static std::vector<Step> script; static size_t at_;
static void expect() {
  const OptionsView& v = S.view;
  if (v.tall) tallExpect();
  for (int k = 0; k < v.shown(); k++) if (v.top() + k < S.rows && v.top() + k < S.cut && (!(S.col[k * 40] & 8) || !(S.col[k * 40 + 39] & 8)) && S.s1[k * 40 + 20] != 32) { if (bad++ < 8) printf("text over a rail, row %d\n", v.top() + k); }
  memset(want, 0, sizeof want);
  for (int y = 0; y < 192; y++) {
    int row, l; const uint8_t* s = S.s1;
    const int gs = v.gapStart(), line = y + 55;
    if (y >= v.height()) { row = v.blankRow() + (y - 168) / 8; l = y & 7; s = S.s2; }
    else { int p = y + v.pos; if (gs && line >= gs) { if (line < gs + v.gap) continue; p -= v.gap; } row = p / 8 - v.top(); l = p & 7; }
    for (int x = 0; x < 320; x++) {
      const uint8_t ch = s[row * 40 + x / 8], b = ch >= BAR && ch < 192 ? (uint8_t)~glyph(S.bar[ch - BAR])[l] : mem[0x2000 + ch * 8 + l], k = S.col[row * 40 + x / 8];
      static const uint8_t M[3] = { 0, 11, 15 };
      if (k & 8) { const int q = b >> (6 - (x & 6)) & 3; want[y][x] = q == 3 ? k & 7 : M[q]; } else want[y][x] = b >> (7 - (x & 7)) & 1 ? k : 0;
    }
  }
  wantFrame = line_ > 200 ? frames + 1 : frames; wantSet = true;
}
static int lateSeen;
int optInput() {
  lateSeen = S.late;
  spend(230);                                         // (the CIA's 8 rows)
  expect();
  keyFrame++;
  if (at_ < script.size() && --script[at_].frames <= 0) {
    if (script[at_].picture) pictures.push_back(script[at_].picture);
    return script[at_++].key;
  }
  return NONE;
}

static bool failed;
static void run(const char* name, bool pal, int romCount, std::vector<Step> s, bool wantSave) {
  cyclesPerLine = pal ? 63 : 65; linesPerFrame = pal ? 312 : 263; clockUs = pal ? 1.01498 : 0.97778;
  memset(ram, 0x20, sizeof ram); memset(mem, 0x20, sizeof mem); memset(vic, 0, sizeof vic); memset(colram, 0, sizeof colram);
  memset(&settings, 0, sizeof settings);
  memset(&S.view, 0, sizeof S.view); border = true; modeInPicture = lateSeen = 0; memset(screen_, 0, sizeof screen_); memset(sprScreen, 0, sizeof sprScreen);
  line_ = vcbase = 0; cy = 1; rc = 7; disp = dma = false; memset(extreme, 0, sizeof extreme); second = 0;
  roms = romCount; script = s; at_ = 0;
  bad = checked = keyFrame = missed = borderNotBlack = maxWriteLine = 0; wantSet = false; flashing = brightStep = 0; brightWas = -1;
  memset(swings, 0, sizeof swings);
  const bool save = optionsPageRun();
  int dirty = 0;
  for (int i = 0x400; i < 0xB000; i++) dirty += mem[i] != 0x20 || ram[i] != 0x20;
  for (int i = 0; i < 25; i++) dirty += sid[i] != 0;
  const bool ok = checked > 100 && !bad && !modeInPicture && !lateSeen && missed <= 1 && !borderNotBlack && save == wantSave && at_ == script.size() && !dirty && flashing < .07;
  if (modeInPicture) printf("%d mode changes inside the picture\n", modeInPicture);
  printf("%s %-22s %d frames, %d wrong pixels, %d frames missed, writes up to line %d, flashing %.1f%% of the picture, brightness step %.1f%%%s\n",
         ok ? "ok  " : "FAIL", name, checked, bad, missed, maxWriteLine, flashing * 100, brightStep * 100, dirty ? ", memory not as before" : "");
  if (!ok) failed = true;
}
// Which icons are lit, and their words: here in capitals when lit, small when dark.
static void iconRules() {
  static const struct { int boot, speed, reu, cart, kernal, basic, midi, port, col80; const char* want; } T[] = {
    { 0, 4, 2, 0, 3, 0, MIDI_SID_DRUMS, 2, 1, "1m off midi wifi vdc drum 40 c64" },       // vanilla: nothing
    { 1, 4, 2, 0, 3, 1, MIDI_SID_DRUMS, 2, 1, "1M 512K midi wifi vdc drum 40 KB" },       // passive: no speed, no MIDI, 40 columns
    { 2, 0, 1, 0, 0, 0, MIDI_OFF, 2, 0, "1M 256K midi wifi vdc drum 40 c64" },
    { 2, 10, 3, 1, 1, 1, 1, 2, 1, "MAX 8MB USB wifi vdc drum 80 KBC" },
    { 3, 4, 0, 0, 0, 0, 1, 1, 0, "20M off DIN wifi vdc drum 40 c64" },
    { 3, 4, 2, 0, 0, 0, 1, 0, 0, "20M 512K midi wifi vdc drum 40 c64" },                  // no port
    { 2, 9, 2, 0, 0, 0, MIDI_SID_DRUMS, 2, 0, "64M 512K USB wifi vdc DRUM 40 c64" },
    { 2, 9, 2, 0, 0, 0, MIDI_SID_DRUMS, 2, 1, "64M 512K midi wifi vdc drum 80 c64" },     // no drums with 80 columns
    { 2, 0, 2, 0, 0, 0, MIDI_SWIFTLINK, 1, 0, "1M 512K midi WIFI vdc drum 40 c64" },
    { 2, 0, 2, 0, 0, 0, MIDI_SWIFTLINK, 2, 0, "1M 512K midi wifi vdc drum 40 c64" },      // SwiftLink to the computer: no module
    { 2, 0, 2, 5, 0, 0, MIDI_SID_DRUMS, 2, 0, "1M off midi wifi vdc drum 40 C" },         // EasyFlash has the I/O pages
  };
  for (const auto& t : T) {
    sel_[ITEM_BOOT] = t.boot; sel_[ITEM_SPEED] = t.speed; sel_[ITEM_REU] = t.reu; sel_[ITEM_CART] = t.cart; sel_[ITEM_KERNAL] = t.kernal; sel_[ITEM_BASIC] = t.basic;
    settings.midi = (uint8_t)t.midi; settings.midiPort = (uint8_t)t.port; settings.col80 = (uint8_t)t.col80;
    icons();
    std::string got;
    for (const auto& i : S.icon) { if (!got.empty()) got += ' '; for (const char* w = *i.word ? i.word : "DRUM"; *w; w++) got += i.colour == DARK_GREY ? (char)tolower(*w) : *w; }
    if (got != t.want) { printf("FAIL icons: %s, not %s\n", got.c_str(), t.want); failed = true; }
  }
}
int main(int argc, char** argv) {
  if (argc > 1) dir = argv[1];
  static const char* const N[] = { "C64 (built in)", "DOLPHIN DOS 2", "EXOS V3", "JIFFYDOS 6.01", "SPEEDDOS PLUS", "SUPERCPU 2.04", "TURBO TAPE" };
  const char* const roms = getenv("VICE_ROMS") ? getenv("VICE_ROMS") : "/Applications/vice-arm64-gtk3-3.10/VICE.app/Contents/Resources/share/vice/C64";
  FILE* const f = fopen((std::string(roms) + "/chargen-901225-01.bin").c_str(), "rb");   // the C64's character ROM, VICE's copy
  if (!f || fread(charROM, 1, 4096, f) != 4096) { printf("no chargen-901225-01.bin in %s (set VICE_ROMS)\n", roms); return 2; }
  for (int i = 0; i < 129; i++) { if (i < 7) snprintf(romName[i], 32, "%s", N[i]); else snprintf(romName[i], 32, "%c ROM NUMBER %d", 'A' + i % 26, i); }
  for (int i = 0; i < MIDI_COUNT; i++) { static const char* const M[] = { "Off", "Sequential", "Passport/Syntech", "Datel/Siel/JMS", "Namesoft", "Maplin", "Moog Song Producer", "Kerberos", "SID drums (no cartridge)", "SwiftLink (modem)" };
    MI[i].label = M[i]; MI[i].notes[0] = "$DE00-$DE03  IRQ"; MI[i].notes[1] = "Sequential Circuits 242, Model 64,"; MI[i].notes[2] = "Geerdes, Dr.T's Model T"; MI[i].notes[3] = "Dr.T's KCS, Algorithmic Composer"; }
  for (int pal = 1; pal >= 0; pal--) {
    const char* const p = pal ? "PAL" : "NTSC";
    #define PIC(n) (pal ? n : nullptr)
    run((std::string(p) + " lists").c_str(), pal, 7, { { 20, NONE, PIC("1-start") }, { 10, DOWN }, { 10, DOWN }, { 10, DOWN }, { 10, DOWN }, { 60, SPACE }, { 8, NONE, PIC("2-opening") }, { 60, NONE, PIC("3-kernal") },
      { 5, DOWN }, { 5, UP }, { 5, UP }, { 5, 'T' }, { 5, RIGHT }, { 5, LEFT }, { 30, SAVE }, { 3, DOWN }, { 60, UP }, { 60, UP }, { 5, UP }, { 5, UP }, { 40, UP }, { 40, SPACE }, { 90, NONE, PIC("4-boot") }, { 20, BOOT }, { 60, UP }, { 90, NONE, PIC("5-end") }, { 60, SAVE }, }, true);
    run((std::string(p) + " 128 ROMs").c_str(), pal, 129, { { 20, DOWN }, { 10, DOWN }, { 10, DOWN }, { 10, DOWN }, { 40, SPACE }, { 90, RIGHT }, { 40, RIGHT }, { 40, RIGHT }, { 40, UP }, { 10, 'Z' }, { 60, SAVE }, { 150, SPACE }, { 90, BOOT }, { 150, LEFT }, { 30, BOOT } }, false);
    run((std::string(p) + " MIDI, 80 columns").c_str(), pal, 7, { { 20, UP }, { 60, SPACE }, { 90, NONE, PIC("6-midi") }, { 5, RIGHT }, { 5, DOWN }, { 5, UP }, { 30, SAVE }, { 90, UP }, { 10, UP }, { 10, UP }, { 40, SPACE }, { 70, DOWN }, { 5, DOWN }, { 5, RIGHT }, { 5, DOWN }, { 5, LEFT }, { 40, NONE, PIC("7-80columns") }, { 30, 'D' }, { 5, BOOT }, { 90, SAVE } }, true);
    settings.col80Colour = settings.col80Cells = 0;   // 80 COLUMNS (four up): its last line, SHOWN IN, turns both on
    run((std::string(p) + " 80 columns, all colours").c_str(), pal, 7, { { 20, UP }, { 10, UP }, { 10, UP }, { 10, UP }, { 40, SPACE }, { 90, DOWN }, { 5, DOWN }, { 5, DOWN }, { 5, DOWN }, { 5, settings.col80 ? NONE : DOWN }, { 5, RIGHT }, { 40, NONE, PIC("10-allcolours") }, { 5, BOOT }, { 90, SAVE } }, true);
    if (settings.col80Colour != 1 || settings.col80Cells != 1) { printf("FAIL all colours: %d, cells %d\n", settings.col80Colour, settings.col80Cells); failed = true; }
    settings.col80Colour = settings.col80Cells = 0;
    settings.sidUnknown = 0;                   // SID DRUMS is two up from the first: U turns unknown tunes on, RETURN keeps it, RUN/STOP doesn't
    run((std::string(p) + " MIDI, unknown tunes").c_str(), pal, 7, { { 20, UP }, { 60, SPACE }, { 90, UP }, { 5, UP }, { 20, 'U' }, { 40, NONE, PIC("8-siddrums") }, { 20, SPACE }, { 90, SPACE }, { 90, UP }, { 5, UP }, { 20, 'U' }, { 20, BOOT }, { 90, SAVE } }, true);
    if (settings.sidUnknown != 1 || settings.midi != MIDI_SID_DRUMS) { printf("FAIL unknown tunes: %d, interface %d\n", settings.sidUnknown, settings.midi); failed = true; }
    if (settings.sidDrumsOnly) { printf("FAIL the SID drums' own sound changed by itself\n"); failed = true; }
    run((std::string(p) + " MIDI, SID drums: MIDI").c_str(), pal, 7, { { 20, UP }, { 60, SPACE }, { 90, UP }, { 5, UP }, { 20, 'D' }, { 40, NONE, PIC("9-drumsmidi") }, { 20, SPACE }, { 90, SPACE }, { 90, UP }, { 5, UP }, { 20, 'D' }, { 20, BOOT }, { 90, SAVE } }, true);
    if (settings.sidDrumsOnly != 1 || settings.sidUnknown || settings.midi != MIDI_SID_DRUMS) { printf("FAIL SID drums: %d, unknown %d\n", settings.sidDrumsOnly, settings.sidUnknown); failed = true; }
    settings.sidDrumsOnly = 0;
    settings.sidUnknown = 0;
    run((std::string(p) + " DRUM CHECK off").c_str(), pal, 7, { { 20, UP }, { 10, UP }, { 40, NONE, PIC("22-check") }, { 10, RIGHT }, { 40, NONE, PIC("23-checkoff") }, { 60, SAVE } }, true);
    if (settings.drumCheckOff != 1 || settings.muteBootSid) { printf("FAIL drum check: %d, jingle %d\n", settings.drumCheckOff, settings.muteBootSid); failed = true; }
    settings.drumCheckOff = 0;
    // Their volumes: the drum check two steps down, the jingle three (heard at once), then off and on again at the lowest
    run((std::string(p) + " volumes").c_str(), pal, 7, { { 20, UP }, { 10, UP }, { 10, LEFT }, { 10, LEFT }, { 10, UP }, { 10, LEFT }, { 10, LEFT }, { 10, LEFT }, { 40, NONE, PIC("26-volumes") }, { 60, LEFT }, { 60, RIGHT }, { 40, SAVE } }, true);
    if (settings.drumCheckOff || settings.drumCheckVolume != 2 || settings.muteBootSid || settings.jingleVolume != 3) { printf("FAIL volumes: drum check %d %d, jingle %d %d\n", settings.drumCheckOff, settings.drumCheckVolume, settings.muteBootSid, settings.jingleVolume); failed = true; }
    if (loudest != 4) { printf("FAIL the way out's volume: %d\n", loudest); failed = true; }   // (25% of 15; the menu's own sounds before it began at 8)
    // 80 COLUMNS (four up): RETURN on Off or On takes it; RUN/STOP doesn't, nor RETURN on a colour
    #define TO80 { 20, UP }, { 10, UP }, { 10, UP }, { 10, UP }, { 40, SPACE }
    const auto want80 = [&](const char* what, int want, std::vector<Step> s) {
      run((std::string(p) + " 80 columns: " + what).c_str(), pal, 7, s, true);
      if (settings.col80 != want) { printf("FAIL 80 columns, %s: %d\n", what, settings.col80); failed = true; }
    };
    want80("RETURN on On", 1, { TO80, { 90, DOWN }, { 40, NONE, PIC("25-return") }, { 5, SAVE }, { 90, SAVE } });
    want80("and Off again", 0, { TO80, { 90, DOWN }, { 5, SAVE }, { 90, SPACE }, { 90, UP }, { 5, SAVE }, { 90, SAVE } });
    want80("RUN/STOP on On", 0, { TO80, { 90, DOWN }, { 5, BOOT }, { 90, SAVE } });
    want80("RETURN on TEXT", 0, { TO80, { 90, DOWN }, { 5, DOWN }, { 5, SAVE }, { 90, SAVE } });
    // The 80 columns on: the page says that the drums are off. (SPACE comes at the same place in flicker()'s 50 frames as in
    // the runs above: the MIDI page scrolling open measures 2% to 13%, depending on where those 50 frames start.)
    run((std::string(p) + " SID drums, 80 columns on").c_str(), pal, 7, { { 20, UP }, { 60, UP }, { 60, UP }, { 60, UP }, { 60, RIGHT }, { 60, DOWN }, { 60, DOWN }, { 60, DOWN }, { 90, SPACE }, { 90, UP }, { 5, UP }, { 40, NONE, PIC("24-off80") }, { 20, SPACE }, { 90, SAVE } }, true);
    if (settings.col80 != 1) { printf("FAIL the 80 columns weren't on: %d\n", settings.col80); failed = true; }
    settings.col80 = 0;
    // F forgets the learned tunes: only with RETURN in the section and RETURN at the end, on SID DRUMS
    #define DRUMS { 20, UP }, { 60, SPACE }, { 90, UP }, { 5, UP }
    const auto forgot = [&](const char* what, int count, int want, std::vector<Step> s, bool save) {
      settings.midi = 0; learned = (uint8_t)count; forgets = 0;
      run((std::string(p) + what).c_str(), pal, 7, s, save);
      if (forgets != want) { printf("FAIL %s%s: forgot %d times, not %d\n", p, what, forgets, want); failed = true; }
    };
    forgot(" forget", 12, 1, { DRUMS, { 40, NONE, PIC("19-learned") }, { 20, 'F' }, { 40, NONE, PIC("20-forget") }, { 20, SPACE }, { 90, SAVE } }, true);
    forgot(" forget, booted only", 12, 0, { DRUMS, { 20, 'F' }, { 20, SPACE }, { 90, BOOT } }, false);
    forgot(" forget, RUN/STOP", 64, 0, { DRUMS, { 20, 'F' }, { 20, BOOT }, { 90, SAVE } }, true);
    forgot(" forget, twice", 12, 0, { DRUMS, { 20, 'F' }, { 20, 'F' }, { 20, SPACE }, { 90, SAVE } }, true);
    forgot(" forget, another picked", 12, 0, { DRUMS, { 20, 'F' }, { 20, UP }, { 20, SPACE }, { 90, SAVE } }, true);
    forgot(" none learned", 0, 0, { DRUMS, { 20, 'F' }, { 40, NONE, PIC("21-nonelearned") }, { 20, SPACE }, { 90, SAVE } }, true);
    // CARTRIDGE (five up): the EasyFlash one with its RAM has the REU off and locked; F1 in the list, and on the line,
    // gives it the REU; the size chosen (sel_) stays; the FC3 has it off and F1 does nothing.
    const int boot = sel_[0], reu = sel_[ITEM_REU];
    #define UP5 { 20, UP }, { 10, UP }, { 10, UP }, { 10, UP }, { 10, UP }
    sel_[0] = 2; sel_[ITEM_REU] = 3; sel_[ITEM_CART] = 0; df00Reu = false;
    run((std::string(p) + " EasyFlash, its RAM").c_str(), pal, 7, { UP5, { 60, SPACE }, { 90, UP }, { 5, UP }, { 40, NONE, PIC("11-efram") }, { 20, SAVE }, { 90, UP }, { 5, UP }, { 5, UP }, { 40, NONE, PIC("12-reuoff") }, { 5, RIGHT }, { 5, SPACE }, { 40, SAVE } }, true);
    if (sel_[ITEM_CART] != EF_CART || sel_[ITEM_REU] != 3 || !reuOff()) { printf("FAIL EasyFlash's RAM: cart %d, REU %d, off %d\n", sel_[ITEM_CART], sel_[ITEM_REU], reuOff()); failed = true; }
    run((std::string(p) + " EasyFlash, the REU").c_str(), pal, 7, { UP5, { 60, SPACE }, { 90, F1 }, { 40, NONE, PIC("13-efreu") }, { 20, SAVE }, { 90, UP }, { 5, UP }, { 5, UP }, { 40, NONE, PIC("14-reuon") }, { 5, LEFT }, { 40, SAVE } }, true);
    if (!df00Reu || sel_[ITEM_REU] != 2) { printf("FAIL EasyFlash with the REU: %d, size %d\n", df00Reu, sel_[ITEM_REU]); failed = true; }
    run((std::string(p) + " F1 on the line, the FC3").c_str(), pal, 7, { UP5, { 60, F1 }, { 40, NONE, PIC("15-line") }, { 5, RIGHT }, { 20, F1 }, { 5, UP }, { 20, F1 }, { 60, SAVE } }, true);
    if (df00Reu || sel_[ITEM_CART] != EF_CART + 1 || !reuOff()) { printf("FAIL F1 on the line: %d, cart %d\n", df00Reu, sel_[ITEM_CART]); failed = true; }
    // The library says REU, the board RAM: both shown, in the list (picked or not) and on the line, until F1 has them the same.
    sel_[ITEM_CART] = 0; df00Reu = false; df00Lib = true;
    run((std::string(p) + " EasyFlash, not as the library").c_str(), pal, 7, { UP5, { 60, SPACE }, { 60, NONE, PIC("16-other") }, { 20, UP }, { 5, UP }, { 40, NONE, PIC("17-otherpick") }, { 20, SAVE }, { 60, NONE, PIC("18-otherline") }, { 20, F1 }, { 40, NONE, PIC("19-same") }, { 40, SAVE } }, true);
    if (!df00Reu || sel_[ITEM_CART] != EF_CART) { printf("FAIL F1 back to the library's: %d, cart %d\n", df00Reu, sel_[ITEM_CART]); failed = true; }
    df00Lib = df00Reu = false;
    // One the board can't run (the second): in the list, and the choice goes past it, both ways, and by its letter.
    cantCart = 2; sel_[ITEM_CART] = 0;
    run((std::string(p) + " a cartridge not supported").c_str(), pal, 7, { UP5, { 60, SPACE }, { 90, DOWN }, { 10, DOWN }, { 40, NONE, PIC("22-cant") }, { 20, UP }, { 5, DOWN }, { 5, 'E' }, { 20, SAVE }, { 60, LEFT }, { 40, SAVE } }, true);
    if (sel_[ITEM_CART] != 1) { printf("FAIL the cartridge not supported: %d chosen, not 1\n", sel_[ITEM_CART]); failed = true; }
    cantCart = -1;
    sel_[0] = boot; sel_[ITEM_REU] = reu; sel_[ITEM_CART] = 0;
    run((std::string(p) + " by itself, 60s").c_str(), pal, 7, { { 3000, LEFT }, { 60, BOOT } }, false);
  }
  iconRules();
  if (!rustSeen || !rustCut) { printf("FAIL the rust was never at the page's edge\n"); failed = true; }
  printf("compared every frame: %s\n", failed ? "FAILED" : "0 failed");
  return failed;
}
