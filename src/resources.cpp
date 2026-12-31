// SPDX-License-Identifier: GPL-3.0-or-later
#include <stdio.h>
#include "pico/stdlib.h"
#include "util/logging.h"
#include "interface/busAccess.h"
#include "resources.h"
#include "boot.h"
#include "hardware/pio.h"

// See excellent table at https://c64os.com/post/versa64cart that this is based on (in reverse order for an array).
const uint8_t PLA[32] = {
  // 0..7 (16KB Cart)
  MAP_LORAM | MAP_RAM                           | MAP_IORAM, // Note all RAM
  MAP_LORAM | MAP_RAM                           | MAP_IORAM, // Note all RAM
  MAP_LORAM | MAP_RAM              | MAP_CARTHI | MAP_CHARROM | MAP_KERNEL,
  MAP_LORAM | MAP_RAM | MAP_CARTLO | MAP_CARTHI | MAP_CHARROM | MAP_KERNEL,
  MAP_LORAM | MAP_RAM                           | MAP_IORAM, // Note all RAM
  MAP_LORAM | MAP_RAM                           | MAP_IO,
  MAP_LORAM | MAP_RAM              | MAP_CARTHI | MAP_IO      | MAP_KERNEL,
  MAP_LORAM | MAP_RAM | MAP_CARTLO | MAP_CARTHI | MAP_IO      | MAP_KERNEL,

  // 8..15 (8KB Cart)
  MAP_LORAM | MAP_RAM                           | MAP_IORAM, // Note all RAM
  MAP_LORAM | MAP_RAM                           | MAP_CHARROM,
  MAP_LORAM | MAP_RAM                           | MAP_CHARROM | MAP_KERNEL,
  MAP_LORAM | MAP_RAM | MAP_CARTLO | MAP_BASIC  | MAP_CHARROM | MAP_KERNEL,
  MAP_LORAM | MAP_RAM                           | MAP_IORAM, // Note all RAM
  MAP_LORAM | MAP_RAM                           | MAP_IO,
  MAP_LORAM | MAP_RAM                           | MAP_IO      | MAP_KERNEL,
  MAP_LORAM | MAP_RAM | MAP_CARTLO | MAP_BASIC  | MAP_IO      | MAP_KERNEL,

  // 16..23 (Ultimax mode with 1KB RAM only, Cart ROM HI is in place of Kernel ROM)
  MAP_LORAM |           MAP_CARTLO              | MAP_IO      | MAP_CARTHI_UMAX,
  MAP_LORAM |           MAP_CARTLO              | MAP_IO      | MAP_CARTHI_UMAX,
  MAP_LORAM |           MAP_CARTLO              | MAP_IO      | MAP_CARTHI_UMAX,
  MAP_LORAM |           MAP_CARTLO              | MAP_IO      | MAP_CARTHI_UMAX,
  MAP_LORAM |           MAP_CARTLO              | MAP_IO      | MAP_CARTHI_UMAX,
  MAP_LORAM |           MAP_CARTLO              | MAP_IO      | MAP_CARTHI_UMAX,
  MAP_LORAM |           MAP_CARTLO              | MAP_IO      | MAP_CARTHI_UMAX,
  MAP_LORAM |           MAP_CARTLO              | MAP_IO      | MAP_CARTHI_UMAX,

  // 24-31 (No Cart)
  MAP_LORAM | MAP_RAM                           | MAP_IORAM, // Note all RAM
  MAP_LORAM | MAP_RAM                           | MAP_CHARROM,
  MAP_LORAM | MAP_RAM                           | MAP_CHARROM | MAP_KERNEL,
  MAP_LORAM | MAP_RAM              | MAP_BASIC  | MAP_CHARROM | MAP_KERNEL,
  MAP_LORAM | MAP_RAM                           | MAP_IORAM, // Note all RAM
  MAP_LORAM | MAP_RAM                           | MAP_IO,
  MAP_LORAM | MAP_RAM                           | MAP_IO      | MAP_KERNEL,
  MAP_LORAM | MAP_RAM              | MAP_BASIC  | MAP_IO      | MAP_KERNEL
};

uint8_t ram[64 * 1024];
uint8_t extraRam[512]; // 0xD200-0xD3FF
uint8_t colourRAM[1024]; // 0xD800-0xDBFF
extern uint8_t charROM[4 * 1024];
extern uint8_t charROM[4 * 1024];
extern uint8_t romCartLow[8 * 1024]; // $8000-$9FFF
extern uint8_t romBASIC[8 * 1024];   // Or Cart High if 16KB cart fitted.
#define romCartHi romBASIC
extern uint8_t romKernal[8 * 1024];

