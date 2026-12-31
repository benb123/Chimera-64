// SPDX-License-Identifier: GPL-3.0-or-later


#include <stdio.h>
#include "hardware/pio.h"

#include "reu.h"
#include "interface/busAccess.h"
#include "psram.h"
#include "pio_ba_monitor.pio.h"
#include "pico/multicore.h"
#include "../util/logging.h"

uint32_t REU_RAM_SIZE = 8 * 1024 * 1024; // TODO: Need to use the 2nd 8MB CS.

const uint8_t maxRegSpace = 32; // only 10 are used but simpler coding.
uint8_t reuRegister[maxRegSpace];
uint8_t workingREURegisters[maxRegSpace];


reuWriteFunction pReuWriteFunction;
reuReadReqFunction  pReuReadReqFunction;
reuReadResultFunction  pReuReadResultFunction;
reuIntTriggered  pReuIntTriggered;

volatile bool reuDMAActive = false;
extern volatile uint8_t reuPhase; // emulator.cpp (diagnosis)

uint32_t reuAddressMask = -1;

//#define VERIFY_WRITE_TO_REU
//#define VERIFY_WRITE_TO_C64

void setREURamSizeKB(uint16_t newSizeKB) {
    REU_RAM_SIZE = ((uint32_t)newSizeKB << 10);
    reuAddressMask = REU_RAM_SIZE - 1;
}

uint16_t getREURamSizeKB() {
    return REU_RAM_SIZE >> 10;
}

void reloadRegisters() {
    // Reset addresses and length working registers only.
    for (uint8_t i = REU_C64_START_LSB; i <= REU_XFER_LEN_MSB; i++) {
        workingREURegisters[i] = reuRegister[i];
    }
}

// REU memory: the PSRAM, memory mapped (psram.h).
inline uint8_t readPSRAM(uint32_t reuAddress) {
    return PSRAM[reuAddress];
}

inline void writePSRAM(uint32_t reuAddress, uint8_t val) {
    PSRAM[reuAddress] = val;
}

// The last byte of a C64->REU transfer is written to PSRAM later (at the start of the next transfer):
// writing it straight away (~0.4us) made the CPU miss the bus cycle right after every C64->REU DMA.
// Only DMA can see REU memory, so the delay is invisible.
static bool psramWritePending = false;
static uint32_t psramPendingAddr;
static uint8_t psramPendingVal;

// The last C64->REU byte's READ result, collected (in order) by the next readByteResult().
bool deferredReadPending = false;

void __not_in_flash_func(collectDeferredRead)() {
    deferredReadPending = false;
    psramPendingVal = pReuReadResultFunction();
    psramWritePending = true;
}

inline void flushPSRAMWrite() {
    if (deferredReadPending) collectDeferredRead(); // Defensive: the CPU always reads before the next DMA.
    if (psramWritePending) {
        psramWritePending = false;
        writePSRAM(psramPendingAddr, psramPendingVal);
    }
}

const char* modeName[] = { 
    "64->REU",
    "REU->64",
    "SWAP",
    "VERIFY"
};

inline uint32_t getREUAddress() {
    return (
       (workingREURegisters[REU_START_3MSB] << 16) | 
       (workingREURegisters[REU_START_MSB] << 8) | 
        workingREURegisters[REU_START_LSB]) & 
        (REU_RAM_SIZE - 1);
}

inline uint16_t getC64Address() {
    return (workingREURegisters[REU_C64_START_MSB] << 8) | workingREURegisters[REU_C64_START_LSB];
}

inline uint16_t getREUXferLength() {
    return (workingREURegisters[REU_XFER_LEN_MSB] << 8) | workingREURegisters[REU_XFER_LEN_LSB];
}

