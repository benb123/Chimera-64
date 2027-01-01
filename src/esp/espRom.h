// SPDX-License-Identifier: GPL-3.0-or-later
// Writes an ESP8266's flash through its boot ROM, over its serial port (what esptool does with --no-stub). Free of any
// hardware: espInstall.cpp has the pins; tests/test_esprom.cpp runs it against a simulated ESP-01.
//
// IO needs: void put(uint8_t); int get(uint32_t us) (-1: nothing came); void restart(bool install); void drain();
// void speed(uint32_t baud); void wait(uint32_t ms)
#pragma once
#include <stdint.h>
#include <string.h>

#define ESP_IMAGE_FLASH_OFFSET 0x00D00000u     // the image in our flash: between the SID drums' maps and what they learned
struct EspImage {
  enum : uint32_t { MAGIC = 0x31505345u, LARGEST = 0xF0000u };
  uint32_t magic, size;
  char version[8];
  uint8_t data[];
  int number() const {                         // version, as EspRom's installed() gives it
    int v[2] = { 0, 0 }, k = 0;
    for (const char* s = version; *s && s < version + sizeof version; s++) if (*s == '.') k = 1; else v[k] = v[k] * 10 + *s - '0';
    return v[0] * 100 + v[1];
  }
  bool ok() const { return magic == MAGIC && size > 0x1000u && size <= LARGEST && data[0] == 0xE9; }
};