uint8_t exRomAndGameUpperBits;
uint8_t pla;

// Note that we can't access the 64's 6510 port lines so we map externally i.e. the ROMs are 
// present in the Pico's RAM instead.
#define virtualPort ram

uint8_t OTHER_KERNAL_CHECKSUMS[] = {
  0x9D, // JiffyDOS
  0x00 // End
};

uint8_t OTHER_BASIC_CHECKSUMS[] = {
  0x00 // End
};

bool copyROM(uint16_t from, uint8_t* to, uint16_t size, uint8_t otherCS[] = NULL, bool slowRead = false) {

  /*if (slowRead) {
    for (uint8_t i = 0; i < 255; i++) {
      readByte(0xDE00); // Do this for carts like FastLoad to discharge the internal capacitor to enable.
    }
  }*/
  uint16_t romAddress = from;
  LOG("Copy ROM at $%04X...\n", romAddress);
  sleep_ms(100);

  uint16_t sum = 0;
  uint8_t carry = 0;
  while (size > 0) {
    uint8_t b = readByte(from++);
    *to++ = b;
    
    // Commodore's algorithm.
    sum += (b + carry);
    carry = 0;
    if (sum > 255) {
      // 8-bit sum wrapped around
      sum -= 256;
      carry = 1;
    }

    size--;
    if (slowRead) {
      sleep_us(1);
    }
  }

  // Check Old and new Commodore algorithms
  uint8_t expectedSum = (romAddress >> 8);
  uint8_t sumWithCarry = (sum + carry);
  if ((sum != expectedSum) && (sumWithCarry != expectedSum)) {

    bool matchedCS = false;
    if (otherCS) {
      // Check for other valid checksums (new or old algorithm)
      for (uint8_t i = 0; otherCS[i] != 0x00; i++) {
        if (otherCS[i] == sum || otherCS[i] == sumWithCarry) {
          matchedCS = true;
          break;
        }
      }
    }
    
    if (!matchedCS) {
      bootChecksumFault("FAILED: Checksum for ROM at $%04X is %02X (or new alg. %02X) instead of %02X (or other known ROMs)!\n", romAddress, sum, (sum + carry), expectedSum);
      return false;
    }
  }
  return true;
}

bool simpleRAMCheck(uint16_t addr = 0x0400) {
  LOG("Check if RAM present. ");
  writeByte(addr, 0xAA);
  waitWriteCompleted();
  uint8_t b1 = readByte(addr);

  writeByte(addr, 0x55);
  waitWriteCompleted();
  uint8_t b2 = readByte(addr);

  bool ok = (b1 == 0xAA) && (b2 == 0x55);
  if (!ok) {
    bootRamProbeFault("ok=%d (%x got %x, %x - expected 0xAA, 0x55)\n", ok, addr, b1, b2);
    sleep_ms(10);
  }
  return ok;
}

// Check if the RESET vector at $FFFC is the standard one (value of $FCE2) i.e. a Kernal referencing into itself is present.
bool checkKernalPresent() {
  LOG("kernalPresent? ");
  uint8_t b1 = readByte(0xFFFC);
  uint8_t b2 = readByte(0xFFFD);

  bool kernalPresent = b1 == 0xE2 && b2 == 0xFC;
  LOG("kernalPresent=%d (0xFFFD/C = %x%x)\n", kernalPresent, b2, b1, &OTHER_KERNAL_CHECKSUMS);
  return kernalPresent;
}

bool checkBASICPresent() {
  // Check for 16KB cart by detecting that BASIC ROM is not present!
  // $A004 Text "CBMBASIC"
  char* match = (char*)"CBMBASIC";
  uint16_t a = 0xA004;
  for (; a <= 0xA00B; a++) {
    if ((readByte(a) & 0x7F) != *match++) break;
  }
  return (a == 0xA00C);
}