// DMA pacing is the PIO FIFO, like the CPU: one bus op per cycle in order.
//
// BA: the real REU pauses as soon as BA goes LOW, including the 3 notice cycles where the 6510 can
// still write. From the VICE reutiming2 reference data taken on a real C64 (e2-ref.bin): every badline
// pauses a C64->REU transfer for 43 cycles (40 VIC-II + 3 notice), not 40. Sprite DMA pauses fit too.
//  - READs: the PIO already holds them while BA is LOW (same as the 6510).
//  - WRITEs: the PIO does not hold them (the 6510 writes in the notice cycles), so each REU WRITE is
//    queued in the cycle it should happen in, only once BA is known to be HIGH in that cycle.
//
// When: the ba_monitor SM's nop [15] at BA_low (~225-425ns into PHI1) comes after it has sampled BA for
// this cycle, and a WRITE queued then still makes this cycle's IRQ_RW_BEGIN (~490ns). IRQ_VIC_3CYCLE is
// only set from the second BA LOW cycle (pio_ba_monitor.pio): the REU still writes in the first notice
// cycle, as VICE's does (a fetch pauses 1 cycle less than a stash per BA LOW period: tests/C64/timing/reuspr.s). The rd_wr SM must be idle at its PULL (previous op finished), or the WRITE
// would only happen next cycle.
// The BA monitor's PC register and its BA_low: pio0 SM1's ba_monitor, or pio1 SM0's ba_monitor_feed (the same
// timing) when the VIC feed has moved it there. Set by vicFeed.cpp (vicFeedBoot(), else ciaQuiesce()) and
// main_passive.cpp, not here: this file's code is pinned full (section_copy_to_ram_text.incl).
extern int bmPioOffsetSM0;
extern const volatile uint32_t* reuBaPcReg;
extern uint32_t reuBaKnownPC;

inline void __not_in_flash_func(writeInNextBAHighCycle)(uint16_t addr, uint8_t b) {
    const volatile uint32_t* const baPC = reuBaPcReg;
    const uint32_t baKnownPC = reuBaKnownPC;
    const uint idlePC = (uint)bmPioOffsetSM0;            // rd_wr .wrap_target: PULL
    while (true) {
        while (*baPC != baKnownPC);
        if (pio_sm_get_pc(emulatorPIO, sm) == idlePC && pio_sm_is_tx_fifo_empty(emulatorPIO, sm) &&
            !(emulatorPIO->irq & (1u << IRQ_VIC_3CYCLE))) {
            break;                                        // BA HIGH and the bus is ours this cycle.
        }
        while (*baPC == baKnownPC); // Try the next cycle.
    }
    pReuWriteFunction(addr, b);
}

// A deferred PSRAM write (see flushPSRAMWrite()) is still the newest value of that address.
inline uint8_t readPSRAMCurrent(uint32_t reuAddress) {
    return (psramWritePending && reuAddress == psramPendingAddr) ? psramPendingVal : readPSRAM(reuAddress);
}

// ---- DMA timing (printed on 't'). Two timer reads per transfer, nothing per byte. ----
// A real REU does 1 byte per cycle (2 for SWAP/VERIFY here): ~1015ns/byte PAL, plus VIC-II stalls
// (~40 cycles per badline, so up to ~25% more with the screen on).
// The end time is when the last WRITE was queued, so it can be up to 2 cycles early.
struct DMARecord { uint32_t len; uint32_t us; uint8_t mode; };
static DMARecord dmaLast[16];
static uint32_t dmaCount = 0, dmaBytes = 0, dmaUs = 0;
static DMARecord dmaWorst = {0, 0, 0};   // Worst ns/byte of transfers >= 16 bytes.

void printREUDMAStats() {
    printf("REU DMA: %lu transfers, %lu bytes, %lu us",
        (unsigned long)dmaCount, (unsigned long)dmaBytes, (unsigned long)dmaUs);
    if (dmaBytes) printf(" = %lu ns/byte", (unsigned long)((uint64_t)dmaUs * 1000 / dmaBytes));
    if (dmaWorst.len) {
        printf(", worst %s len %lu in %lu us = %lu ns/byte",
            modeName[dmaWorst.mode], (unsigned long)dmaWorst.len, (unsigned long)dmaWorst.us,
            (unsigned long)((uint64_t)dmaWorst.us * 1000 / dmaWorst.len));
    }
    printf("\nlast transfers (oldest first):\n");
    const uint32_t n = dmaCount < 16 ? dmaCount : 16;
    for (uint32_t i = dmaCount - n; i != dmaCount; i++) {
        const DMARecord& r = dmaLast[i & 15];
        printf("  %s len %lu %lu us\n", modeName[r.mode], (unsigned long)r.len, (unsigned long)r.us);
    }
    dmaBytes = 0; dmaUs = 0; dmaWorst = {0, 0, 0}; // dmaCount keeps counting (ring index).
}