template <typename IO> struct EspRom {
  enum { FLASH_BEGIN = 2, FLASH_DATA = 3, SYNC = 8, WRITE_REG = 9, READ_REG = 10 };
  enum : uint32_t { BLOCK = 1024, SECTOR = 4096, CHIP_REG = 0x40001000u, ESP8266 = 0xFFF0C101u,
                    SPI_CMD = 0x60000200u, SPI_ADDR = 0x60000204u, SPI_W0 = 0x60000240u, SPI_READ = 1u << 31 };
  IO& io;
  explicit EspRom(IO& i) : io(i) {}

  void slip(uint8_t b) {
    if (b == 0xC0) { io.put(0xDB); io.put(0xDC); }
    else if (b == 0xDB) { io.put(0xDB); io.put(0xDD); }
    else io.put(b);
  }
  void slipWord(uint32_t v) { for (int i = 0; i < 4; i++) slip((uint8_t)(v >> i * 8)); }

  // HEAD: a command's words; DATA: what follows them
  void send(uint8_t op, const uint32_t* head, uint32_t words, const uint8_t* data = nullptr, uint32_t size = 0, uint32_t sum = 0) {
    io.drain();
    io.put(0xC0);
    slip(0); slip(op);
    const uint32_t n = words * 4u + size;
    slip((uint8_t)n); slip((uint8_t)(n >> 8));
    slipWord(sum);
    for (uint32_t i = 0; i < words; i++) slipWord(head[i]);
    for (uint32_t i = 0; i < size; i++) slip(data[i]);
    io.put(0xC0);
  }
  // The answer to OP: its status is 0. Others (SYNC has eight) are passed over, and the noise of the chip's start. US: how long
  // the line may be silent.
  bool answer(uint8_t op, uint32_t us, uint32_t* value = nullptr) {
    uint8_t p[16];
    uint32_t n = 0, noise = 0;
    bool in = false, escape = false;
    for (;;) {
      const int c = io.get(us);
      if (c < 0 || ++noise > 4096u) return false;
      if (c == 0xC0) {
        if (in && n >= 10u && p[0] == 1 && p[1] == op) {
          if (value) *value = (uint32_t)p[4] | (uint32_t)p[5] << 8 | (uint32_t)p[6] << 16 | (uint32_t)p[7] << 24;
          return p[8] == 0;
        }
        in = true; n = 0; escape = false;
        continue;
      }
      if (!in) continue;
      uint8_t b = (uint8_t)c;
      if (escape) { b = b == 0xDC ? 0xC0 : 0xDB; escape = false; }
      else if (b == 0xDB) { escape = true; continue; }
      if (n < sizeof p) p[n++] = b;
    }
  }

  bool readReg(uint32_t a, uint32_t& v) { send(READ_REG, &a, 1); return answer(READ_REG, 200000, &v); }
  bool writeReg(uint32_t a, uint32_t v) {
    const uint32_t h[4] = { a, v, 0xFFFFFFFFu, 0 };
    send(WRITE_REG, h, 4);
    return answer(WRITE_REG, 200000);
  }
  bool begin(uint32_t erase, uint32_t blocks, uint32_t us) {
    const uint32_t h[4] = { erase, blocks, BLOCK, 0 };
    send(FLASH_BEGIN, h, 4);
    return answer(FLASH_BEGIN, us);
  }

  // Restarts the chip into its ROM. False: nothing there (or not an ESP8266)
  bool enter() {
    uint8_t d[36] = { 7, 7, 0x12, 0x20 };
    memset(d + 4, 0x55, 32);                                     // (the ROM measures the baud rate on these)
    for (int tries = 0; tries < 2; tries++) {
      io.restart(true);
      for (int i = 0; i < 5; i++) {
        send(SYNC, nullptr, 0, d, sizeof d);
        if (!answer(SYNC, 60000)) continue;
        while (io.get(20000) >= 0) {}                            // its other seven
        uint32_t chip;
        return readReg(CHIP_REG, chip) && chip == ESP8266 && begin(0, 0, 500000);     // (that turns its flash's pins on)
      }
    }
    return false;
  }

  // 32 bytes of its flash at AT (a multiple of 4)
  bool read(uint32_t at, uint8_t* d) {
    if (!writeReg(SPI_ADDR, at | 32u << 24) || !writeReg(SPI_CMD, SPI_READ)) return false;
    uint32_t v = SPI_READ;
    for (int i = 0; i < 20 && v & SPI_READ; i++) if (!readReg(SPI_CMD, v)) return false;
    if (v & SPI_READ) return false;
    for (uint32_t i = 0; i < 8; i++) {
      if (!readReg(SPI_W0 + i * 4u, v)) return false;
      for (int k = 0; k < 4; k++) d[i * 4u + k] = (uint8_t)(v >> k * 8);
    }
    return true;
  }
  enum Found { SAME, OTHER, NO_ANSWER };
  // Is the image on it? SAMPLES places, spread over it. Not the first 16 bytes: the flash's own size and mode may be in them.
  Found compare(const EspImage& m, uint32_t samples) {
    for (uint32_t i = 0; i < samples; i++) {
      const uint32_t at = (64u + (uint32_t)((uint64_t)(m.size - 128u) * i / (samples - 1u))) & ~3u;
      uint8_t d[32];
      if (!read(at, d)) return NO_ANSWER;
      if (memcmp(d, m.data + at, 32)) return OTHER;
    }
    return SAME;
  }

  // Starts the module's own firmware and asks it (ATI): ESP-HushWiFi's version as 100 * X + Y, or -1 (another firmware, or none).
  // At the speeds it can be set to, its own first. The line is left at 115200 baud.
  int installed() {
    static const uint32_t SPEEDS[] = { 19200, 115200, 9600, 38400, 57600, 2400, 1200 };
    int v = -1;
    io.restart(false);
    io.wait(900);
    for (uint32_t i = 0; i < sizeof SPEEDS / sizeof *SPEEDS && v < 0; i++) {
      io.speed(SPEEDS[i]);
      io.put('\r');                                              // (ends what the last speed left in its line)
      io.wait(60);
      io.drain();
      for (const char* s = "ATI\r"; *s; s++) io.put((uint8_t)*s);
      v = version();
    }
    io.speed(115200);
    return v;
  }
  // "HushWiFi X.Y" in what comes
  int version() {
    static const char NAME[] = "HushWiFi ";
    uint32_t n = 0, x = 0, y = 0;
    enum { NAMED, MAJOR, MINOR } at = NAMED;
    for (int k = 0; k < 600; k++) {
      const int c = io.get(150000);
      if (c < 0) return at == MINOR && n ? (int)(x * 100u + y) : -1;
      const bool digit = c >= '0' && c <= '9';
      if (at == NAMED) {
        n = c == NAME[n] ? n + 1u : c == NAME[0] ? 1u : 0u;
        if (!NAME[n]) { at = MAJOR; n = 0; }
      } else if (digit && n < 2u) {
        (at == MAJOR ? x : y) = (at == MAJOR ? x : y) * 10u + (uint32_t)(c - '0');
        n++;
      } else if (at == MAJOR && c == '.' && n) {
        at = MINOR; n = 0;
      } else if (at == MINOR && n && !digit) {
        return (int)(x * 100u + y);
      } else {
        at = NAMED; n = x = y = 0;
      }
    }
    return -1;
  }

  // The ROM erases more than it is asked to (esptool's get_erase_size())
  static uint32_t eraseSize(uint32_t size) {
    const uint32_t n = (size + SECTOR - 1u) / SECTOR, head = n < 16u ? n : 16u;
    return n < 2u * head ? (n + 1u) / 2u * SECTOR : (n - head) * SECTOR;
  }
  // PROGRESS(blocks done, of) after each block
  template <typename P> bool write(const EspImage& m, P progress) {
    const uint32_t blocks = (m.size + BLOCK - 1u) / BLOCK;
    progress(0u, blocks);
    if (!begin(eraseSize(m.size), blocks, 30000000)) return false;
    uint8_t b[BLOCK];
    for (uint32_t i = 0; i < blocks; i++) {
      const uint32_t at = i * BLOCK, n = m.size - at < BLOCK ? m.size - at : (uint32_t)BLOCK;
      memcpy(b, m.data + at, n);
      memset(b + n, 0xFF, BLOCK - n);
      uint8_t sum = 0xEF;
      for (uint32_t k = 0; k < BLOCK; k++) sum ^= b[k];
      const uint32_t h[4] = { BLOCK, i, 0, 0 };
      send(FLASH_DATA, h, 4, b, BLOCK, sum);
      if (!answer(FLASH_DATA, 3000000)) return false;
      progress(i + 1u, blocks);
    }
    return true;
  }
};