bool checkAutoBootCartPresent() {
    // Is a Cart with autoboot in the lower slot. Find "CBM80"
    // $8004 Text "CBM80" as 0xC3, 0xC2, 0xCD, 0x38, 0x30 i.e. capitalised PETSCII has MSB set (we ignore that here).
    char* match = (char*)"CBM80";
    uint16_t a = 0x8004;
    for (; a <= 0x8008; a++) {
      if ((readByte(a) & 0x7F) != *match++) break;
    }

    bool cart = (a == 0x8009);

    // A real cart, or a cart image left in RAM (C64 RAM survives a reset: an emulated cart's ROM copied there
    // looped the boot on its checksum)? A write to $8004 goes to the RAM under a cart's ROM: a cart still reads
    // the same. (Compare with what was read: the signature has bit 7 set, $C3 not 'C'.)
    if (cart) {
      const uint8_t was = readByte(0x8004);
      writeByte(0x8004, was ^ 0xFF);
      waitWriteCompleted();
      cart = readByte(0x8004) == was;
      writeByte(0x8004, was);  // RAM: put it back (a cart: the RAM under it)
      waitWriteCompleted();
      if (!cart) LOG("CBM80 at $8004 is in RAM, not a cart\n");
    }

    return cart;
}

void detectCartsExRomAndGameModes() {
  bool cartLow8Kfitted;
  bool cartHigh8Kfitted;
  bool kernalPresent;

  virtualPort[0] = 0x2F; // Actually ram[0]
  virtualPort[1] = 0x37; // Actually ram[1]

  while (!simpleRAMCheck()) {
    sleep_ms(100);
  }

  kernalPresent = checkKernalPresent();
  if (kernalPresent) {
      while (!copyROM(0xE000, romKernal, 8192, OTHER_KERNAL_CHECKSUMS));
  }

  if (kernalPresent) {
    cartLow8Kfitted = checkAutoBootCartPresent();
    cartHigh8Kfitted = !checkBASICPresent();
  } else {
    // Ultimax mode checks. No Kernal present and the HIROM is in place of the Kernal. "Jupiter Lander" is one of these (and a good test cart).
    cartLow8Kfitted = true;
    cartHigh8Kfitted = true;
  }

  LOG("cartLow8Kfitted=%d\n", cartLow8Kfitted);
  LOG("cartHigh8Kfitted=%d\n", cartHigh8Kfitted);
  
  // A few tries, not forever: a bad copy every time is no cart to boot (it hung the boot).
  if (cartLow8Kfitted && CACHE_CARTS) {
    int tries = 0;
    while (!copyROM(0x8000, romCartLow, 8192) && ++tries < 3) { }
    if (tries == 3) {
      bootImageFault("Cart ROM at $8000 never checked out: booting without it\n");
      cartLow8Kfitted = false;
    }
  }

  // Now determine the upper two bits of the value used to lookup the PLA table with the virtualPort being the lower three bits (total 5 bits/32 values).
  if (cartLow8Kfitted) {

    if (!kernalPresent) {
      // Ultimax mode
      exRomAndGameUpperBits = MODE_UMAX;
      if (CACHE_CARTS) { 
        while (!copyROM(0xE000, romCartHi, 8192)); 
      }
    } else if (cartHigh8Kfitted) {
      // 16KB Cart mode
      exRomAndGameUpperBits = MODE_16KCART;
      if (CACHE_CARTS) { 
        while (!copyROM(0xA000, romCartHi, 8192));
      }
    } else {
      // 8KB Cart mode with BASIC ROM.
      exRomAndGameUpperBits = MODE_8KCART;
      while (!copyROM(0xA000, romBASIC, 8192, OTHER_BASIC_CHECKSUMS));
    }
  } else {
    // No cart mode
    exRomAndGameUpperBits = MODE_NORMAL;
    while (!copyROM(0xA000, romBASIC, 8192, OTHER_BASIC_CHECKSUMS));
  }
  LOG("exRomAndGameUpperBits=0x%02x\n", exRomAndGameUpperBits);

  // Init PLA mode.
  pla = PLA[exRomAndGameUpperBits | (virtualPort[1] & 0x07)];
  LOG("Initial PLA setting: 0x%02x (DDR 0x00=0x%02x PORT 0x01=0x%02x)\n", pla, virtualPort[0], virtualPort[1]);
}

bool charROMValid() {
    return (charROM[0] == 0x3c) && (charROM[4095] == 0xf0);
}

void fetchCharROMFromRAM() {
    // Read CHAR ROM from RAM, we put the image there earlier with a Cart program.
    for (uint i = 0; i < sizeof(charROM); i++) {
      charROM[i] = readByte(0xD000 + i);      
    }

    if ((charROM[0] == 0x3c) && (charROM[4095] == 0xf0)) {
      LOG("Char ROM copied and seems to be valid.\n");
    } else {
      LOG("Char ROM not valid? 1st byte = %02x, last byte = %02x.\n", charROM[0], charROM[4095]);
    }
}