// Block until complete to emulate the real device.
inline void __not_in_flash_func(commenceDMA)(bool ff00Write) {
    const uint32_t dmaStartUs = timer_hw->timerawl;
    const uint32_t dmaLen = getREUXferLength() ? getREUXferLength() : 0x10000;

    if (ff00Write) {        
        LOG_REU("REU FF00 WR\n");
    }

    // If the bus was already owned this returns false, we were in Accelerator mode basically.
#ifdef REU_SUPPORT_REAL6510
    bool revertToPassiveMode = ownBuses();
    if (revertToPassiveMode) {
        LOG_REU("Owned buses!\n");
    }
#endif
    reuDMAActive = true;
    reuPhase = 2;
    const bool autoload = ((workingREURegisters[REU_COMMAND] & (REU_CMD_EXEC | REU_CMD_AUTOLOAD)) == (REU_CMD_EXEC | REU_CMD_AUTOLOAD));

    const bool incC64Address = !(workingREURegisters[REU_ADDR_CTRL] & REU_ACTRL_FIXC64);
    const bool incREUAddress = !(workingREURegisters[REU_ADDR_CTRL] & REU_ACTRL_FIXREU);

    uint8_t mode = workingREURegisters[REU_COMMAND] & REU_CMD_VERIFY;

    bool fault = false;

    uint32_t reuAddress = getREUAddress();
    uint16_t c64Address = getC64Address();
    
    LOG_REU("REU Xfer %s REU Addr (%s) $%06x C64 Addr (%s) $%04x Len $%04x%s.",
         modeName[mode], 
        (incREUAddress ? "INC" : "FIX"), reuAddress, 
        (incC64Address ? "INC" : "FIX"), c64Address, 
        getREUXferLength(),
        (autoload ? " (AUTOL)" : "")
    );

    // C64->REU keeps one C64 READ queued ahead, so the bus has the next READ while the PSRAM write
    // for this byte is going on (otherwise each byte takes 2 cycles).
    if (mode == REU_CMD_64TOREU) {
        // First READ before the deferred PSRAM write, so the bus isn't kept waiting for it.
        pReuReadReqFunction(c64Address);
        flushPSRAMWrite();
    } else if (mode != REU_CMD_REUTO64) {
        flushPSRAMWrite();
    } else if (deferredReadPending) {
        // A 1 byte C64->REU whose byte is still on its way: collect it, so readPSRAMCurrent() below sees it.
        // At 1MHz the CPU's next opcode fetch has always collected it by now; in 65816 turbo the CPU runs from
        // our RAM without a bus read, and this REU->C64 read the old byte (17XX memtester: every bank failed).
        collectDeferredRead();
    } // REU->C64 flushes after its first WRITE is queued (readPSRAMCurrent() covers the pending byte).

    do {

        switch (mode) {

            case REU_CMD_64TOREU: {
                // This byte's READ is always queued already (before the loop, or by the previous byte).
                if (getREUXferLength() == 1) { // Last byte (length 0 means 64KB).
                    // Don't wait for it: return to the CPU now so its next bus op follows this READ
                    // directly, like the real REU. The next readByteResult() collects the byte and
                    // the PSRAM write is done at the start of the next DMA.
                    psramPendingAddr = reuAddress;
                    deferredReadPending = true;
                    break;
                }
                uint8_t b = pReuReadResultFunction();
                LOG_R_DMA_REU(c64Address, b);

                // Queue the next byte's READ before the PSRAM write.
                pReuReadReqFunction((uint16_t)((incC64Address ? getC64Address() + 1 : getC64Address()) & reuAddressMask));

                writePSRAM(reuAddress, b);
#ifdef VERIFY_WRITE_TO_REU
                uint8_t readBack = readPSRAM(reuAddress);
                if (b != readBack) {
                    LOG_REU("BAD WRITE in REU at %06x. %02x not expected %02x\n", reuAddress, readBack, b);
                }
#endif                
                break;
            }
            case REU_CMD_REUTO64: {
                uint8_t b = readPSRAMCurrent(reuAddress);
                LOG_W_DMA_REU(c64Address, b);
                writeInNextBAHighCycle(c64Address, b);
                flushPSRAMWrite(); // Only does something on the first byte, with the WRITE already queued.

#ifdef VERIFY_WRITE_TO_C64
                pReuReadReqFunction(c64Address);
                uint8_t readBack = pReuReadResultFunction();
                if (b != readBack) {
                    LOG_REU("BAD WRITE to C64 at %06x. %02x not expected %02x\n", reuAddress, readBack, b);
                }
#endif                

                break;
            }
            case REU_CMD_SWAP: {
                // 2 cycles per byte, like the real REU: READ then WRITE (both paused while BA is LOW).
                pReuReadReqFunction(c64Address);
                uint8_t b = readPSRAM(reuAddress);  // While the READ is on the bus.

                // The READ's result arrives just after the cycle it happened in, so the WRITE can
                // normally go in the next cycle (if BA is HIGH).
                uint8_t c = pReuReadResultFunction();
                LOG_R_DMA_REU(c64Address, c)

                LOG_W_DMA_REU(c64Address, b);
                writeInNextBAHighCycle(c64Address, b);

                writePSRAM(reuAddress, c);          // While the WRITE is on the bus.
                break;
            }
            case REU_CMD_VERIFY: {
                // Read PSRAM while the C64 READ is on the bus, so nothing is left to do after the READ
                // completes (doing it after made the next READ, or the CPU after the last byte, miss a cycle).
                pReuReadReqFunction(c64Address);
                uint8_t pb = readPSRAM(reuAddress);
                uint8_t b = pReuReadResultFunction();
                LOG_R_DMA_REU(c64Address, b);

                if (pb != b) {
                    fault = true;
                                        
                    // Noticed this comment in VICE.
                    // "weird behaviour of the 17xx: If the last or next-to-last byte
                    // failed, the "end of block transfer" bit is set, too (cf. below),
                    // and the reported length is 1"

                    if (workingREURegisters[REU_XFER_LEN_MSB] == 0 && (workingREURegisters[REU_XFER_LEN_LSB] <= 1) ) {
                        workingREURegisters[REU_XFER_LEN_LSB] = 2; // will be decremented by 1 below prior to break on fault.

                        workingREURegisters[REU_STATUS] |= REU_STAT_END;
                    }                    

                    // Flag faulted (VERIFY)
                    workingREURegisters[REU_STATUS] |= REU_STAT_FAULT;
                    LOG_REU(" FAULTED! %02x. %02x != %02x C64 @ REU %06x, C64 %04x\n", workingREURegisters[REU_STATUS], pb, b, reuAddress, c64Address);
                }
                break;
            }
        }

        if (incREUAddress) {
            // Increment 19-bit (or 24 bit even) REU address
            if (++workingREURegisters[REU_START_LSB] == 0x00) {
                if (++workingREURegisters[REU_START_MSB] == 0x00) {
                    workingREURegisters[REU_START_3MSB]++;
                }
            }
        }

        if (incC64Address) {
            // Increment16-bit  C64 address
            if (++workingREURegisters[REU_C64_START_LSB] == 0x00) {
                workingREURegisters[REU_C64_START_MSB]++;
            }            
        }

        // Decrement transfer size
        if (--workingREURegisters[REU_XFER_LEN_LSB] == 0xFF) {
            workingREURegisters[REU_XFER_LEN_MSB]--;
        }

        // On verify error, the regs are allowed to increment by one apparently.
        if (fault) {
            break;
        }

        reuAddress = getREUAddress() & reuAddressMask;
        c64Address = getC64Address() & reuAddressMask;

    } while ((workingREURegisters[REU_XFER_LEN_LSB] > 0x00) || (workingREURegisters[REU_XFER_LEN_MSB] > 0x00));

    if (mode == REU_CMD_VERIFY) {
        if (!fault && workingREURegisters[REU_XFER_LEN_LSB] == 0) {
            // Verify ops need to end with a length == 1 if successful.
            workingREURegisters[REU_XFER_LEN_LSB]++;
            workingREURegisters[REU_STATUS] |= REU_STAT_END;
            LOG_REU("OK %02x.\n", workingREURegisters[REU_STATUS]);
        }

    } else {
        // Flag completed for no VERIFY op.

        workingREURegisters[REU_STATUS] |= REU_STAT_END;
        LOG_REU("OK %02x.\n", workingREURegisters[REU_STATUS]);
    }
    
    uint8_t intMask = workingREURegisters[REU_INT_MASK];
    if ((intMask & REU_INT_ENABLE) && (intMask & (REU_INT_VERIFY | REU_INT_ENDBLOCK) & workingREURegisters[REU_STATUS])) {
        workingREURegisters[REU_STATUS] |= REU_STAT_INT;
        LOG_REU("INT %02x.\n", workingREURegisters[REU_STATUS]);
        pReuIntTriggered(true);
    }

    workingREURegisters[REU_COMMAND] = (workingREURegisters[REU_COMMAND] & (~REU_CMD_EXEC)) | // Clear REU_CMD_EXEC 
        REU_CMD_FF00; // Reset to FF00 WRITE disabled (i.e. bit set) for next time.

    if (autoload) {
        // From last set registers.        
        reloadRegisters();
    }

#ifdef REU_SUPPORT_REAL6510
    if (revertToPassiveMode) {
        if (deferredReadPending) collectDeferredRead(); // Before the PIO is stopped.
        // Back to passive REU mode. Accelerator mode always owns the buses.
        // There can only be one WRITE remaining and only for REU_CMD_REUTO64 mode,
        // in which case PHI2 HIGH cycle is active.
        freeBuses(true);
        LOG_REU("Buses freed.\n");
    }
#endif
    reuDMAActive = false;

    const uint32_t us = timer_hw->timerawl - dmaStartUs;
    const uint8_t dmaMode = workingREURegisters[REU_COMMAND] & REU_CMD_VERIFY;
    dmaLast[dmaCount & 15] = { dmaLen, us, dmaMode };
    dmaCount++;
    dmaBytes += dmaLen;
    dmaUs += us;
    if (dmaLen >= 16 && (uint64_t)us * dmaWorst.len >= (uint64_t)dmaWorst.us * dmaLen) {
        dmaWorst = { dmaLen, us, dmaMode };
    }
}

