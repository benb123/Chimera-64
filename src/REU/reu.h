// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef _REU_H
#define _REU_H

#include <ctype.h>
#include <stdint.h>

const uint16_t REU_BASE = 0xDF00; // 57088

// i.e. passive mode: a DMA takes the bus from the real 6510 (ownBuses()) and gives it back. In the active
// modes the bus is always owned and ownBuses() just returns false.
#define REU_SUPPORT_REAL6510

//#define ENABLE_REU_LOG

#ifdef ENABLE_REU_LOG
  #define LOG_REU(...)  LOG(__VA_ARGS__)
  #define LOG_W_DMA_REU(a, v) //LOG("W%04x>%02x", a, v);
  #define LOG_R_DMA_REU(a, v) //LOG("R%04x<%02x", a, v);
#else
  #define LOG_REU(...)
  #define LOG_W_DMA_REU(a, v) // No LOG_W_DMA_REU
  #define LOG_R_DMA_REU(a, v) // No LOG_R_DMA_REU
#endif

// Docs kindly offered from https://codebase64.org/doku.php?id=base:reu_registers

/*
The defaults on startup - see initREU()

Reg	Value	Meaning
0	$00	Status Register
		 No bits set except Size if >512KB REU
1	$10	Command Register
		 Bit 4: disable FF00 decode
2	$00	C64 start address, LSB
3	$00	C64 start address, MSB
4	$00	REU start address, LSB
5	$00	REU start address, more SB
6	$80	REU start address, MSB (default is 80 for 8MB or F8 for 512KB for example).
7	$ff	Transfer length, LSB ($ffff=65535 bytes)
8	$ff	Transfer length, MSB
9	$1f	Interrupt Mask Register
		 No interrupts enabled.
A	$3f	Address Control Register
		 Increment both addresses
*/


/*
	7	Interrupt Pending (1=interrupt waiting to be serviced)
	6	End of Block (1=transfer complete)
	5	Fault (1=block verify error)
	4	Size (tells if a jumper is cut in the REU)
	3-0	Version number (0 on the REU I tested)
	Note: Bits 7-5 are cleared when this register is read.
*/
const uint8_t REU_STATUS  = 0x0; // Read only

const uint8_t REU_STAT_INT     = 0b10000000;
const uint8_t REU_STAT_END     = 0b01000000;
const uint8_t REU_STAT_FAULT   = 0b00100000;
const uint8_t REU_STAT_SIZE    = 0b00010000;

/*
	7	Execute (1=initiate transfer per current config)
	6	reserved (returns 0 upon reading)
	5	Load (1=enable AUTOLOAD option)
	4	FF00 (1=disable FF00 decode)
	3-2	reserved (0 upon reading)
	1-0	Transfer type:	00=C64 > REU
				01=REU > C64
				10=swap
				11=verify
*/
const uint8_t REU_COMMAND = 0x1;

const uint8_t REU_CMD_EXEC     = 0b10000000;
const uint8_t REU_CMD_AUTOLOAD = 0b00100000;
const uint8_t REU_CMD_FF00     = 0b00010000;
const uint8_t REU_CMD_64TOREU  = 0b00000000;
const uint8_t REU_CMD_REUTO64  = 0b00000001;
const uint8_t REU_CMD_SWAP     = 0b00000010;
const uint8_t REU_CMD_VERIFY   = 0b00000011;
const uint8_t REU_CMD_RESERVED = 0b01001100; // Make these bits zero on store.

const uint8_t REU_C64_START_LSB = 0x2;
const uint8_t REU_C64_START_MSB = 0x3;

// i.e. 19 bits or 512KB by default. 
const uint8_t REU_START_LSB = 0x4;
const uint8_t REU_START_MSB = 0x5;
const uint8_t REU_START_3MSB = 0x6; // Up to 16MB if entire 8 bits used.

// i.e. 0-64KB
const uint8_t REU_XFER_LEN_LSB = 0x7;
const uint8_t REU_XFER_LEN_MSB = 0x8;

/*
	7	Interrupt enable (1=interrupts enabled)
	6	End of Block mask (1=interrupt on end of block)
	5	Verify error (1=interrupt on verify error)
	4-0	unused (1 upon reading)
*/
const uint8_t REU_INT_MASK = 0x9;

const uint8_t REU_INT_ENABLE   = 0b10000000;
const uint8_t REU_INT_ENDBLOCK = 0b01000000;
const uint8_t REU_INT_VERIFY   = 0b00100000;
const uint8_t REU_INT_RESERVED = 0b00011111;

/*
	7-6	Address Control Register
		00=increment both addresses
		01=fix expansion address
		10=fix C64 address
		11=fix both addresses
	5-0	unused (1 upon reading)
*/
const uint8_t REU_ADDR_CTRL = 0x0A;

const uint8_t REU_ACTRL_FIXC64   = 0b10000000;
const uint8_t REU_ACTRL_FIXREU   = 0b01000000;
const uint8_t REU_ACTRL_INCBOTH  = 0b00000000;
const uint8_t REU_ACTRL_RESERVED = 0b00111111;


// API 

// These must be defined e.g. for Accelerator mode they will be the optimised/mirrored versions.
// For the REU native mode, they will simply be readByte and writeByte wrappers.
typedef void    (*reuWriteFunction)(uint16_t addr, uint8_t val);
typedef void    (*reuReadReqFunction)(uint16_t addr); // async request
typedef uint8_t (*reuReadResultFunction)(); // async result
typedef void    (*reuIntTriggered)(bool setOrClear);

extern void initREUTransition(reuWriteFunction fnWrite, reuReadReqFunction fnRead, reuIntTriggered fnInt);
extern void printREUDMAStats();
extern void resetREURegisters(); // power-on state, as on the C64's RESET line (clears a pending IRQ)
extern bool initREU(reuWriteFunction fnWrite, reuReadReqFunction fnRead, reuReadResultFunction fnResult, reuIntTriggered fnInt);
extern void postReadREURegister(uint8_t addr);
extern bool reuFF00Decode(); // return true if DMA occurred.
extern volatile bool reuDMAActive; // True when DMA is active.

extern void setREURamSizeKB(uint16_t newSizeKB);
extern uint16_t getREURamSizeKB();

// These versions combine the pre and post method equivs where we are running the emulator so have time!
extern uint8_t readREURegister(uint8_t addr);
extern bool writeREURegister(uint8_t addr, uint8_t b); // return true if DMA occurred.


extern uint8_t workingREURegisters[];

// Assuming decoded to $DFxx range. Repeats at $DF20, $DF40 etc.
// Minimal to be called during the critical section on the byte READ operation!
inline uint8_t preReadREURegister(uint8_t addr) {
    uint8_t a = addr & 0b00011111;
    if (a > REU_ADDR_CTRL) {
		// Always return this if outside of actual reg range.
        return 0xFF;
    }
    return workingREURegisters[a];
}

#endif