bool reuFF00Decode() {    

/* TODO:
    If you like obfuscated code, here's a nice trick to use with FF00 decode: Start the transfer with a 
    read-modify-write instruction, like “inc $ff00”. As you should know, RMW instructions in NMOS 65xx 
    series microprocessors first write unmodified data, then modified. So, an RMW instruction does two 
    writes, and the REU will start the transfer already on the first write. It asserts the DMA signal, 
    thus tri-stating the processor's address and data bus and the R/-W signal. As you should also know, 
    NMOS processors don't stop during writes. So, the processor will try to write the modified data back
    to $FF00, but it can't, as its bus is disabled. So, the $FF00 data will effectively remain the same.
*/

    // NOTE if REU_CMD_FF00 is set, FF00 mode is disabled.
    if ((workingREURegisters[REU_COMMAND] & (REU_CMD_EXEC | REU_CMD_FF00)) == REU_CMD_EXEC) {
        LOG_REU("reuFF00Decode!");
        commenceDMA(true);
        return true;
    } else {
        return false;
    }
}

// Just change the callbacks functions when moving from passive to accerator modes.
void initREUTransition(reuWriteFunction fnWrite, reuReadReqFunction fnRead, reuIntTriggered fnInt) {
    pReuWriteFunction = fnWrite;
    pReuReadReqFunction = fnRead;
    pReuIntTriggered = fnInt;
}

// Every 32 bit word of the REU's memory written with its address bytes, then read back.
static bool __not_in_flash_func(testPSRAM)() {
    volatile uint32_t* const w = (volatile uint32_t*)PSRAM;
    const uint32_t words = REU_RAM_SIZE / 4;
    for (uint32_t i = 0; i < words; i++) w[i] = i * 0x04040404u + 0x00010203u;
    int errors = 0;
    for (uint32_t i = 0; i < words && errors < 10; i++) {
        const uint32_t expected = i * 0x04040404u + 0x00010203u;
        if (w[i] != expected) {
            LOG("PSRAM failure at %06lx: %08lx, not %08lx\n", (unsigned long)(i * 4), (unsigned long)w[i],
                (unsigned long)expected);
            errors++;
        }
    }
    return errors == 0;
}

// Power-on register state (also the REU's response to the C64's RESET line). Clears a pending interrupt.
void resetREURegisters() {
    reuRegister[REU_STATUS]  = workingREURegisters[REU_STATUS]  = REU_STAT_SIZE; // No bits set except Size for >= 512KB cart.
    reuRegister[REU_COMMAND] = workingREURegisters[REU_COMMAND] = REU_CMD_FF00; // Bit 4: DISABLE FF00 decode

    reuRegister[REU_C64_START_LSB]  = 0x00;
    reuRegister[REU_C64_START_MSB]  = 0x00;

    reuRegister[REU_START_LSB]   = 0x00;
    reuRegister[REU_START_MSB]   = 0x00;
    reuRegister[REU_START_3MSB]  = (~(REU_RAM_SIZE - 1)) >> 16;

    // 65535 bytes size, 0 would be 64KB
    reuRegister[REU_XFER_LEN_LSB]  = 0xff;
    reuRegister[REU_XFER_LEN_MSB]  = 0xff;

    reuRegister[REU_INT_MASK]  = workingREURegisters[REU_INT_MASK]  = REU_INT_RESERVED;   // No interrupts enabled.
    reuRegister[REU_ADDR_CTRL] = workingREURegisters[REU_ADDR_CTRL] = (REU_ACTRL_INCBOTH | REU_ACTRL_RESERVED);

    // The workingREURegisters not set above are reset here. 
    reloadRegisters();
    if (pReuIntTriggered) pReuIntTriggered(false);
}

bool initREU(reuWriteFunction fnWrite, reuReadReqFunction fnRead, reuReadResultFunction fnResult, reuIntTriggered fnInt) {

    pReuWriteFunction = fnWrite;
    pReuReadReqFunction = fnRead;
    pReuReadResultFunction = fnResult;
    pReuIntTriggered = fnInt;

    resetREURegisters();

    const uint32_t size = psramInit();
    if (REU_RAM_SIZE > size) {
        LOG("REU: %luKB asked for, the PSRAM has %luKB\n", (unsigned long)(REU_RAM_SIZE >> 10), (unsigned long)(size >> 10));
        if (!size) return false;
        setREURamSizeKB(size >> 10);
        resetREURegisters();
    }
    if (!testPSRAM()) return false;
    LOG("PSRAM tested OK (%luKB for the REU).\n", (unsigned long)(REU_RAM_SIZE >> 10));
    return true;
}

// Called after the Byte has been returned to the C64.
// Assuming decoded to $DFxx range. Repeats at $DF20, $DF40 etc.
void postReadREURegister(uint8_t addr) {
    uint8_t a = addr & 0b00011111;
    if (a == REU_STATUS) {
        // Clear status on read. 
        workingREURegisters[REU_STATUS] &= REU_INT_RESERVED;

        // This should also disable the interrupt from firing again...
        pReuIntTriggered(false);
    }
}

uint8_t readREURegister(uint8_t addr) {
    uint8_t val = preReadREURegister(addr);
    postReadREURegister(addr);
    return val;
}

// Assuming decoded to $DFxx range.
bool writeREURegister(uint8_t addr, uint8_t b) {
    // Status register 0 is Read only so we leave it as the default.
    uint8_t a = addr & 0b00011111;

    if (a == REU_STATUS) { // Read only reg.
        return false;
    }

    workingREURegisters[a] = b;
    uint8_t fixedReg = b;
    bool txDone = false;
    switch (a) {
        case REU_COMMAND:
            if ((workingREURegisters[REU_COMMAND] & (REU_CMD_EXEC | REU_CMD_FF00)) == (REU_CMD_EXEC | REU_CMD_FF00)) {
                commenceDMA(false);
                fixedReg = workingREURegisters[a] & ~REU_CMD_RESERVED; // reload, reserved bits to 0.
                txDone = true;
            }
            break;
        case REU_INT_MASK:
            fixedReg |= REU_INT_RESERVED; // Lower 5 bits always 1
            break;
        case REU_ADDR_CTRL:
            fixedReg |= REU_ACTRL_RESERVED; // Lower 6 bits always 1
            break;
    }

    workingREURegisters[a] = fixedReg; // no range checking required [0..31]    
    reuRegister[a] = fixedReg; // no range checking required [0..31]    
    return txDone;
}
