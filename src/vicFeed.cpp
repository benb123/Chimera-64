// SPDX-License-Identifier: GPL-3.0-or-later
// The Ultimax feed: loading its PIO programs (pio_vic_feed.pio) at boot, and turning it on and off. See vicFeed.h.
//
// Runs from flash (ld/section_copy_to_ram_rodata.incl), built with -mlong-calls (CMakeLists.txt): only after
// romFlashSafeTiming() (settingsLoad() has run), never while the flash is written. Its variables are LATE
// (.late_bss, after all the others): this file growing moves none of the SRAM code or data.
//
// The two layouts (pio0 GPIO base 16, pio1 base 0):
//   normal  pio0: SM0 rd_wr_byte_async, SM1 ba_monitor.          pio1: free.      ADDR_DIR: SIO (follows _DMA)
//   feed    pio0: SM0 rd_wr_byte_async, SM1 vic_feed_table (off until !feed).
//           pio1: SM0 ba_monitor_feed (pio0's flags), SM1 addr_dir.               ADDR_DIR: pio1
//
// The byte for each fetch comes from feedTable[A0-A11] (4KB, 4KB aligned): vic_feed_table pushes the table's
// address; DMA channel A writes it to channel B's read address (triggering it), B copies the byte into byte 0
// of feedWord (0x0000FFbb), and B's chain starts C, which copies feedWord into vic_feed_table's TX FIFO. A runs
// for good (endless count), paced by the RX FIFO's DREQ. !feed XX fills the table with one byte.
// All four run off clock dividers restarted together, so they stay in lockstep; vic_feed can then be stopped
// and started on its own (the dividers keep running while a state machine is disabled).

#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/structs/sio.h"
#include "hardware/uart.h"
#include "pico/stdio_uart.h"
#include "pico/stdio/driver.h"
#include "interface/busAccess.h"
#include "resources.h"
#include "settings.h"
#include "vicFeed.h"
#include "pio_ba_monitor.pio.h"
#include "pio_vic_feed.pio.h"
#include "w80font.h"

#define LATE(name) __attribute__((section(".late_bss." #name))) name
// Turbo with the 80 column screen: core 0 comes to the line jobs at its batch ends (run6510Turbo()), so its batches
// end by the trigger (cycle 40) meanwhile: each is the cycles to it times w80TurboRate (6502/m65jit.cpp's
// JIT_W80_BUDGET(); the interpreter's, not the JIT's: its translations take up to ~100us). What makes code
// slower than the rate, stores and I/O reads waiting for the bus, does the line's job itself when it's due (turbo.h:
// turboLineJob()). (Was 3, for the slowest code: ~19 batches a line, 21MHz at 64MHz.) The throttle's wait ends for the trigger too (turbo.h). 0: the usual batches.
// (First in the file: the linker puts its LATE variables in reverse order, so these go after all the others and move
// none of them.)
#ifndef W80_TURBO_RATE
#define W80_TURBO_RATE 16u
#endif
#define W80_COPPER_RATE 3u                    // with a copper list (w80TurboCheck())
volatile uint32_t LATE(w80TurboRate);
static bool LATE(w80Held);                    // the speed held at 1MHz for the display's start (w80SpeedHold())
// At 1MHz the line's cycle exact writes are a plan (w80Boundary()) the 1MHz core queues itself (emulator6510.cpp:
// w80PlanRun()): from its first cycle on, consecutive, bus words. Core 0 only. N: words left (0: none).
uint8_t LATE(w80PlanN);
uint8_t LATE(w80PlanCyc);
uint32_t LATE(w80PlanUs);                     // when it was made: older than a line, it is dropped (too late)
uint32_t LATE(w80PlanOp)[3];
static bool LATE(w80Mono);                    // !w80 colour off (settings.col80Colour 0, the default): white text
// The options menu's default colours (settings.col80Ink/Paper/Frame, bit 7: chosen): the text with !w80 colour off
// (white), the background (black: R26 at start; another: the colour cells), the top and bottom border (or BASIC's).
static inline uint8_t w80InkDef() { return (settings.col80Ink & 0x80u) ? (uint8_t)(settings.col80Ink & 0x0Fu) : 1u; }
static inline uint8_t w80PaperDef() { return (settings.col80Paper & 0x80u) ? (uint8_t)(settings.col80Paper & 0x0Fu) : 0u; }
static inline bool w80OwnFrame() { return settings.col80Border || (settings.col80Frame & 0x80u); }
static uint32_t LATE(w80RowColUs);            // when the rows' colours were last worked out
uint8_t LATE(w80Plan2Cyc);                    // then this word in this cycle (the next line's), if Op2 isn't 0
uint32_t LATE(w80Plan2Op);
uint32_t LATE(w80Plan2Op2);                   // (and this one in the next cycle, if not 0)
// Then (Op3 not 0) these two, $D016's, in cycle 56 of the line after (a badline: the CPU held from cycle 12 to 54, its
// own trigger's job too late for them), planned a line ahead. Bad: the plan now is that one (w80PlanRun() waits for it).
uint32_t LATE(w80Plan3Op)[2];
uint8_t LATE(w80PlanBad);
// The REU's DMA writes wait for the BA monitor's BA_low (REU/reu.cpp): its PC register and that address. pio1 SM0's
// ba_monitor_feed with the feed loaded (vicFeedBoot()), else pio0 SM1's ba_monitor (ciaQuiesce(), main_passive.cpp).
const volatile uint32_t* LATE(reuBaPcReg);
uint32_t LATE(reuBaKnownPC);
// The KERNAL patched or put back (edPatch(), edHookSet()): the 6510's JIT drops its translations (m65jit.cpp).
volatile bool LATE(jitRomChanged);
// The 80 column mode at boot (settings.col80): from the first CINT (the KERNAL's reset, or a cartridge's own), so
// BASIC's banner, and a cartridge asking SCREEN after its CINT, see 80 columns (w80BootArm(), w80BootCintNow()).
static uint8_t LATE(w80SpSeen)[6];            // core 0's frame job: sprites 0, 5, 6, 7's enable and Y expand bits,
static uint8_t LATE(w80SpBuilt)[6];           // their Ys (0 if off); core 1: what the stream was built for
static uint8_t LATE(w80ProgSp)[6];            // a program's sprites 0, 5, 6, 7 in 80 columns: W80_SP_REGS' bits
static uint32_t LATE(w80HealUs);              // w80HealCheck(): its window's start,
static uint32_t LATE(w80HealBad);             // the bad line jobs then,
static uint32_t LATE(w80Heals);               // and how many times it restarted the display
static bool LATE(w80BootCint);                // armed: CINT's VIC set up ($E518) patched to tell the board
static uint8_t LATE(w80BootSave)[3];          // $E518's bytes
// ESC X (the C128's): the 40 and 80 column screens swapped, each with its own text and cursor. edArmed: CHROUT's hook
// in (both screens); ed80: the 80's editor patched in (core 0 swaps it in the hook; core 1 then follows with the
// display). ed40: the 40 column editor's zero page while the 80's is in use; ed80Pos: the 80's cursor meanwhile.
static volatile bool LATE(edArmed);          // (core 0 writes it, core 1 reads it)
static volatile bool LATE(ed80);
static bool LATE(edEsc);                      // the last character was ESC ($1B)
static uint8_t LATE(ed40)[33];
static uint8_t LATE(ed80Pos)[2];              // column, row
static uint8_t LATE(edHookSave)[5];          // ED_HOOK's bytes, ED_ESCKEY's
static volatile uint32_t LATE(w80Paused);     // line jobs left out: the CPU in the serial bus's code (JiffyDOS)
static volatile bool LATE(w80Fresh);          // the display kept off (line 49) until the stream's first restart
static volatile bool LATE(w80Quiet);          // core 1: the line trigger stopped, the screen blank (the serial bus)
static uint32_t LATE(w80SerialUs);            // core 1: when the CPU was last seen in the serial bus's code
static volatile uint32_t LATE(w80Quiets);     // how many times
// !w80 on's VDC (C128 8563 registers at $D600/$D601, its RAM, 4KB of it, in cartSram) and the KERNAL's screen editor
// done by the board (its port at $D6F9-$D6FC). vdcOn: emulator.cpp sends $D6xx here (d6Read, d6Write).
static bool LATE(vdcOn);
uint8_t (*LATE(d6Read))(uint16_t addr);       // vicFeed.h: vdcRead/vdcWrite while vdcOn, else null
void (*LATE(d6Write))(uint16_t addr, uint8_t v);
uint8_t LATE(ioWriteOr)[16];                  // vicFeed.h: emulator.cpp's I/O writes, address | this by page
static uint8_t LATE(vdcSel);                  // the register $D600 selected
static uint8_t LATE(vdcReg)[40];              // R0-R36 (R18/R19: the update address); R39 the board's: bit 0 ASCII, 1 border, 2 colours, 3 cells
static bool LATE(edCase);                     // the lower/upper case set (CHR$(14), $D018 bit 1, SHIFT + C=)
static bool LATE(edKernal);                   // the KERNAL's screen editor is patched to the board's
static uint8_t LATE(edPos);                   // the line RETURN gave to CHRIN: the next column, the end, the row
static uint8_t LATE(edEnd);
static uint8_t LATE(edRow);
static uint8_t LATE(edSave)[36];              // the KERNAL's bytes under the patches
static uint8_t LATE(w80Look);                 // what the screen was drawn with: case set, R24's reverse
static uint8_t LATE(w80D018);                 // !w80: $D018 as it was (the mode puts the screen at $3000, fed)
// !wide's (first: the linker puts this file's LATE variables in reverse order, so these go after all the others and
// move none of them; copperOn is read by SRAM code).
// !w80 on: the 80 column mode with the CPU running (see w80Boundary()).
static volatile bool LATE(w80On);
static bool LATE(w80LineLoaded);              // vic_line on pio2 SM2 (the cycle 40 trigger), DMA 8 and 9
static uint LATE(w80LineOffset);
static uint8_t LATE(w80One);                  // 1: DMA 9 copies it to the boundary check
static uint32_t LATE(w80Sink);
static uint16_t LATE(w80Line);                // core 0: the raster line of the last trigger
static uint32_t LATE(w80LastUs);              // core 0: when it came
static bool LATE(w80Known);                   // core 0: w80Line is right (else $D012 is read at the next)
static volatile uint8_t LATE(w80SetupReq);    // core 0: 1 set the VIC up, 2 put it back, 3 again, 4 the hook out, 5 back (ESC X)
static volatile uint32_t LATE(w80Jobs);
static volatile uint32_t LATE(w80Late);       // jobs core 0 never took before the next was due
volatile uint32_t LATE(w80TooLate);           // jobs core 0 took too late for their line (skipped)
static volatile uint32_t LATE(w80Resyncs);
static uint8_t LATE(w80B20);                  // what the VIC had: put back by w80Restore()
static uint8_t LATE(w80B21);
static uint8_t LATE(w80D011);
static uint8_t LATE(w80D016);
// The display state's paper ($D021 in lines 51-250): R26's bits 0-3 (a C64 colour, as the attributes' are), the
// menu's (black) with !w80 colour off. The border with R39 bit 1 (the C64's own $D020): the menu's colour, or the
// one it had before the 80 columns.
static inline uint8_t w80Paper() { return w80Mono ? w80PaperDef() : (uint8_t)(vdcReg[26] & 0x0Fu); }
static inline uint8_t w80OwnBorder() { return (settings.col80Frame & 0x80u) ? (uint8_t)(settings.col80Frame & 0x0Fu) : (uint8_t)(w80B20 & 0x0Fu); }
static uint16_t LATE(w80ScanPos);             // core 1: where the text's scan for changes is
static volatile uint16_t LATE(w80QHead);      // the sprite image writes' queue: core 1 adds at the head,
static volatile uint16_t LATE(w80QTail);      //   core 0 writes them from the tail (line 262's job)
static volatile uint32_t LATE(w80Renders);    // characters drawn again
static volatile uint32_t LATE(w80QWrites);    // sprite image bytes written
static volatile uint32_t LATE(w80Lines);      // !w80 test: raster lines to go (core 0's held job; 0: none)
static volatile uint32_t LATE(w80Missed);     // lines whose raster read wasn't the one expected
static volatile uint32_t LATE(w80Restarts);
static volatile uint8_t LATE(w80Flags);       // 1: the side sprites, 2: the side borders opened, 4: sprites coloured, 8: probe
static bool LATE(wideOn);
static uint LATE(wideNext);                 // the next row to copy (1-25: 25 is the next frame's row 0)
static volatile uint32_t LATE(wideCopies);
static bool LATE(cycleLoaded);              // vic_cycle on pio2 SM1, DMA channel 10 copying its count
static uint LATE(cycleOffset);
volatile uint32_t LATE(vicCycleWord);         // 63 - the cycle in the raster line (DMA'd from vic_cycle)
static volatile uint32_t LATE(barsLines);     // core 0's !bars test: raster lines to go (0: none)
static volatile uint8_t LATE(barsA);
static volatile uint8_t LATE(barsB);
static volatile uint8_t LATE(barsColour);
static volatile uint16_t LATE(barsAddr);      // $D020 (!bars) or $D016 (!sides: barsColour then the restore value)
static volatile uint8_t LATE(barsValB);
static volatile uint8_t LATE(watTarget);      // !wat: the cycle aimed at (0: none); watSeen: when each write went out
static uint8_t LATE(watSeen)[64];
static volatile uint16_t LATE(copperFillAddr);           // core 0: I/O to fill with one byte, untimed, not read
static volatile uint16_t LATE(copperFillLen);            //   back (colour RAM's top 4 bits aren't there); 0: none
static volatile uint8_t LATE(copperFillVal);

extern int bmPioOffsetSM0, bmPioOffsetSM1;  // busAccess.cpp: rd_wr_byte_async (its PULL, the wrap target, is at 0), ba_monitor
extern bool REU_ENABLED;                    // main_active.cpp

static const uint FEED_SM = 1;              // pio0 (ba_monitor's in the normal layout)
static const uint P1_BA_SM = 0, P1_DIR_SM = 1;
static const PIO feedPIO1 = pio1;

// vic_feed_table's table_no_feed: tail: [10] address pins out and data pins in (transceivers off), [11] IOD_DIR
// HIGH. [8] puts the byte out: its delay is the !feedhold count ([9] drives it one more cycle).
static_assert(sizeof vic_feed_table_program_instructions / sizeof vic_feed_table_program_instructions[0] == 12,
              "vic_feed_table changed: check VF_NO_FEED and VF_DRIVE");
static const uint VF_NO_FEED = 10;
static const uint VF_DRIVE = 8;             // out pins, 8 side 0 [3]
static const uint VF_DRIVE_DELAY = 3;

// The look-up's DMA channels: fixed, the top three (nothing else in the firmware uses DMA; dma.c's claim code
// isn't linked in, and pulling it in would grow the SRAM code). vicFeedBoot() checks they are idle.
static const uint DMA_A = 13, DMA_B = 14, DMA_C = 15;
// The border text's stream (vic_idle_watch on pio2): D takes its push, E copies the stream's next byte into
// feedTable[0xFFF]. They chain to each other: E's read address carries on from one byte to the next.
static const uint DMA_D = 11, DMA_E = 12, DMA_F = 7, DMA_G = 6;
static const PIO idlePIO = pio2;
static const uint IDLE_SM = 0;

static bool LATE(feedLoaded);
static bool LATE(feedOn);
static int LATE(feedSource);                // -1: one byte (feedByte), -2: the border text, else the C64 address the table came from
static uint8_t LATE(feedByte);
static uint LATE(feedOffset);               // vic_feed_table in pio0
static uint LATE(baOffset1);
static uint LATE(dirOffset1);
static uint8_t LATE(holdPatched);           // 0: as loaded; else the !feedhold delay + 1
static bool LATE(idleLoaded);               // vic_idle_watch on pio2, DMA D and E
static uint LATE(idleOffset);
static volatile uint32_t LATE(idleSink);    // DMA D's pushes go here
// Not zeroed at boot (ld: .late_aligned): filled by !feed before the feed starts.
static uint8_t __attribute__((section(".late_aligned.feedTable"), aligned(4096))) feedTable[4096];
static volatile uint32_t LATE(feedWord);    // 0x0000FFbb: DMA B writes bb, C copies it to the TX FIFO

static inline uint32_t smEnableBits(uint mask) { return (mask << PIO_CTRL_SM_ENABLE_LSB) & PIO_CTRL_SM_ENABLE_BITS; }

// The start of the C64's half (PHI2 HIGH): vic_feed has finished the VIC's half by then (~475ns into it) and
// waits at its first instruction for the next one.
static inline void cpuHalfStart() {
  waitPHI2Low();
  waitPHI2High();
}

// vic_feed_table's registers as its loop expects them at its first instruction (it is stopped): no look-up in
// flight, Y = the table's base >> 12, ISR = Y (20 bits, the 'in y, 20' at the end of each feed), OSR = 0xFF and
// empty (the OUT autopulls the next look-up's word; MOV PINDIRS uses the 0xFF). Autopull off meanwhile: with it
// on, a PULL does nothing while the OSR is full (seen on the board: Y got a look-up's word, 0x0000FFFF, and the
// next look-up read from 0x0FFFFFFF: a DMA bus error, then no more look-ups).
static void vicFeedTableRegs() {
  hw_clear_bits(&pio0->sm[FEED_SM].shiftctrl, PIO_SM0_SHIFTCTRL_AUTOPULL_BITS);
  pio_sm_clear_fifos(pio0, FEED_SM);
  pio_sm_put(pio0, FEED_SM, (uint32_t)(uintptr_t)feedTable >> 12);
  pio_sm_exec(pio0, FEED_SM, pio_encode_pull(false, false));
  pio_sm_exec(pio0, FEED_SM, pio_encode_mov(pio_y, pio_osr));
  pio_sm_exec(pio0, FEED_SM, pio_encode_mov(pio_isr, pio_null));
  pio_sm_exec(pio0, FEED_SM, pio_encode_in(pio_y, 20));
  pio_sm_put(pio0, FEED_SM, 0x0000FF00u);
  pio_sm_exec(pio0, FEED_SM, pio_encode_pull(false, false));
  pio_sm_exec(pio0, FEED_SM, pio_encode_out(pio_null, 8));
  hw_set_bits(&pio0->sm[FEED_SM].shiftctrl, PIO_SM0_SHIFTCTRL_AUTOPULL_BITS);
}

static void feedDmaInit();

static void feedOff() {
  wideOn = false;                             // (!wide's copies go into the table)
  if (!feedOn) return;
  const uint32_t irqs = save_and_disable_interrupts();
  cpuHalfStart();
  hw_clear_bits(&pio0->ctrl, smEnableBits(1u << FEED_SM));
  const bool idle = pio0->sm[FEED_SM].addr == feedOffset;
  if (!idle) {
    // Stopped part way through a feed (this code ran late): leave the pins as its tail does.
    pio_sm_exec(pio0, FEED_SM, vic_feed_table_program_instructions[VF_NO_FEED]);
    pio_sm_exec(pio0, FEED_SM, vic_feed_table_program_instructions[VF_NO_FEED + 1]);
    pio_sm_exec(pio0, FEED_SM, pio_encode_jmp(feedOffset));
  }
  restore_interrupts(irqs);
  busy_wait_us(2);                            // a look-up still in flight lands in the TX FIFO...
  vicFeedTableRegs();                         // ...and is thrown away here
  feedOn = false;
  if (!idle) LOG("VIC feed: stopped mid feed (pins put back)\n");
}

// Start vic_feed_table on the table as it is (the DMA chain set up afresh: a bus error stops it for good).
static void feedStart() {
  feedOff();
  feedDmaInit();
  const uint32_t irqs = save_and_disable_interrupts();
  cpuHalfStart();
  pio0->irq = 1u << FEED_IRQ;                 // set by addr_dir in every VIC half while vic_feed was off
  hw_set_bits(&pio0->ctrl, smEnableBits(1u << FEED_SM));
  restore_interrupts(irqs);
  feedOn = true;
}

static void feedOnWith(uint8_t byte) {
  feedOff();                                  // no look-up reads the table while it is filled
  memset(feedTable, byte, sizeof feedTable);
  feedByte = byte;
  feedSource = -1;
  feedStart();
}

static void feedFromRam(uint addr) {
  feedOff();
  for (uint i = 0; i < sizeof feedTable; i++) feedTable[i] = ram[(addr + i) & 0xFFFF];
  feedSource = (int)addr;
  feedStart();
}

static bool feedDmaFree() {
  for (uint ch = DMA_D; ch <= DMA_C; ch++) {
    if (dma_hw->ch[ch].ctrl_trig & (DMA_CH0_CTRL_TRIG_EN_BITS | DMA_CH0_CTRL_TRIG_BUSY_BITS)) return false;
  }
  return true;
}

// The three DMA channels of the look-up (see the top). A is started: it waits for vic_feed_table's pushes (with
// vic_feed_table loaded and its FIFOs cleared: a stray word would send B to read anywhere).
static void feedDmaInit() {
  const uint32_t mask = (1u << DMA_A) | (1u << DMA_B) | (1u << DMA_C);
  dma_hw->abort = mask;
  while (dma_hw->abort & mask) tight_loop_contents();
  for (uint ch = DMA_A; ch <= DMA_C; ch++) {  // the error flags are write-1-to-clear
    hw_set_bits(&dma_hw->ch[ch].al1_ctrl, DMA_CH0_CTRL_TRIG_READ_ERROR_BITS | DMA_CH0_CTRL_TRIG_WRITE_ERROR_BITS);
  }
  feedWord = 0x0000FF00u;

  dma_channel_config c = dma_channel_get_default_config(DMA_C);   // feedWord to the TX FIFO
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_high_priority(&c, true);   // (before the stream's 8 byte copies: a fetch waits for it)
  dma_channel_configure(DMA_C, &c, &pio0->txf[FEED_SM], &feedWord, 1, false);

  c = dma_channel_get_default_config(DMA_B);                      // the table's byte to feedWord's byte 0
  channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_high_priority(&c, true);   // (before the stream's 8 byte copies: a fetch waits for it)
  channel_config_set_chain_to(&c, DMA_C);
  dma_channel_configure(DMA_B, &c, &feedWord, feedTable, 1, false);

  c = dma_channel_get_default_config(DMA_A);                      // the pushed address to B's read address
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_high_priority(&c, true);   // (before the stream's 8 byte copies: a fetch waits for it)
  channel_config_set_dreq(&c, pio_get_dreq(pio0, FEED_SM, false));
  dma_channel_configure(DMA_A, &c, &dma_hw->ch[DMA_B].al3_read_addr_trig, &pio0->rxf[FEED_SM],
                        dma_encode_endless_transfer_count(), true);
}

// ---- The border text: a stream for the idle fetches ($3FFF) ----
// In the open borders (lines 251-311 and 0-50, the VIC-II's idle state) the 40 g-accesses of a line all fetch
// $3FFF and show its byte in black on $D021: a 320 pixel line from one address. So that address's byte comes from
// a stream, a byte for each fetch of $xFF8-$xFFF the feed answers (the watch ignores A0-A2), in the order the VIC makes them. With no sprites and
// the screen's characters at $3000 (in the table) or in RAM, a line's fetches of $3FFF are fixed:
//   cycles 2, 4, 6, 8, 10, 59, 61, 63 (the sprites' second cycle: idle with no sprite DMA), 56, 57 (idle),
//   11-15 when the refresh counter is $F8-$FF ($3FF8-$3FFF; the counter is $FF at line 0 and counts down, 5 a line),
//   16-55 in the idle state (the pixels).
// The copper restarts it every frame at line 250 cycle 30 (a display line: no fetch of $3FFF in cycles 11-55),
// so it runs from there to line 50. After that E reads on past its end until the next restart: unseen.
extern uint8_t cartSram[];                  // cart.cpp: 64KB, free with no bank switched cart attached
// cartSram's map. 0x0000-0xBFFF: a bank switched cart's banks (EasyFlash: 3 of 16KB; Simons' BASIC 0x0000-0x3FFF);
// with none, what refuses a cart: the border text's stream, !wide's framebuffer, the !w80 test/probe scratch. 0xC000-0xC13F: EasyFlash's $DF00 RAM and state (cart.h, cart/easyflash.cpp). From 0xC140:
// the 80 columns' and the copper API's (with EasyFlash too; not the FC3, whose 64KB image is all of it: w80CartFits()).
//   0x0000 BT stream (8KB)   0x4000 EXP, SEEN, MISS, HITS   0x8000 wide
//   0xC140 W80Rs   0xC1A0 LINK   0xC1C0 ROWCOL   0xC1E0 BORDER, TRIGCYC, LASTCYC   0xC1F0 SIDECOL   0xC260 LB
//   0xC420 the ring (4KB aligned)   0xD420 VDC (4KB)   0xE420 font   0xF020 CELLCOL   0xF410 LS   0xF690 CL_ST
//   0xF790 the skip log   0xF7E0 CL_EV (the copper's live list)   0xFE00 CL_Q (its edits)
extern bool cartBanked, cartHasFreeze;      // cart.h
static inline bool w80CartFits() { return !cartBanked || !cartHasFreeze; }   // (FC3: the bank switched cart with a freeze)
#define W80_LASTCYC_OFFSET 0xC1E2u          // uint8_t: core 0: the cycle the last line job came in (w80Boundary())
#define W80_TRIGCYC_OFFSET 0xC1E1u          // uint8_t: the line trigger's cycle now (W80_TRIGGER or _TURBO)
// The 80 columns' stream: raced, not stored. DMA E reads a 4KB ring (at W80_RING_OFFSET: 4KB aligned, read ring
// mode), and core 1 (w80Cycle()) writes each raster line's bytes into it up to a lap (~5ms) ahead, from the VDC's
// RAM. The frames follow each other round the ring with no gap: a frame's index I is the ring's byte (base + I) % 4096,
// base moving on by the frame's length (~14.8KB) at each restart (line 260: on time, the reader is already there;
// a padding to a whole number of laps instead left the writer only ~3ms ahead at the frame's end). Each line's place
// in the frame: W80_LS (w80BuildStream()).
#define W80_RS_OFFSET 0xC140u               // W80Rs: the reader and the writer
#define W80_RING_OFFSET 0xC420u             // the ring (cartSram is at 0x...4BE0: this is 4KB aligned; w80Start() checks)
#define W80_SKIPLOG_OFFSET 0xF790u          // debug: uint32_t count, then 16 of PC << 16 | lines << 9 | the first line skipped
#define W80_LS_OFFSET 0xF410u               // uint16_t[314]: frame line S's first index (S 0: line 260 cycle 59; [313]: the length)
#define W80_FONT_OFFSET 0xE420u             // SC5's copy (3 x 128 x 8: flash, the XIP cache shared, is too slow)
struct W80Rs {
  uint32_t base;                            // core 0 (btRestart()): the frame's index 0, counted in stream bytes
  uint32_t reader;                          // core 1: the reader's place, the same count
  uint32_t writer;                          // core 1: the writer's next line's first index
  uint32_t wbase;                           //   and its frame's base
  uint16_t restarts;                        // btRestart()s
  uint16_t seen;                            // core 1: the last count seen
  uint8_t reset;                            // the stream's layout changed: the writer from the reader again
  uint8_t probe;                            // !w80 probe: 1, the pixel's line pattern (probeF)
  uint16_t probeF;
  uint32_t nextAddr;                        // the next restart's read address (worked out a frame early: see btRestart())
  uint32_t lastUs, maxGap, gaps1, gaps4;    // core 1's calls: the longest time between, how many over 1ms, 4ms
  uint32_t why[5];                          // the writer's resyncs: layout, reader back, behind, too far ahead, line
};
static_assert(sizeof(W80Rs) <= 0x60, "W80Rs: its room in cartSram's map");
static inline volatile W80Rs* w80Rs() { return (volatile W80Rs*)(cartSram + W80_RS_OFFSET); }
static inline uint8_t* w80RingBase() { return cartSram + W80_RING_OFFSET; }
extern uint8_t romKernal[8 * 1024];         // emulator.cpp: the KERNAL the 6510 reads (the editor patches it)
extern uint8_t charROM[4 * 1024];
#define BT_ROWS 9
#define BT_START_LINE 250
#define BT_START_CYCLE 30
#define BT_STREAM_MAX 8192
static const uint16_t btLine[BT_ROWS] = { 18, 26, 34, 42, 252, 260, 268, 276, 284 };  // each row's first line
static char LATE(btText)[BT_ROWS][41];
static uint LATE(btLength);
static uint LATE(btSkew);                   // !bordertext skew: + 1 (0: the default, BT_SKEW)
// On the board the top border's text came out 5 bytes to the left: the VIC makes 5 more fetches of $3FFF between
// line 292 and line 17 than counted above (which ones isn't known yet). Made up with this many at line 0.
#define BT_SKEW 5

static void idleDmaStart(bool ring);
static void idleBoot() {
  if (!pio_can_add_program(idlePIO, &vic_idle_watch_program) || pio_set_gpio_base(idlePIO, 16) != PICO_OK) {
    LOG("VIC feed: pio2 is in use: no border text\n");
    return;
  }
  idleOffset = pio_add_program(idlePIO, &vic_idle_watch_program);
  vic_idle_watch_program_init(idlePIO, IDLE_SM, idleOffset, clkdiv);
  pio_sm_put(idlePIO, IDLE_SM, 0xFFu);          // A3-A10 of $x7F8-$x7FF, $xFF8-$xFFF
  pio_sm_exec(idlePIO, IDLE_SM, pio_encode_pull(false, false));
  pio_sm_exec(idlePIO, IDLE_SM, pio_encode_mov(pio_y, pio_osr));
  idleDmaStart(false);
  pio_sm_set_enabled(idlePIO, IDLE_SM, true);
  idleLoaded = true;
}

// The stream's DMA chain (vic_idle_watch's push, then the next byte to feedTable[0x7F8-0x7FF, 0xFF8-0xFFF]: E to
// the latch, feedTable[0xFF7] (character $FE's last line: never fetched), F and G from there to each 8, write rings
// of 8 bytes, so the display state's fetch, $37F8 or $3FF8 + the line in the row, finds it too), from its start.
// Again for
// !w80 on: its read address only counts up, so a stream never restarted runs off the end of SRAM, and the bus error
// stops the chain for good (the 80 column mode's middle then blank).
// RING: the 80 columns' (w80RingBase()): E reads round its 4KB, core 1 writing each line's bytes just ahead (w80Cycle()).
static void idleDmaStart(bool ring) {
  const uint32_t mask = (1u << DMA_D) | (1u << DMA_E) | (1u << DMA_F) | (1u << DMA_G);
  dma_hw->abort = mask;
  while (dma_hw->abort & mask) tight_loop_contents();
  dma_channel_config c = dma_channel_get_default_config(DMA_G);   // the latch to feedTable[0x7F8-0x7FF]
  channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, true);
  channel_config_set_ring(&c, true, 3);
  channel_config_set_chain_to(&c, DMA_D);
  dma_channel_configure(DMA_G, &c, &feedTable[0x7F8], &feedTable[0xFF7], 8, false);
  c = dma_channel_get_default_config(DMA_F);                      // the latch to feedTable[0xFF8-0xFFF]
  channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, true);
  channel_config_set_ring(&c, true, 3);
  channel_config_set_chain_to(&c, DMA_G);
  dma_channel_configure(DMA_F, &c, &feedTable[0xFF8], &feedTable[0xFF7], 8, false);
  c = dma_channel_get_default_config(DMA_E);                      // the stream's next byte to the latch
  channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
  channel_config_set_read_increment(&c, true);
  channel_config_set_write_increment(&c, false);
  channel_config_set_chain_to(&c, DMA_F);
  if (ring) channel_config_set_ring(&c, false, 12);
  dma_channel_configure(DMA_E, &c, &feedTable[0xFF7], ring ? w80RingBase() : cartSram, 1, false);
  c = dma_channel_get_default_config(DMA_D);                      // vic_idle_watch's push, thrown away
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_dreq(&c, pio_get_dreq(idlePIO, IDLE_SM, false));
  channel_config_set_chain_to(&c, DMA_E);
  dma_channel_configure(DMA_D, &c, &idleSink, &idlePIO->rxf[IDLE_SM], 1, true);
}

// The cycle counter (pio_vic_feed.pio vic_cycle): pio2 SM1, its count DMA'd (channel 10) to vicCycleWord.
static const uint CYCLE_SM = 1, DMA_CYCLE = 10;
static const uint W80_LINE_SM = 2, DMA_W80A = 8, DMA_W80B = 9;
static const uint W80_PAIR_SM = 3, DMA_PAIR_A = 3, DMA_PAIR_B = 4, DMA_PAIR_C = 5;   // the $D016 pair (w80PairStart())
static uint32_t w80TriggerLoops(uint cyc);
#define W80_PAIR_LOOPS 137u                 // (vic_line runs its count + 1 loops)
static void cycleBoot() {
  if (!idleLoaded || !pio_can_add_program(idlePIO, &vic_cycle_program)) {
    LOG("VIC feed: no room on pio2: no cycle counter\n");
    return;
  }
  cycleOffset = pio_add_program(idlePIO, &vic_cycle_program);
  vic_cycle_program_init(idlePIO, CYCLE_SM, cycleOffset, clkdiv);
  dma_hw->abort = 1u << DMA_CYCLE;
  while (dma_hw->abort & (1u << DMA_CYCLE)) tight_loop_contents();
  dma_channel_config c = dma_channel_get_default_config(DMA_CYCLE);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_dreq(&c, pio_get_dreq(idlePIO, CYCLE_SM, false));
  dma_channel_configure(DMA_CYCLE, &c, &vicCycleWord, &idlePIO->rxf[CYCLE_SM], dma_encode_endless_transfer_count(), true);
  pio_sm_set_enabled(idlePIO, CYCLE_SM, true);
  cycleLoaded = true;
  if (pio_can_add_program(idlePIO, &vic_line_program)) {
    w80LineOffset = pio_add_program(idlePIO, &vic_line_program);
    if (w80CartFits()) cartSram[W80_TRIGCYC_OFFSET] = (uint8_t)W80_TRIGGER;
    vic_line_program_init(idlePIO, W80_LINE_SM, w80LineOffset, clkdiv, w80TriggerLoops(W80_TRIGGER));
    // The same program again, for the $D016 pair: a push ~490ns into cycle 55 (138 loops of 32 from cycle 1's PHI2).
    // Both wait for vic_cycle's flag, and the first to see it clears it: their clock dividers in step, so both do in
    // the same cycle.
    vic_line_program_init(idlePIO, W80_PAIR_SM, w80LineOffset, clkdiv, W80_PAIR_LOOPS);
    pio_clkdiv_restart_sm_mask(idlePIO, (1u << W80_LINE_SM) | (1u << W80_PAIR_SM));
    w80LineLoaded = true;
  } else {
    LOG("VIC feed: no room on pio2 for vic_line: no !w80 on\n");
  }
}
static inline uint vicCycle() { return 63u - vicCycleWord; }

// vic_line's count for a trigger in cycle CYC: from cycle 1's PHI2, CYC - 1 cycles of the PAL clock in loops of 32
// PIO cycles.
static uint32_t w80TriggerLoops(uint cyc) {
  const uint64_t pioHz = (uint64_t)((float)CLK_MHZ * 1000000.0f / clkdiv);   // (busAccess.h)
  return (uint32_t)(((cyc - 1u) * pioHz / 985248u) / 32u) - 1u;
}

// Core 0: a write landing in raster cycle CYC (1-63): queued as cycle CYC - 1 begins (the PIO's bus program then
// does it in the next cycle). Waits up to a line.
static void writeAtCycle(uint cyc, uint16_t a, uint8_t v) {
  while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);
  const uint before = cyc == 1 ? 63u : cyc - 1u;
  while (vicCycle() == before);
  while (vicCycle() != before);
  if ((a >> 12) == 0xD) writeIOByte(a, v); else writeByte(a, v);
}

// Core 1 (the copper, at line 250 cycle 30): the stream from its start. (The 80 columns' ring: counted, so core 1's
// writer knows the reader is at the frame's start.)
// The ring's (SRAM, the address ready: core 0 has only from the count's 58 to fetch 59, ~0.5us; from flash, working
// it out then, it came after the fetch now and then, the whole frame a byte late: a column of the paper at the left).
#define OVL_W80(n) __attribute__((section(".ovl6510_w80." #n), noinline))   // 6510 overlay (SRAM): see copperCycle()
// The 65816's copies in its overlay (the 6510's isn't loaded then), each at the 6510's copy's address
// (ld/section_copy_to_ram_text.incl): code outside the overlays calls F##Ram() and gets the booted CPU's, its own
// code unchanged (the 6510's line jobs and copper are sensitive to their flash code: a check of the CPU there lost
// copper80 ~100-450 lines in 10s). F##816() from the 65816's overlay (NOCROSSREFS: neither may call into the other).
// Global: the linker script places them by name.
#define OVL816_W80(n) __attribute__((section(".ovl65816_w80." #n), noinline))
extern bool USE_65816;
#define W80_OVL_PAIR(F) \
  template <bool K816> static inline __attribute__((always_inline)) void F##Body(); \
  OVL_W80(F) void F##Ram() { F##Body<false>(); } \
  OVL816_W80(F) void F##816() { F##Body<true>(); } \
  static inline void F() { F##Ram(); }
static inline uint32_t w80NextAddr(uint32_t base) {
  return (uint32_t)(uintptr_t)(w80RingBase() + ((base + ((const uint16_t*)(cartSram + W80_LS_OFFSET))[313] + 1u) & 4095u));
}
static inline __attribute__((always_inline)) void w80RestartRest();
W80_OVL_PAIR(w80Restart)
template <bool K816> static inline __attribute__((always_inline)) void w80RestartBody() {
  dma_hw->ch[DMA_E].read_addr = w80Rs()->nextAddr;
  w80RestartRest();
}
// Line 260 (core 0, the CPU held): the wait for the count's 58 and the store in SRAM too (from flash, its loop or the
// ring check before the store now and then took it past fetch 59: a frame a byte late, a jump).
W80_OVL_PAIR(w80RestartAt58)
template <bool K816> static inline __attribute__((always_inline)) void w80RestartAt58Body() {
  const uint32_t a = w80Rs()->nextAddr;
  while (63u - vicCycleWord < 58u) tight_loop_contents();
  dma_hw->ch[DMA_E].read_addr = a;
  w80RestartRest();
}
static inline __attribute__((always_inline)) void w80RestartRest() {
  volatile W80Rs* const rs = w80Rs();
  const uint32_t base = rs->base + ((const uint16_t*)(cartSram + W80_LS_OFFSET))[313];
  const uint8_t v = w80RingBase()[base & 4095u];
  memset(&feedTable[0xFF8], v, 8);
  memset(&feedTable[0x7F8], v, 8);
  rs->base = base;
  rs->nextAddr = w80NextAddr(base);
  rs->restarts = (uint16_t)(rs->restarts + 1u);
}
template <bool K816> static inline __attribute__((always_inline)) void btRestartK();   // (an overlay's: its own CPU's)
static void btRestart() { btRestartK<false>(); }   // (w80RestartRam(): the 65816's copy at its address)
template <bool K816> static inline __attribute__((always_inline)) void btRestartK() {
  if (dma_hw->ch[DMA_E].al1_ctrl & DMA_CH0_CTRL_TRIG_RING_SIZE_BITS) {   // the 80 columns' ring
    if (K816) w80Restart816(); else w80RestartRam();
    return;
  }
  dma_hw->ch[DMA_E].read_addr = (uint32_t)(uintptr_t)(cartSram + 1);
  memset(&feedTable[0xFF8], cartSram[0], 8);
  memset(&feedTable[0x7F8], cartSram[0], 8);
}

static uint8_t screenCode(char ch) {
  if (ch >= 'a' && ch <= 'z') ch -= 32;
  if (ch >= '@' && ch <= ']') return (uint8_t)(ch - '@');
  if (ch >= ' ' && ch <= '?') return (uint8_t)ch;
  return 32;
}

static uint8_t btPixels(uint line, uint col) {
  for (uint r = 0; r < BT_ROWS; r++) {
    if (line >= btLine[r] && line < btLine[r] + 8u) {
      const char ch = col < strlen(btText[r]) ? btText[r][col] : ' ';
      return charROM[screenCode(ch) * 8u + (line - btLine[r])];
    }
  }
  return 0;
}

static void btBuild() {
  uint8_t* const st = cartSram;
  uint k = 0;
  for (uint step = 0; step <= (312u + 50u - BT_START_LINE); step++) {
    const uint n = (BT_START_LINE + step) % 312u;
    const bool idle = n >= 251 || n <= 50;
    if (n == 0) for (uint i = 0; i < (btSkew ? btSkew - 1u : BT_SKEW); i++) st[k++] = 0;
    for (uint c = 1; c <= 63; c++) {
      if (step == 0 && c <= BT_START_CYCLE) continue;
      if (c <= 10) { if (!(c & 1)) st[k++] = 0; }
      else if (c <= 15) { if (((5u * n + (c - 11u)) & 255u) < 8u) st[k++] = 0; }
      else if (c <= 55) { if (idle) st[k++] = btPixels(n, c - 16u); }
      else if (c == 56 || c == 57 || (c & 1)) st[k++] = 0;   // 56, 57, 59, 61, 63
    }
  }
  btLength = k;
  memset(st + k, 0, BT_STREAM_MAX - k);
}

// !w80: the 80 column mode (option 2: no badlines). DEN is off for all of line $30, so the VIC never starts a
// badline and stays idle all frame: every g-access reads $3FFF, which the board answers from a stream covering the
// whole frame. Idle pixels: 1 bits black, 0 bits $D021 (white), so the text's pixels go in as 0 bits.
// The middle 320 pixels of the 400 come from the stream; the 40 at each side from sprites in the open side borders.
// The framebuffer: 416 x 200, W80_W bytes a line, bit 7 leftmost, 1 = text. Pixel f is at sprite X f - 24 (X 480 to
// 391: all the side sprites and the display window cover; the window, X 24-343, is bytes 6-45). The text's 400
// pixels start at f = W80_ORG: X 487-382 (the board's display, through its converter, shows about X 488-379: the
// user's choice of where the 400 go).
#define W80_W 52u
#define W80_ORG 7u
#define W80_LINK_OFFSET 0xC1A0u             // uint8_t[25]: 1 where a row goes on from the one above (a logical line)
#define W80_ROWCOL_OFFSET 0xC1C0u           // uint8_t[25]: each text row's colour ($D021 from its first line)
#define W80_BORDER_OFFSET 0xC1E0u           // uint8_t: the top and bottom's colour (bit 7: the C64's own; line 262)
// The display state (w80Flags 0x10): the text's pixels 1 bits, each 8 x 8 cell's colour the colour RAM's (2 of the
// 5 pixel wide characters about), the paper $D021 (black); the sides' text the sprites' colour, set for each row.
#define W80_CELLCOL_OFFSET 0xF020u          // uint8_t[1000]: each cell's colour; bit 7: not in the colour RAM yet
#define W80_SIDECOL_OFFSET 0xC1F0u          // uint8_t[25][4]: sprites 1-4's colour in each text row
#define W80_A_CURSOR 0x01u                  // (with a cell's attributes: the cursor on it; blinking, off now)
#define W80_A_HIDDEN 0x02u
// The VDC's RAM: 4KB at cartSram 0xD420 (a C128's has 16KB or 64KB; addresses past 4KB mirror into it, as on a VDC
// with less RAM). The screen ($0000) and the attributes ($0800) are all the 80 columns show: the characters are the
// board's own 5 pixel font (80 of the VDC's 8 pixel ones don't fit the ~416 pixels), which programs see and define at
// $2000-$3FFF, where a C128 has its characters: w80font.h. More (to
// 16KB: e.g. the bitmap mode's 10.4KB) is a future option: W80_VDC_SIZE, a power of 2, and the room for it.
#define W80_VDC_OFFSET 0xD420u
#define W80_VDC_SIZE 0x1000u
static inline uint8_t* vdcMem(uint a) { return cartSram + W80_VDC_OFFSET + (a & (W80_VDC_SIZE - 1u)); }
static inline bool vdcFlat(uint a, uint n) { return (a & (W80_VDC_SIZE - 1u)) + n <= W80_VDC_SIZE; }   // no wrap
uint8_t vdcRead(uint16_t addr);
void vdcWrite(uint16_t addr, uint8_t v);
static void clHooks();
static void vdcSetOn(bool on) {               // emulator.cpp's $D6xx: the VDC's or the bus's
  vdcOn = on;
  clHooks();                                 // $D6xx: the VDC's (and the copper API's), or the bus's
  ioWriteOr[6] = on ? 0x1Fu : 0u;
}
static inline uint vdcScreen() { return ((uint)vdcReg[12] << 8) | vdcReg[13]; }
static inline uint vdcAttrs() { return ((uint)vdcReg[20] << 8) | vdcReg[21]; }
// The check (in cartSram's cart half: no bank switched cart): the model's stream index at each line's cycle 13, the
// DMA's as seen there, missed lines.
#define W80_EXP_OFFSET 0x4000u              // uint16_t[312]
#define W80_SEEN_OFFSET 0x4400u             // uint16_t[312] (0xFFFF: not seen)
#define W80_MISS_OFFSET 0x4800u             // uint16_t pairs: the line expected, the one read (32 at most)
#define W80_MISS_MAX 32
#define W80_HITS_OFFSET 0x4C00u             // !w80 probe: uint8_t[504], 1 where sprite 1 at that X collided
// The text: 80 x 25 characters in C64 RAM at W80_TEXT (ASCII 32-127; bit 7: reverse), written by the C64's programs.
// Core 1 keeps the shadow (what is drawn) and draws what differs; the middle's bytes go straight into the stream,
// the sides' into the sprites' images in feedTable (fed to the VIC, no C64 RAM).
#define W80_TEXT 0xC000u
#define W80_LB_OFFSET 0xC260u               // uint16_t[200]: the stream's index of each text line's first byte
#define W80_FLUSH_LINE 262                  // core 0 puts $D018 back here (no sprite DMA, no other job)
#define W80_LINE0 260                       // the stream starts at this line's cycle W80_START_CYCLE
#define W80_START_CYCLE 59                  // (restarted in cycle 58: between the fetches of 57 and 59)
// The VIC's extra $3FFF fetches between line 260 and line 51: as for the border text (!w80 probe: with these the
// stream's first byte, pixel 40, collides with a sprite at X 24, the display window's first pixel).
#define W80_SKEW BT_SKEW
// The side sprites (1-4, W80_SP0): black, the text's pixels transparent (so $D021, white, shows through the open borders).
// Each covers 24 of the framebuffer's pixels: 0 and 1 on the left (0-47), 2 and 3 on the right (368-415).
// Unexpanded, they start again every 21 lines (Y 49, 70, ... 238: lines 50-259), each block with its own images:
// block K's sprite I at $3400 + (4K + I) * 64 (pointers $D0 + 4K + I). The screen ($D018) is at $3000, so the
// pointers are at $33F8. All of it is ROMH (Ultimax): the board feeds the pointers and all three data bytes from
// feedTable (two of them in the CPU's half, stolen: addr_dir's STALL path), so the mode takes no C64 RAM for them.
// ($3FFF, the idle byte, is the stream's: nothing else may be there.)
// Their line 0 is raster line 50, above the text (text line Y is sprite line Y + 1): in the line where their DMA
// starts afresh (Y 49) the first line's bytes didn't all come (the top of the text's first row was missing).
#define W80_SP_Y0 49
#define W80_SP_ROW0 1u
#define W80_SP_BLOCKS 10
#define W80_SP_END (W80_SP_Y0 + 21u * W80_SP_BLOCKS)   // the line after the last block
#define W80_SCREEN 0x000u                   // feedTable offset of the screen ($3000): $D018's upper nibble $C
#define W80_SP_IMG 0x400u                   // feedTable offset of the images ($3400)
#define W80_SP_PTR0 0xD0u
// Image N (block * 4 + sprite) in slot N, but from 15 on one further: slot 15 ($37C0-$37FF) is left out for the
// display state's character fetches at $37F8-$37FF (the upper case set's). The last, 40, ends at $3E3F.
static inline uint w80Slot(uint n) { return n + (n >= 15u ? 1u : 0u); }
// The side sprites are hardware sprites 1-4, not 0-3: on the first line of sprite 0's DMA (each block's) BA falls
// late, in cycle 55's PHI2, so the board's bus program still uses cycle 58's PHI2, where sprite 0's first byte is
// fetched: that byte isn't fed (stray dots at the left, one a block).
#define W80_SP0 1u
static inline void w80Pointers(uint blk) {  // the sprite pointers of block BLK (fed: no bus write)
  for (uint i = 0; i < 4; i++) feedTable[W80_SCREEN + 0x3F8u + W80_SP0 + i] = (uint8_t)(W80_SP_PTR0 + w80Slot(blk * 4u + i));
}
// The sprite registers 80 columns shares with a program: bits 1-4 (sprites 1-4, the side columns) the board's, bits
// 0 and 5-7 (sprites 0, 5, 6, 7) the program's (w80ProgSp). And their pointers: the screen is at $3000, so the VIC
// reads them from $33F8-$33FF in the fed table; the program's (RAM, $33F8 and $33FD-$33FF) are copied in.
static const uint8_t W80_SP_REGS[6] = { 0x15, 0x10, 0x17, 0x1B, 0x1C, 0x1D };   // enable, X bit 8, Y expand,
#define W80_PROG_SP 0xE1u                                                     // behind text, multicolour, X expand
static uint8_t w80BoardSp(uint i);
static inline void w80ProgPointers() {
  static const uint8_t sp[4] = { 0, 5, 6, 7 };
  for (uint i = 0; i < 4; i++) feedTable[W80_SCREEN + 0x3F8u + sp[i]] = ram[0x33F8u + sp[i]];
}
static const int16_t W80_SP_PX[4] = { 0, 24, 368, 392 };
// At sprite X f - 24 (measured: !w80 probe); X wraps at 504, so -24 is 480.
static const uint16_t W80_SP_X[4] = { 0x1E0, 0x000, 0x158, 0x170 };
static inline bool w80Disp() { return w80Flags & 0x10u; }
static inline uint8_t w80Inv() { return w80Disp() ? 0u : 0xFFu; }   // the text's pixels: 0 bits (idle), 1 (display)

// The program's sprites (0, 5, 6, 7; w80SpBuilt) take idle fetches too: sprite 0 cycle 59 of each line it is
// fetched in, sprites 5, 6, 7 cycles 6, 8, 10 of the line after. Fetched for 21 lines from its Y (42 expanded), and
// on PAL again from Y + 256 when that is a line (the compare is on the raster's low 8 bits). Per line: bit i for
// sprite (0, 5, 6, 7)[i].
// ---- The copper API: a program's copper list, through $D6DC-$D6DF (README: Copper: what a program sees) ----
// In cartSram's top (with EasyFlash too: clAvailable()): the live list (sorted by place in the frame), the queue of
// the program's edits (core 1 makes each once the beam has passed its place, so it never races the list running),
// and the state both cores share.
#define CL_EV_OFFSET 0xF7E0u              // ClEv[CL_MAX]: the live list
#define CL_Q_OFFSET 0xFE00u               // uint8_t[CL_Q][8]: the edits, as the program wrote them
#define CL_ST_OFFSET 0xF690u              // ClState
#define CL_MAX 255u
#define CL_Q 64u
#define CL_GROUPS 128u
#define CL_GROUP_MAX 24u
#define CL_VERSION 2u
#define CL_LINES 312u                     // PAL
#define CL_LEAD_US 30u                    // a group handed to core 0 this early
#define CL_LEAD80_US 50u                  // with 80 columns (core 1 is up to ~16us late, busy with the 80's lines)
#define CL_EARLY_US 16u                   // core 0 holds the CPU from this early (then counts cycles to the write)
#define CL_FRAME (63u * 312u)
struct ClEv { uint16_t pos; uint16_t addr; uint8_t val; uint8_t mask; };   // pos: line * 63 + cycle - 1
struct ClState {
  uint8_t unlock;                         // 0, 1 ('C' written), 2 unlocked
  uint8_t hold, refusedSeen, synced;     // hold: edits wait in the queue; refusedSeen: core 0's, for status bit 5
  uint8_t yscroll;                        // $D011's bits 0-2 as core 0 last read them (the badlines' lines)
  uint16_t addr;                          // the program's read address (0-$7FF: the live list as 8 byte entries)
  uint8_t qHead, qTail;                   // the queue: core 1 takes at qHead, core 0 adds at qTail (mod CL_Q)
  uint8_t eb[8], ebN, dropN;              // core 0: the edit being written; edits dropped, the queue full (mod 256)
  uint8_t refusedN, spDirty;              // core 1: edits refused (mod 256); the program's sprites moved (80 columns)
  uint16_t count;                         // live events
  uint16_t next, left;                    // core 1: the next event, and how many are left this frame
  uint32_t syncUs, syncPos, syncSeen;     // core 1: this frame's sync (time, place in the frame, which one)
  uint16_t grpFirst, grpN;                // core 1 -> core 0: a group (grpN 0: none)
  uint32_t grpAtUs;
  uint32_t w80FrameUs, w80Frames;         // core 0: 80 columns' line 260 (its stream restart)
  uint32_t edits, refusals, done, missed, skipped;
  uint32_t lineOff[7];
  uint32_t errHist[8];                    // core 0: where the raster was against the time's guess (8 cycle steps from -32)
  uint32_t lateHist[8];                   // core 0: arrival after the hold's start (4us steps)
  uint32_t handUs;                        // core 1: when it handed the group over
  uint32_t takeHist[8];                   // core 0: taken this long after core 1 handed it over (4us steps)
  uint32_t lateN, lateLog[4];             // core 0: the last groups late: line << 23 | cycle << 17 | pos
  uint8_t pauseUs, syncFix, syncPad[2];   // core 1: !copper pause's; syncs whose lateness was taken off (mod 256)
  uint32_t aheadN, aheadLog[2][3];        // core 0: groups found lines early (debug): raster line << 16 | cycle, pos, us left                    // core 0: lines to wait once at a group's time (-3 or less .. 3 or more)
};
static_assert(sizeof(ClState) <= 0x100 && CL_EV_OFFSET + CL_MAX * sizeof(ClEv) <= CL_Q_OFFSET &&
              CL_Q_OFFSET + CL_Q * 8u <= 0x10000u && CL_ST_OFFSET + 0x100u <= W80_SKIPLOG_OFFSET &&
              W80_SKIPLOG_OFFSET + 0x50u <= CL_EV_OFFSET, "the copper's rooms in cartSram's map");
static inline volatile ClState* cl() { return (volatile ClState*)(cartSram + CL_ST_OFFSET); }
static inline ClEv* clEv() { return (ClEv*)(cartSram + CL_EV_OFFSET); }
static inline uint8_t* clQ(uint i) { return cartSram + CL_Q_OFFSET + i * 8u; }
static inline bool clActive();
static void clReset();
uint8_t d6ReadAll(uint16_t addr);

// The program's sprites (0, 5, 6, 7) fetched in each line of the frame (bit i for sprite (0, 5, 6, 7)[i]; sprites
// 5-7's fetches marked on the line after, where they take the idle fetch): from the registers as line 262 saw them
// (w80SpBuilt), then line by line as the copper list changes $D015, $D017 and their Ys (a sprite used again lower down
// included). A sprite's DMA starts where its Y is the raster's low 8 bits (so on PAL Y < 56 matches twice), for 21
// lines (42 Y expanded).
static void w80ProgDma(uint8_t* lines) {
  static const uint8_t sp[4] = { 0, 5, 6, 7 }, ys[4] = { 0x01, 0x0B, 0x0D, 0x0F };
  memset(lines, 0, 312);
  uint8_t en = w80SpBuilt[0], exp = w80SpBuilt[1], y[4], dma[4] = { 0, 0, 0, 0 };
  for (uint i = 0; i < 4; i++) y[i] = w80SpBuilt[2 + i];
  const ClEv* const ev = clEv();
  const uint n = clActive() ? cl()->count : 0u;
  uint k = 0;                                // events in place order; the walk starts at line 262
  const uint start = 262u * 63u;
  while (k < n && ev[k].pos < start) k++;
  uint done = 0;
  for (uint s = 0; s < 312u; s++) {
    const uint line = (262u + s) % 312u, upto = line * 63u + 55u;   // the DMA check: cycle 55
    while (done < n) {                        // events before this line's check (wrapping at the frame's end)
      const ClEv& e = ev[(k + done) % n];
      const uint p = e.pos;
      const bool wrapped = p < start;          // (from lines 0-261: after the frame's end in the walk)
      if (line >= 262u ? (wrapped || p >= upto) : (wrapped && p >= upto)) break;
      const uint8_t v = (uint8_t)((e.val & e.mask));
      const uint8_t keep = (uint8_t)~e.mask;
      if (e.addr == 0xD015) en = (uint8_t)((en & keep) | v);
      else if (e.addr == 0xD017) exp = (uint8_t)((exp & keep) | v);
      else for (uint i = 0; i < 4; i++) if (e.addr == 0xD000u + ys[i]) y[i] = (uint8_t)((y[i] & keep) | v);
      done++;
    }
    for (uint i = 0; i < 4; i++) {
      if (!dma[i] && (en & (1u << sp[i])) && y[i] == (line & 0xFFu)) dma[i] = (exp & (1u << sp[i])) ? 42u : 21u;
      if (dma[i]) { lines[(line + (i ? 1u : 0u)) % 312u] |= (uint8_t)(1u << i); dma[i]--; }
    }
  }
}

// The stream's layout (again when the program's sprites move: its idle fetches are where they were): each frame
// line's first index (W80_LS), each text line's first middle byte (W80_LB), the model's index at cycle 13 (W80_EXP,
// !w80 test's check). The bytes are core 1's, raced (w80Cycle()): its writer starts again from the reader.
static uint w80BuildStream(bool sprites) {
  uint16_t* const ls = (uint16_t*)(cartSram + W80_LS_OFFSET);
  uint8_t prog[312];
  w80ProgDma(prog);
  uint k = 0;
  auto emit = [&](uint n, uint c) {
    if (prog[n] && ((c == 59 && (prog[n] & 1u)) || (c == 6 && (prog[n] & 2u)) || (c == 8 && (prog[n] & 4u)) ||
                    (c == 10 && (prog[n] & 8u)))) return;
    // Sprites 1-4's DMA (fetch lines 49-258): their second fetches take the idle ones at 61, 63 and (sprites 3, 4)
    // the next line's 2.
    if (sprites && (c == 61 || c == 63) && n >= W80_SP_Y0 && n < W80_SP_Y0 + 21u * W80_SP_BLOCKS) return;
    if ((w80Flags & 8) && c == 61 && n >= 100 && n <= 120) return;   // !w80 probe: sprite 1 at Y 100
    if (sprites && (c == 2 || c == 4) && n >= W80_SP_Y0 + 1u && n <= W80_SP_Y0 + 21u * W80_SP_BLOCKS) return;
    if (c <= 10) { if (!(c & 1)) k++; }
    else if (c <= 15) { if (((5u * n + (c - 11u)) & 255u) < 8u) k++; }
    else if (c <= 55) {
      if (c == 16 && n >= 51 && n <= 250) ((uint16_t*)(cartSram + W80_LB_OFFSET))[n - 51u] = (uint16_t)k;
      k++;                                    // (lines 51-250: the text's; else 0)
    }
    else if (c == 56 || c == 57 || (c & 1)) k++;   // 56, 57, 59, 61, 63: 0
  };
  for (uint s = 0; s <= 312; s++) {
    const uint n = (W80_LINE0 + s) % 312u;
    ls[s] = (uint16_t)k;
    if (s && n == 0) k += W80_SKEW;
    const uint last = s == 312 ? W80_START_CYCLE - 1u : 63u;
    for (uint c = s ? 1u : W80_START_CYCLE; c <= last; c++) {
      if (c == 13 && !cartBanked)            // (!w80 test's and !w80 ring's: 2 of the skew's 5 have come by here on line 311)
        ((uint16_t*)(cartSram + W80_EXP_OFFSET))[n] = (uint16_t)(k + (n == 311u ? 2u : 0u));
      emit(n, c);
    }
  }
  ls[313] = (uint16_t)k;
  w80Rs()->nextAddr = w80NextAddr(w80Rs()->base);   // (the frame's length may have changed)
  w80Rs()->reset = 1;
  return k;
}

static uint w80Build(bool sprites) {
  memset((void*)w80Rs(), 0, sizeof(W80Rs));
  w80Rs()->probe = (w80Flags & 8u) ? 1u : 0u;
  return w80BuildStream(sprites);
}

// Text line Y's W80_W bytes (bit 7 leftmost, the first character's pixel W80_ORG) as the VIC gets them (w80Inv()):
// the VDC's characters and attributes now (the other case set, reverse, underline, blink; ASCII option, R24's
// reverse), the cursor as it blinks. Bytes 6-45 the stream's (the window), 0-5 and 46-51 the side sprites'.
static inline __attribute__((always_inline)) void w80LineBits(uint y, uint8_t* out) {
  const uint8_t inv = w80Inv();
  if (w80Rs()->probe) {                      // !w80 probe: every pixel "text" but one
    const uint f = w80Rs()->probeF;
    for (uint b = 0; b < W80_W; b++) out[b] = (uint8_t)(~((f >> 3) == b ? 0x80u >> (f & 7u) : 0u) ^ inv);
    return;
  }
  const uint scr = vdcScreen(), att = vdcAttrs(), row = y >> 3, ln = y & 7u;
  const bool attrs = vdcReg[25] & 0x40u;
  const uint32_t now = timer_hw->timerawl;
  const bool slow = (now >> 18) & 1u, fast = (now >> 17) & 1u;   // ~4Hz and ~8Hz
  // The cursor: the KERNAL's (where it is and $CC = 0: waiting for a key), or the VDC's (R10, R14/R15).
  uint cur = 0xFFFFu;
  if (edKernal) {
    if (ram[0xCC] == 0 && slow) cur = ram[0xD6] * 80u + ram[0xD3];
  } else {
    const uint m = vdcReg[10] & 0x60u;
    if (m != 0x20u && (m == 0 || (m == 0x40u ? fast : slow)))
      cur = ((((uint)vdcReg[14] << 8) | vdcReg[15]) - scr) & 0x3FFFu;
  }
  const uint revAll = (vdcReg[24] >> 6) & 1u, ascii = vdcReg[39] & 1u, cs = edCase ? 1u : 0u;
  const uint8_t* const font = cartSram + W80_FONT_OFFSET + ln;
  uint32_t acc = 0;
  uint nb = W80_ORG, o = 0;
  for (uint p = row * 80u, e = p + 80u; p < e; p++) {
    const uint8_t sc = *vdcMem(scr + p);
    uint a = attrs ? (*vdcMem(att + p) & 0xF0u) : 0u;
    if (p == cur) a |= W80_A_CURSOR;
    uint set = ((a >> 7) ^ cs) & 1u;
    if (set && ascii) set = 2u;               // the ASCII option: { | } ~ \ ^ _ in the lower case set
    uint bits = ((a & 0x10u) && !slow) ? 0u : font[(set * 128u + (sc & 0x7Fu)) * 8u];
    if (ln == 7 && (a & 0x20u)) bits = 0x1Fu;                   // underline
    if (((sc >> 7) ^ (a >> 6) ^ revAll ^ a) & 1u) bits = ~bits & 0x1Fu;
    acc = (acc << 5) | bits;
    nb += 5;
    if (nb >= 8) { nb -= 8; out[o++] = (uint8_t)((acc >> nb) ^ inv); }
  }
  out[o++] = (uint8_t)((acc << (8u - nb)) ^ inv);   // (W80_ORG + 400 bits: 50 bytes and 7 bits)
  while (o < W80_W) out[o++] = inv;
}

// Text line Y's side bytes to the side sprites' images (fed from feedTable: block (Y + 1) / 21's, row (Y + 1) % 21).
static inline __attribute__((always_inline)) void w80SidesOut(uint y, const uint8_t* out) {
  const uint r = (y + W80_SP_ROW0) % 21u, blk = (y + W80_SP_ROW0) / 21u;
  if (blk >= W80_SP_BLOCKS) return;
  for (uint i = 0; i < 4; i++) {
    uint8_t* const d = feedTable + W80_SP_IMG + w80Slot(blk * 4u + i) * 64u + r * 3u;
    const uint8_t* const sb = out + (i < 2u ? i * 3u : 46u + (i - 2u) * 3u);
    d[0] = sb[0]; d[1] = sb[1]; d[2] = sb[2];
  }
}

__attribute__((section(".vicfeed_late"), noipa)) static void w80FontFirst(void* to, const void* from, size_t n);   // the board's characters, unless a program could have made its own

// All the side sprites' images (the rows with no text: the paper's). Core 1 keeps them up to
// date as it goes (w80Cycle()).
static void w80SidesAll() {
  w80FontFirst(cartSram + W80_FONT_OFFSET, SC5, sizeof SC5);   // (called as memcpy() was here: the same size, so nothing after it moves)
  if (w80Rs()->probe) return;
  for (uint n = 0; n < W80_SP_BLOCKS * 4u; n++) memset(feedTable + W80_SP_IMG + w80Slot(n) * 64u, w80Inv(), 64);
  uint8_t out[W80_W];
  for (uint y = 0; y < 200; y++) {
    w80LineBits(y, out);
    w80SidesOut(y, out);
  }
}

static inline uint8_t* w80RowCol() { return cartSram + W80_ROWCOL_OFFSET; }

// ASCII to a screen code of the lower/upper case set.
static uint8_t w80AsciiSc(char c) {
  const uint8_t u = (uint8_t)c;
  if (u >= 'a' && u <= 'z') return (uint8_t)(u - 'a' + 1);
  if (u >= 'A' && u <= 'Z') return (uint8_t)(u - 'A' + 65);
  if (u == '@') return 0;
  if (u == '[' || u == ']') return (uint8_t)(u - 64);
  if (u >= 32 && u < 64) return u;
  if (u == '^') return 30;
  if (u == '_') return 100;
  if (u == '|') return 93;
  return 32;
}

static void w80Text(uint col, uint row, const char* t) {
  for (; *t && col < 80; t++, col++) *vdcMem(vdcScreen() + row * 80u + col) = w80AsciiSc(*t);
}

// The VDC as the C128's KERNAL leaves it in 80 columns (screen at $0000, attributes at $0800, characters at
// $2000), its screen blank.
static void vdcReset() {
  static const uint8_t R[37] = { 126, 80, 102, 0x49, 0x20, 0x00, 25, 29, 0x00, 7, 0x60, 7, 0x00, 0x00, 0x00, 0x00,
    0, 0, 0x00, 0x00, 0x08, 0x00, 0x78, 0x08, 0x20, 0x47, 0xF0, 0x00, 0x20, 0x07, 0, 0, 0, 0, 0x7D, 0x64, 0xF5 };
  memcpy(vdcReg, R, sizeof R);
  vdcReg[26] = (uint8_t)(0xF0u | w80PaperDef());
  vdcSel = 0;
  for (uint i = 0; i < 2000; i++) { *vdcMem(i) = 32; *vdcMem(0x800u + i) = 0x0F; }
}

// What the screen is drawn with (the case set, the ASCII option, R24's reverse). (Nothing to draw: core 1 races the
// beam from the VDC's RAM, w80Cycle().)
static void w80DrawAll() {
  w80Look = (uint8_t)((edCase ? 1u : 0u) | ((vdcReg[39] & 1u) << 1) | (vdcReg[24] & 0x40u));
}

// Core 1: each text row's colour (w80RowCol(): $D021 from the row's first line, core 0's line jobs), from the VDC's
// attributes (the screen editor's: $0286 as each character went in): the most of the row's visible characters'; a
// row with none, the colour typed in now ($0286: the cursor's). !w80 colour off: white.
// Core 1, the display state: each 8 x 8 cell's colour (framebuffer pixels 48 + 8j to 55 + 8j of its row) from the
// characters on it (character c: pixels 7 + 5c to 11 + 5c): the one with the most pixels there that isn't blank (a
// space not reversed); none, the colour typed in now ($0286: the cursor's). And each side sprite's, the most of its
// characters'. ALL: every cell to the colour RAM again.
static void w80CellColours(bool all) {
  const uint scr = vdcScreen(), att = vdcAttrs();
  const bool attrs = (vdcReg[25] & 0x40u) && !w80Mono;
  const uint8_t typed = (uint8_t)(w80Mono ? w80InkDef() : (ram[0x286] & 0x0Fu));
  uint8_t* const cc = cartSram + W80_CELLCOL_OFFSET;
  uint8_t* const sc4 = cartSram + W80_SIDECOL_OFFSET;
  auto shown = [&](uint i) {
    const uint8_t sc = *vdcMem(scr + i), a = attrs ? *vdcMem(att + i) : 0;
    return sc != 32u || (a & 0x40u);
  };
  auto colour = [&](uint i) { return (uint8_t)(attrs ? (*vdcMem(att + i) & 0x0Fu) : typed); };
  for (uint r = 0; r < 25; r++) {
    for (uint j = 0; j < 40; j++) {
      const int lo = 48 + 8 * (int)j, hi = lo + 7;
      uint8_t v = typed;
      int bestN = 0;
      for (int c = (lo - 11) / 5; c <= (hi - 7) / 5; c++) {
        if (c < 0 || c > 79) continue;
        const int a = 7 + 5 * c, n = (hi < a + 4 ? hi : a + 4) - (lo > a ? lo : a) + 1;
        if (n > bestN && shown(r * 80u + (uint)c)) { bestN = n; v = colour(r * 80u + (uint)c); }
      }
      uint8_t* const p = &cc[r * 40u + j];
      if (all || (*p & 0x0Fu) != v) *p = (uint8_t)(v | 0x80u);
    }
    for (uint k = 0; k < 4; k++) {
      uint8_t n[16] = { 0 };
      uint best = typed, bestN = 0;
      for (int c = 0; c < 80; c++) {
        const int a = 7 + 5 * c;
        if (a + 4 < W80_SP_PX[k] || a > W80_SP_PX[k] + 23 || !shown(r * 80u + (uint)c)) continue;
        const uint8_t v = colour(r * 80u + (uint)c);
        if (++n[v] > bestN) { bestN = n[v]; best = v; }
      }
      sc4[r * 4u + k] = (uint8_t)best;
    }
  }
}

static void w80RowColours() {
  const uint scr = vdcScreen(), att = vdcAttrs();
  const bool attrs = vdcReg[25] & 0x40u;
  uint8_t* const rc = w80RowCol();
  for (uint r = 0; r < 25; r++) {
    uint8_t n[16] = { 0 };
    uint best = 0, bestN = 0;
    if (attrs && !w80Mono)
      for (uint c = 0; c < 80; c++) {
        const uint i = r * 80u + c;
        const uint8_t sc = *vdcMem(scr + i);
        if (sc == 32u) continue;
        const uint col = *vdcMem(att + i) & 0x0Fu;
        if (++n[col] > bestN) { bestN = n[col]; best = col; }
      }
    rc[r] = (uint8_t)(w80Mono ? w80InkDef() : bestN ? best : (ram[0x286] & 0x0Fu));
  }
  if (w80Disp()) w80CellColours(false);
  w80RowColUs = timer_hw->timerawl;
}

// The test picture: into the VDC's RAM, then drawn.
static void w80Test() {
  vdcReset();
  edCase = true;
  static const char* const rows[] = {
    "<<<<<<< CHIMERA-64: 80 COLUMNS, THE SIDE BORDERS OPEN, SPRITES IN THEM >>>>>>>>",
    "12345678901234567890123456789012345678901234567890123456789012345678901234567890",
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ  abcdefghijklmnopqrstuvwxyz  0123456789",
    "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~",
    "",
    "The quick brown fox jumps over the lazy dog. THE QUICK BROWN FOX JUMPS OVER THE",
    "Pack my box with five dozen liquor jugs. Sphinx of black quartz, judge my vow.",
    "How vexingly quick daft zebras jump! TYPEWRITER Ww Mm  (left 8 | middle | right 8)",
    "",
    "The text is the VDC's (C128 80 columns): $D600 the register, $D601 its value.",
    "10 PRINT \"HELLO WORLD\": GOTO 10",
    "LIST",
  };
  for (uint r = 0; r < sizeof rows / sizeof rows[0]; r++) w80Text(0, r, rows[r]);
  char b[96];
  for (uint r = 13; r < 25; r++) {
    snprintf(b, sizeof b, "L%02u |   Row %02u: no badlines, the VIC idle, every pixel from the stream   | R%02u", r, r, r);
    w80Text(0, r, b);
  }
  w80DrawAll();
}

// Core 0: a C64 write when BA is HIGH, the RAM cache left alone (what the VIC sees, the CPU not).
static void c64Poke(uint16_t a, uint8_t v) {
  while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);
  const uint32_t t = timer_hw->timerawl;
  while (!(sio_hw->gpio_in & (1u << BA)) && timer_hw->timerawl - t < 60);
  if ((a >> 12) == 0xD) writeIOByte(a, v); else writeByte(a, v);
}

// Core 0, the CPU held: each line at cycle 12 the raster read back (cycles 13-14); at a sprite block's first line its pointers and Y; then $D016 = $C0 at cycle 56 and $C8 at 57
// (the side borders open), with $D011 at 55 before them in lines 47 and 49 (DEN off for all of line $30).
// Core 0: the VIC set up for the mode (the sprites' images and pointers to feedTable; what it had kept for
// w80Restore()).
static void w80VicApply();
static void edStart();
static void edStop();
static void edUnblink();
static void w80ColourRam(bool on);
static void w80Setup() {
  const uint32_t s1 = lastBusSample, s2 = stallBusSample;
  const bool st = lastReadStalled;
  w80B20 = readIOByte(0xD020);
  w80B21 = readIOByte(0xD021);
  w80D011 = readIOByte(0xD011) & 0x7Fu;
  w80D016 = readIOByte(0xD016) & 0xF7u;
  { const uint8_t v = readIOByte(0xD018);    // (the display state's own, $CC/$CE: only its case bit is the
    w80D018 = (v & 0xFCu) == 0xCCu ? (uint8_t)((w80D018 & ~2u) | (v & 2u)) : v; }   //   program's; else the 40's)
  for (uint i = 0; i < 6; i++) w80ProgSp[i] = (uint8_t)(readIOByte((uint16_t)(0xD000u + W80_SP_REGS[i])) & W80_PROG_SP);
  lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
  w80ProgPointers();
  w80Pointers(0);
  w80VicApply();
  edCase = w80D018 & 2u;
  if (!edKernal) {
    vdcSetOn(true);
  } else if (!edArmed) {                      // (else ESC X: the hook has done it)
    // At READY the KERNAL's IRQ blinks the cursor: it is put out first (edUnblink()), then the 80's copy of its cell
    // again (core 1's copy, w80Start(), may have caught it showing).
    const uint addr = (ram[0xD1] | ((uint)ram[0xD2] << 8)) + ram[0xD3];
    edUnblink();
    if (addr >= 0x0400u && addr < 0x07E8u) *vdcMem(((addr - 0x0400u) / 40u) * 80u + (addr - 0x0400u) % 40u) = ram[addr];
    edStart();
  }
}

// Core 0: the VIC's registers for the mode (again after the KERNAL's CINT, which would have set the VIC up for 40
// columns: its call is patched to a request for this).
// $D018 for the mode: the screen at $3000 (the pointers fed); in the display state (w80Flags 0x10) the characters at
// $3000 or $3800 too, bit 1 the case set's as a program expects (each fetch $37F8 or $3FF8 + the line: the stream).
static inline uint8_t w80D018Hw() { return (w80Flags & 0x10u) ? (uint8_t)(0xCCu | (w80D018 & 2u)) : (uint8_t)(0xC0u | (w80D018 & 0x0Fu)); }
static void w80VicApply() {
  c64Poke(0xD018, w80D018Hw());
  for (uint i = 0; i < 4; i++) {
    c64Poke((uint16_t)(0xD000 + 2 * (W80_SP0 + i)), (uint8_t)W80_SP_X[i]);
    c64Poke((uint16_t)(0xD001 + 2 * (W80_SP0 + i)), 255);
    static const uint8_t diag[4] = { 2, 7, 6, 5 };   // flag 4: red, yellow (left); blue, green (right)
    c64Poke((uint16_t)(0xD027 + W80_SP0 + i), (w80Flags & 4) ? diag[i] : 0);
  }
  for (uint i = 0; i < 6; i++) c64Poke((uint16_t)(0xD000u + W80_SP_REGS[i]), (uint8_t)(w80BoardSp(i) | w80ProgSp[i]));
  if (w80Disp()) for (uint i = 0; i < 1000u; i++) cartSram[W80_CELLCOL_OFFSET + i] |= 0x80u;   // (a CINT, the 40's)
  cartSram[W80_BORDER_OFFSET] = (vdcReg[39] & 2u) ? (uint8_t)(0x80u | w80OwnBorder()) : w80Disp() ? w80Paper() : 0u;
  c64Poke(0xD020, cartSram[W80_BORDER_OFFSET] & 0x0Fu);
  c64Poke(0xD021, cartSram[W80_BORDER_OFFSET] & 0x0Fu);   // the border's: line 50's job makes lines 51-250 white (white here, the rest
}                                             // of this frame's bottom border would flash white)

// The board's bits of W80_SP_REGS[i] (sprites 1-4).
static uint8_t w80BoardSp(uint i) {
  if (i == 0) return (w80Flags & 1) ? (uint8_t)(0x0Fu << W80_SP0) : 0;
  if (i != 1) return 0;
  uint msb = 0;
  for (uint k = 0; k < 4; k++) if (W80_SP_X[k] & 0x100) msb |= 1u << (W80_SP0 + k);
  return (uint8_t)msb;
}

// Core 0: the VIC as it was, and the sprite pointers (from the RAM cache).
static void w80Restore(bool swap) {
  if (!swap && ed80) edStop();
  if (!edArmed) vdcSetOn(false);
  c64Poke(0xD015, w80ProgSp[0]);              // (a program's sprites 0, 5, 6, 7 stay on)
  c64Poke(0xD011, w80D011);
  c64Poke(0xD016, (uint8_t)(w80D016 | 0x08u));
  c64Poke(0xD020, w80B20);
  c64Poke(0xD021, w80B21);
  c64Poke(0xD018, w80D018);
  if (w80Disp()) w80ColourRam(false);         // the 40 column screen's colours
}

static void w80Run() {
  w80Setup();
  const uint32_t s1 = lastBusSample, s2 = stallBusSample;
  const bool st = lastReadStalled;
  const uint8_t d011 = w80D011, d016 = w80D016;
  const bool sprites = w80Flags & 1, sides = w80Flags & 2;
  // !w80 probe: sprite 1 alone, one pixel wide (block 0's image, made so), Y 100, X stepped a frame at a time.
  const bool probe = w80Flags & 8;
  uint probeX = 0;
  if (probe) {
    feedTable[W80_SCREEN + 0x3F9u] = (uint8_t)(W80_SP_PTR0 + 1u);
    c64Poke(0xD003, 100);
    c64Poke(0xD002, 0);
    c64Poke(0xD010, 0);
    c64Poke(0xD015, 0x02);
    (void)readIOByte(0xD01F);
  }
  uint line = 999, missed = 0, restarts = 0;
  for (; w80Lines > 1u; w80Lines = w80Lines - 1u) {   // (read each line: 0 written over SWD stops it; 0 only
                                                     // once the results are in, below: the console waits for it)
    const uint next = line >= 311 ? 0 : line + 1u;
    while (vicCycle() == 12);
    while (vicCycle() != 12);
    const uint32_t at = dma_hw->ch[DMA_E].read_addr;
    const uint lo = readIOByte(0xD012), hi = readIOByte(0xD011);
    const uint got = ((hi & 0x80u) << 1) | lo;
    if (got != next && line != 999) {
      if (missed < W80_MISS_MAX) {
        ((uint16_t*)(cartSram + W80_MISS_OFFSET))[2 * missed] = (uint16_t)next;
        ((uint16_t*)(cartSram + W80_MISS_OFFSET))[2 * missed + 1] = (uint16_t)got;
      }
      missed++;
    }
    line = got;
    if (probe && line == W80_LINE0) {
      const uint8_t c = readIOByte(0xD01F);
      if (restarts >= 2 && probeX < 504) {
        cartSram[W80_HITS_OFFSET + probeX] = (c & 2) ? 1 : 0;
        probeX++;
      }
      if (restarts >= 1) {
        const uint x = probeX < 504 ? probeX : 0;
        writeIOByte(0xD002, (uint8_t)x);
        writeIOByte(0xD010, (uint8_t)((x >> 8) << 1));
      }
    }
    // One frame (the 50th from the start) of the DMA's place: the index of the byte now in the table.
    if (restarts == 50 && line < 312 && got == next)
      ((uint16_t*)(cartSram + W80_SEEN_OFFSET))[line] = (uint16_t)((at - (uint32_t)(uintptr_t)w80RingBase() - 1u - w80Rs()->base) & 4095u);
    if (sprites && line >= W80_SP_Y0 && line <= W80_SP_Y0 + 21u * W80_SP_BLOCKS && (line - W80_SP_Y0) % 21u == 0) {
      const uint blk = (line - W80_SP_Y0) / 21u;
      for (uint i = 0; i < 4; i++) {
        if (blk < W80_SP_BLOCKS && !i) w80Pointers(blk);
        writeIOByte((uint16_t)(0xD001 + 2 * (W80_SP0 + i)), blk < W80_SP_BLOCKS ? (uint8_t)line : 255);
      }
    }
    if (line == 47 || line == 49) writeAtCycle(55, 0xD011, (uint8_t)(line == 47 ? d011 & ~0x10u : d011 | 0x10u));
    else if (sides) writeAtCycle(56, 0xD016, (uint8_t)(d016 & ~0x08u));
    if (sides) {
      if (line == 47 || line == 49) writeIOByte(0xD016, (uint8_t)(d016 & ~0x08u));
      writeIOByte(0xD016, (uint8_t)(d016 | 0x08u));
      // With the side borders kept open, the border never closes again once line 51 opens it: above and below the
      // text the background ($D021) shows. So it is white only for lines 51-250: switched in the next line's
      // cycle 5 (in the horizontal blank, between the right side's text and the left side's).
      if (line == 50 || line == 250) writeAtCycle(5, 0xD021, line == 50 ? 1 : 0);
    }
    if (line == W80_LINE0) {                  // the stream from its start: between the fetches of cycles 57, 59
      w80RestartAt58();
      restarts++;
    }
  }
  w80Restore(false);
  lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
  w80Missed = missed;
  w80Restarts = restarts;
  w80Lines = 0;
}

// ---- !w80 on: the mode with the CPU running ----
// Every line at about cycle 40, vic_line's push is turned by DMA into copperDue and the boundary check, so core 0
// comes to copperBoundary() at its next instruction boundary (cycle 40-47) with no help from core 1 (which may be
// busy: the console). There it knows the line from the time since the last (a $D012 read to start, and once a
// frame as a check) and makes the line's writes, waiting for their cycles: the CPU loses those, as it would to VIC
// DMA (on lines 50-259 the sprites' DMA has it stopped from cycle 55 to 2 anyway). Core 1 only draws the text.
#define W80_RSEL_LINE 249                   // $D011 RSEL 0 here: the top and bottom borders stay open (see w80Boundary)
#define W80_CHECK_LINE 280                  // $D012 read again here: not this line, and the next trigger syncs (in the
                                            // bottom border: no line job, the reads made line 100's $D016 late)
#define W80_LINE_NS 63943u                  // a PAL line (63 cycles of 985248Hz)
static inline bool w80BlockLine(uint l) {
  return l >= W80_SP_Y0 && l <= W80_SP_Y0 + 21u * W80_SP_BLOCKS && (l - W80_SP_Y0) % 21u == 0;
}

static inline void boundaryRequest();
// Core 1, every cycle: the stream raced. The reader (DMA E's place in the ring, counted on as it goes round; at a
// restart, from the frame's base) and the writer, up to the ring's 4KB ahead of it, a raster line at a time:
// the line's bytes 0 but the text's 40 (lines 51-250), and the sides' 12 to the sprites' images. Fallen behind (core
// 1 busy for a lap: a frame shows stale lines) or the layout new: from just ahead of the reader again (w80QWrites counts those).
W80_OVL_PAIR(w80Cycle)
template <bool K816> static inline __attribute__((always_inline)) void w80CycleBody() {
  volatile W80Rs* const rs = w80Rs();
  const uint16_t* const ls = (const uint16_t*)(cartSram + W80_LS_OFFSET);
  uint8_t* const ring = w80RingBase();
  {
    const uint32_t now = timer_hw->timerawl, gap = now - rs->lastUs;
    rs->lastUs = now;
    if (gap > rs->maxGap && gap < 1000000u) rs->maxGap = gap;
    if (gap > 1000u) rs->gaps1 = rs->gaps1 + 1u;
    if (gap > 4000u) rs->gaps4 = rs->gaps4 + 1u;
  }
  const uint16_t rc = rs->restarts;           // (first: btRestart() sets the base and the address before it)
  const uint32_t base = rs->base;
  const uint r = (dma_hw->ch[DMA_E].read_addr - (uint32_t)(uintptr_t)ring) & 4095u;
  uint32_t k = rs->reader;
  bool reset = rs->reset;
  if (rc != rs->seen) {                       // restarted: the reader R - 1 bytes into the frame at BASE
    rs->seen = rc;
    const uint32_t a = base + 1u + ((r - base - 1u) & 4095u);
    if ((int32_t)(a - k) < 0) reset = true;   // (back: not where a frame's end would be)
    // The writer's frame must be this one or the next: else (its base set while no restarts came, at a show) every
    // frame's bytes would land out of step with the reader's (a column of the text shifted for good).
    if (rs->wbase != base && rs->wbase != base + ls[313]) reset = true;
    k = a;
  } else {
    k += (r - k) & 4095u;
  }
  rs->reader = k;
  const uint len0 = ls[313];
  uint32_t w = rs->writer, bw = rs->wbase;
  uint s = w80ScanPos;
  if (reset || (int32_t)(w - k) < 32 || (int32_t)(w - k) > 4096 || s > 312u) {
    const uint why = rs->reset ? 0u : reset ? 1u : (int32_t)(w - k) < 32 ? 2u : s > 312u ? 4u : 3u;
    rs->why[why] = rs->why[why] + 1u;
    rs->reset = 0;
    const uint32_t t = k + 64u;
    uint32_t b = base;                        // (whole frames on from the last restart's base: none since, at a show)
    uint i = t - b;
    if (i >= len0) { const uint f = i / len0; b += f * len0; i -= f * len0; }
    for (s = 0; s < 313u && ls[s] < i; s++) tight_loop_contents();
    if (s > 312u) { s = 0; b += len0; }
    w = b + ls[s];
    bw = b;
    w80QWrites = w80QWrites + 1u;
  }
  const uint len = ls[s + 1u] - ls[s];
  if ((int32_t)(w + len + 16u - k) <= 4096) {   // (one line a call: ~3us)
    for (uint j = 0; j < len; j++) ring[(w + j) & 4095u] = 0;
    const uint line = (W80_LINE0 + s) % 312u;
    if (line >= 51u && line <= 250u) {
      const uint y = line - 51u;
      uint8_t out[W80_W];
      w80LineBits(y, out);
      const uint m = bw + ((const uint16_t*)(cartSram + W80_LB_OFFSET))[y];
      for (uint j = 0; j < 40u; j++) ring[(m + j) & 4095u] = out[6u + j];
      if (!rs->probe) w80SidesOut(y, out);
    }
    w80Renders = w80Renders + 1u;
    w += len;
    if (++s > 312u) { s = 0; bw += len0; }
  }
  rs->writer = w;
  rs->wbase = bw;
  w80ScanPos = (uint16_t)s;
}

// ---- The VDC: C128 8563 registers at $D600 (select; reads: status) and $D601 (the register) ----
static inline uint vdcUpdate() { return ((uint)vdcReg[18] << 8) | vdcReg[19]; }
static inline void vdcSetUpdate(uint a) { vdcReg[18] = (uint8_t)((a >> 8) & 0x3Fu); vdcReg[19] = (uint8_t)a; }

// The top and bottom border's colour (line 262's job, W80_BORDER_OFFSET). The mode keeps the vertical border open (the side borders' opening needs it
// open by line 51), so lines 251-50 are background: $D021 there (and $D020 at their sides) this colour, a sprite
// can still show there. R39 bit 1 clear (!w80 border on, the default): the 80 columns' paper ($D020 written too, a
// C128's VDC has its background there); set (off, settings.col80Border): the C64's own $D020 (read at line 262, so
// a program's POKE 53280 shows from the next frame; switched to it, the one $D020 had before the 80 columns).

// The rest of a register's read or write, at the end with the late code (the code after this mustn't move): the characters at
// $2000-$3FFF (w80font.h), R22, and the blocks (R30).
__attribute__((section(".vicfeed_late"), noinline)) static uint8_t vdcReadLate(uint r);
__attribute__((section(".vicfeed_late"), noinline)) static void vdcCharPut(uint8_t v);
__attribute__((section(".vicfeed_late"), noinline)) static void vdcBlock(uint8_t v);

static uint8_t vdcRegRead(uint r) {
  if (r == 31 && !(vdcReg[18] & (W80_CHARS >> 8))) {   // the RAM at the update address, which then moves on
    const uint a = vdcUpdate();
    const uint8_t v = *vdcMem(a);
    vdcSetUpdate(a + 1u);
    return v;
  }
  return vdcReadLate(r);
}

static void vdcRegWrite(uint r, uint8_t v) {
  if (r >= sizeof vdcReg) return;
  vdcReg[r] = v;
  if (r == 31) {
    if (vdcReg[18] & (W80_CHARS >> 8)) { vdcCharPut(v); return; }
    const uint a = vdcUpdate();
    *vdcMem(a) = v;
    vdcSetUpdate(a + 1u);
  } else if (r == 30) {
    vdcBlock(v);
  }
}

// ---- The KERNAL's screen editor, done by the board (80 x 25 on the VDC's screen) ----
// The patched KERNAL (edPatches) hands each character to print to $D6F9 (at $E716, so CHROUT to the screen), RETURN
// in its input loop to $D6FA, and reads the input line back from $D6FB, one character a time (0: its end). The
// KERNAL's own loop waits for the keys (JiffyDOS's key handling stays). The editor keeps the C64's zero page as the
// KERNAL does ($D3 column, $D6 row, $C7 reverse, $D4 quote mode, $D8 inserts), so programs that read or set them
// (POS, PLOT, POKE 211/214) work. $D1/$D2 stay $0400: the KERNAL's IRQ still blinks its cursor in the 40 column
// screen's first line (hidden), never past it into a program.
static inline void zpSet(uint a, uint8_t v) { ram[a] = v; }

// Core 0, at a switch between the screens: the KERNAL's blinking cursor out. If it is showing ($CF = 1) the character
// under it ($CE) goes back where the pointers say, and $CF = 0. Otherwise its cell stays reversed (the other screen's
// editor never comes back to it), and with $CF left at 1 for the new place the KERNAL's blink runs inverted there:
// RETURN then "restores" a reverse cell (the cursor left behind).
static void edUnblink() {
  if (!ram[0xCF]) return;
  const uint addr = (ram[0xD1] | ((uint)ram[0xD2] << 8)) + ram[0xD3];
  if (addr >= 0x0400u && addr < 0x07E8u) {
    ram[addr] = ram[0xCE];
    c64Poke((uint16_t)addr, ram[0xCE]);
  }
  ram[0xCF] = 0;
}

static void edZeroPage() {
  zpSet(0xD1, 0x00); zpSet(0xD2, 0x04);       // the KERNAL's line pointers: harmless
  zpSet(0xF3, 0x00); zpSet(0xF4, 0xD8);
  zpSet(0xD5, 79);                            // the line's length
}

static inline uint8_t* edCell(uint row, uint col) { return vdcMem(vdcScreen() + row * 80u + col); }
static inline uint8_t* edAttr(uint row, uint col) { return vdcMem(vdcAttrs() + row * 80u + col); }

// Core 0, in the CPU's write (CHROUT): kept short, or the line's VIC writes come too late (white flashes). The
// screen and attributes are each one block of cartSram unless they cross the VDC's $3000 (then byte by byte).
// A scroll or clear (4KB) from flash took more than a line now and then: a line's job missed (a line of the border's
// colour while typing). In blocks of 256, with the line's job and the 1MHz plan made between them when due.
extern volatile bool w65Turbo;                // emulator.cpp
void w80PlanRun();                            // 6502/m65jit.cpp (SRAM; the 65816's copy at its address)
static void edYield() {
  if (!w80On || w80SetupReq) return;         // (not in a setup's own clear: copperBoundary() would run it again)
  if (copperDue) copperBoundary();
  if (!w65Turbo && (w80PlanN || w80Plan2Op || w80Plan3Op[0])) w80PlanRun();
}
void w80Yield() { edYield(); }                // cart/easyflash.cpp: between the pieces of a bank's copy
static void edMove(uint to, uint from, uint n) {
  while (n) {                                 // (to below from: block by block upwards is a memmove)
    const uint k = n < 256u ? n : 256u;
    if (vdcFlat(to, k) && vdcFlat(from, k)) memmove(vdcMem(to), vdcMem(from), k);
    else for (uint i = 0; i < k; i++) *vdcMem(to + i) = *vdcMem(from + i);
    to += k; from += k; n -= k;
    edYield();
  }
}
static void edFill(uint to, uint8_t v, uint n) {
  while (n) {
    const uint k = n < 256u ? n : 256u;
    if (vdcFlat(to, k)) memset(vdcMem(to), v, k);
    else for (uint i = 0; i < k; i++) *vdcMem(to + i) = v;
    to += k; n -= k;
    edYield();
  }
}

// The C64's logical lines: a row that printing wrapped into goes on from the row above (two rows at most).
static inline uint8_t* edLink() { return cartSram + W80_LINK_OFFSET; }

static void edScroll() {
  const uint scr = vdcScreen(), att = vdcAttrs();
  memmove(edLink(), edLink() + 1, 24);
  edLink()[24] = 0;
  edMove(scr, scr + 80u, 24u * 80u);
  edMove(att, att + 80u, 24u * 80u);
  edFill(scr + 24u * 80u, 32, 80);
  edFill(att + 24u * 80u, ram[0x286] & 0x0Fu, 80);
}

static void edClear() {
  memset(edLink(), 0, 25);
  edFill(vdcScreen(), 32, 2000);
  edFill(vdcAttrs(), ram[0x286] & 0x0Fu, 2000);
}

// PETSCII to a screen code (the C64's mapping); 0xFF: none (a control character).
static uint edScreenCode(uint c) {
  if (c == 0xFFu) return 0x5Eu;                 // pi
  if (c >= 0x20u && c < 0x40u) return c;
  if (c >= 0x40u && c < 0x60u) return c - 0x40u;
  if (c >= 0x60u && c < 0x80u) return c - 0x20u;
  if (c >= 0xA0u && c < 0xC0u) return c - 0x40u;
  if (c >= 0xC0u) return c - 0x80u;
  return 0xFFu;
}

static int edColour(uint c) {
  static const uint8_t K[16] = { 0x90, 0x05, 0x1C, 0x9F, 0x9C, 0x1E, 0x1F, 0x9E, 0x81, 0x95, 0x96, 0x97, 0x98, 0x99,
                                 0x9A, 0x9B };
  for (int i = 0; i < 16; i++) if (K[i] == c) return i;
  return -1;
}

// INST. (In a section of its own, and edOut()'s nops: the 80 columns' code after edOut() stays where it was.)
static __attribute__((section(".flashdata.edInsert"), noinline)) bool edInsert(uint row, uint col) {
  if (*edCell(row, 79) != 32) return false;
  for (uint i = 79; i > col; i--) { *edCell(row, i) = *edCell(row, i - 1u); *edAttr(row, i) = *edAttr(row, i - 1u); }
  *edCell(row, col) = 32;
  return true;
}

// The C64's screen editor's CHROUT ($E716), for 80 columns.
static void edOut(uint c) {
  uint col = ram[0xD3], row = ram[0xD6];
  if (col > 79u) col = 79u;
  if (row > 24u) row = 24u;
  zpSet(0xD0, 0);
  zpSet(0xD7, (uint8_t)c);
  bool quote = ram[0xD4], rvs = ram[0xC7];
  uint ins = ram[0xD8];
  auto down = [&]() { if (row < 24u) row++; else edScroll(); };
  auto put = [&](uint sc) {
    if (rvs) sc |= 0x80u;
    if (ins) ins--;
    *edCell(row, col) = (uint8_t)sc;
    *edAttr(row, col) = ram[0x286] & 0x0Fu;
    if (++col == 80u) {                       // wrapped: the next row goes on from this one (unless it already did)
      const bool cont = edLink()[row];
      col = 0; down();
      edLink()[row] = !cont;
    }
  };
  const uint sc = edScreenCode(c);
  if (c == 0x0Du || c == 0x8Du) {           // to the row after this logical line, a line of its own
    while (row < 24u && edLink()[row + 1u]) row++;
    col = 0; down();
    edLink()[row] = 0;
    rvs = false; quote = false; ins = 0;
  } else if (sc != 0xFFu) {
    if (c == 0x22u) quote = !quote;
    put(sc);
  } else if ((ins && c != 0x94u) || (quote && c != 0x14u)) {   // (INST again makes more room, as on the C64)
    const bool was = rvs;                     // a control character as the C64 shows it in quotes: reversed
    rvs = true;
    put((c & 0x80u) ? c - 0x40u : c);
    rvs = was;
  } else {
    switch (c) {
      case 0x11: down(); break;
      case 0x91: if (row) row--; break;
      case 0x1D: if (++col == 80u) { col = 0; down(); } break;
      case 0x9D: if (col) col--; else if (row) { row--; col = 79u; } break;
      case 0x13: row = 0; col = 0; break;
      case 0x93: edClear(); row = 0; col = 0; break;
      case 0x12: rvs = true; break;
      case 0x92: rvs = false; break;
      case 0x0E: case 0x8E:                   // the case set: $D018 bit 1, as the KERNAL does (core 0 reads it back
        edCase = c == 0x0Eu;                  //   each frame: SHIFT + C= and POKEs too)
        w80D018 = (uint8_t)((w80D018 & ~2u) | (edCase ? 2u : 0));
        writeIOByte(0xD018, w80D018Hw());
        break;
      case 0x08: zpSet(0x291, 0x80); break;
      case 0x09: zpSet(0x291, 0x00); break;
      case 0x14:                              // DEL: the rest of the line one left
        if (col) {
          col--;
          for (uint i = col; i < 79u; i++) { *edCell(row, i) = *edCell(row, i + 1u); *edAttr(row, i) = *edAttr(row, i + 1u); }
          *edCell(row, 79) = 32;
        } else if (row) {
          row--; col = 79u; *edCell(row, 79) = 32;
        }
        break;
      case 0x94:                              // INST: room at the cursor (if the line's last is free)
        if (edInsert(row, col)) ins++;
        break;
      default: {
        const int k = edColour(c);
        if (k >= 0) zpSet(0x286, (uint8_t)k);
      }
    }
  }
  zpSet(0xD3, (uint8_t)col);
  zpSet(0xD6, (uint8_t)row);
  zpSet(0xC7, rvs ? 0x12 : 0);
  zpSet(0xD4, quote ? 1 : 0);
  zpSet(0xD8, (uint8_t)ins);
  edZeroPage();
  __asm volatile("b 1f\n .space 82\n1:");   // (skipped: edOut() stays as long as it was)
}

// RETURN in the KERNAL's input loop ($E602): the logical line (one or two rows) to give to CHRIN. From where the
// input began ($C9/$CA, set by CHRIN) if that is in this line, else from its start; up to its last non-space.
static void edReturn() {
  uint row = ram[0xD6] > 24u ? 24u : ram[0xD6];
  while (row && edLink()[row]) row--;
  const uint rows = (row < 24u && edLink()[row + 1u]) ? 2u : 1u;
  uint end = rows * 80u;
  while (end > 1u && (*edCell(row + (end - 1u) / 80u, (end - 1u) % 80u) & 0x7Fu) == 32) end--;
  uint start = 0;
  const uint c9 = ram[0xC9];
  if (!(c9 & 0x80u) && c9 >= row && c9 < row + rows && ram[0xCA] < 80u) start = (c9 - row) * 80u + ram[0xCA];
  edRow = (uint8_t)row;
  edPos = (uint8_t)start;
  edEnd = (uint8_t)(start < end ? end : start);
  zpSet(0xD0, 79);                            // the KERNAL's 'reading the screen' flag
  zpSet(0xD4, 0);
  zpSet(0xD3, (uint8_t)(start % 80u));
  zpSet(0x292, 0);
}

// The input line's next character ($E63A), as the KERNAL turns screen codes back into PETSCII; 0 at its end (the
// cursor then on the line's last row, so the KERNAL's RETURN goes on below it).
static uint8_t edFetch() {
  if (edPos >= edEnd) { zpSet(0xD6, (uint8_t)(edRow + (edEnd ? (edEnd - 1u) / 80u : 0))); return 0; }
  const uint sc = *edCell(edRow + edPos / 80u, edPos % 80u);
  edPos++;
  zpSet(0xD3, (uint8_t)(edPos % 80u));
  uint a = sc & 0x3Fu;
  if (sc & 0x40u) a |= 0x80u;
  if (!(sc & 0x80u) || !ram[0xD4]) { if (!(sc & 0x20u)) a |= 0x40u; }
  if (a == 0x22u) zpSet(0xD4, ram[0xD4] ^ 1u);
  return (uint8_t)(a ? a : 0x40u);
}

// The patches: CHROUT to the screen (the hook goes on to its end), RETURN, the input line, clear screen, PLOT (no 40
// column line pointers), SCREEN (80 x 25), CINT's VIC set up (a request to put the mode's back), the blink's colour. Each checked against
// the stock KERNAL's bytes (JiffyDOS has the same there) before it goes in.
struct EdPatch { uint16_t a; uint8_t n; uint8_t was[3]; uint8_t b[8]; };
static const EdPatch ED_PATCHES[] = {
  { 0xE721, 3, { 0xA4, 0xD3, 0xA5 }, { 0x4C, 0xA8, 0xE6 } },                          // JMP $E6A8 (CHROUT's end)
  { 0xE602, 6, { 0xA4, 0xD5, 0x84 }, { 0x8D, 0xFA, 0xD6, 0x4C, 0x3A, 0xE6 } },        // STA $D6FA: JMP $E63A
  { 0xE63A, 8, { 0xA4, 0xD3, 0xB1 }, { 0xAD, 0xFB, 0xD6, 0xF0, 0x1E, 0x4C, 0x74, 0xE6 } },  // LDA $D6FB: BEQ $E65D: JMP $E674
  { 0xE544, 6, { 0xAD, 0x88, 0x02 }, { 0xA9, 0x93, 0x8D, 0xF9, 0xD6, 0x60 } },        // LDA #$93: STA $D6F9: RTS
  { 0xE510, 3, { 0x20, 0x6C, 0xE5 }, { 0xEA, 0xEA, 0xEA } },
  { 0xE505, 2, { 0xA2, 0x28, 0xA0 }, { 0xA2, 0x50 } },                                // LDX #80
  { 0xE518, 3, { 0x20, 0xA0, 0xE5 }, { 0x8D, 0xFC, 0xD6 } },                          // STA $D6FC
  // The IRQ's cursor blink (in the 40 column screen's first line, hidden): not its colour RAM store, which in the
  // display state would show (each 8 x 8 cell's colour is the colour RAM's): $EA1C's STA ($F3),Y.
  { 0xEA21, 2, { 0x91, 0xF3, 0x60 }, { 0xEA, 0xEA } },                                // NOP: NOP
};
// CHROUT's hook, in both screens: LDA $D6FD: NOP for LDA #0: STA $D0 (the board clears $D0; the character is in $D7).
static const EdPatch ED_HOOK = { 0xE71D, 4, { 0xA9, 0x00, 0x85 }, { 0xAD, 0xFD, 0xD6, 0xEA } };

// CTRL + <-'s code in the KERNAL's CTRL table: ESC, $1B, as a C128's ESC key (<- is where it has it), so a program
// reading the keyboard has one code to look for. It was $06, as CTRL + F's.
#define ED_ESCKEY 0xECB1u                   // $EC78 + key 57

static bool edPatchesFit() {
  for (const EdPatch& p : ED_PATCHES)
    for (uint i = 0; i < 3; i++) if (romKernal[p.a - 0xE000u + i] != p.was[i]) return false;
  for (uint i = 0; i < 3; i++) if (romKernal[ED_HOOK.a - 0xE000u + i] != ED_HOOK.was[i]) return false;
  return true;
}

static void edPatch(bool on) {
  uint k = 0;
  for (const EdPatch& p : ED_PATCHES)
    for (uint i = 0; i < p.n; i++, k++) {
      uint8_t* const r = &romKernal[p.a - 0xE000u + i];
      if (on) { edSave[k] = *r; *r = p.b[i]; } else *r = edSave[k];
    }
  jitRomChanged = true;
}

static void edHookSet(bool on) {
  for (uint i = 0; i < ED_HOOK.n; i++) {
    uint8_t* const r = &romKernal[ED_HOOK.a - 0xE000u + i];
    if (on) { edHookSave[i] = *r; *r = ED_HOOK.b[i]; } else *r = edHookSave[i];
  }
  uint8_t* const key = &romKernal[ED_ESCKEY - 0xE000u];
  if (on) { edHookSave[4] = *key; if (*key == 0x06u) *key = 0x1Bu; } else *key = edHookSave[4];
  edArmed = on;
  edEsc = false;
  jitRomChanged = true;
}

// Core 0: to the 80 column screen's editor (the 40's zero page kept), or back. In ESC X's CHROUT they're done
// before it goes on past the hook: the 80's JMP to the end is in or out by then.
static const uint8_t ED_ZP40[] = { 0xD1, 0xD2, 0xD3, 0xD5, 0xD6, 0xF3, 0xF4 };   // and $D9-$F2 (the line links)
static void ed80Enter() {
  edUnblink();
  uint k = 0;
  for (const uint8_t a : ED_ZP40) ed40[k++] = ram[a];
  for (uint a = 0xD9; a <= 0xF2; a++) ed40[k++] = ram[a];
  edPatch(true);
  zpSet(0xD3, ed80Pos[0]); zpSet(0xD6, ed80Pos[1]);
  zpSet(0xCA, ed80Pos[0]); zpSet(0xC9, ed80Pos[1]);  // an input line from here
  edZeroPage();
  ed80 = true;
}
static void ed80Leave() {
  edUnblink();
  ed80Pos[0] = ram[0xD3] > 79u ? 79u : ram[0xD3];
  ed80Pos[1] = ram[0xD6] > 24u ? 24u : ram[0xD6];
  edPatch(false);
  uint k = 0;
  for (const uint8_t a : ED_ZP40) zpSet(a, ed40[k++]);
  for (uint a = 0xD9; a <= 0xF2; a++) zpSet(a, ed40[k++]);
  zpSet(0xCA, ram[0xD3]); zpSet(0xC9, ram[0xD6]);
  ed80 = false;
}

// (These are in their own section, after all the flash code (ld/): anything more in front of the line jobs' code moves it,
// and late line jobs came with that: tools/midi80.py's off+irq.)
#define VIC_LATE __attribute__((section(".vicfeed_late"), noinline))
#define VIC_LATE_RO __attribute__((section(".vicfeed_late_ro")))
VIC_LATE static bool swapAsk();               // ESC T: Chimera-VT in place of the program, and back (at the end)
VIC_LATE static bool swapBack();
VIC_LATE static uint8_t swapRead(uint lo);
VIC_LATE static void swapWrite(uint lo, uint8_t v);
VIC_LATE static void swapInit();

// Core 0, CHROUT's hook (a read of $D6FD): the character to the 80's editor, or left for the 40's. ESC X swaps them
// (the X not printed: the 40's then sees $00, nothing).
static void edHook() {
  const uint8_t c = ram[0xD7];
  if (edEsc && (c & 0x7Fu) == 'X') {
    edEsc = false;
    if (ed80) ed80Leave(); else ed80Enter();
    zpSet(0xD7, 0);
    zpSet(0xD0, 0);
    return;
  }
  if ((edEsc && (c & 0x7Fu) == 'T' && swapAsk()) || (!c && swapBack())) {
    edEsc = false;
    zpSet(0xD7, 0);
    zpSet(0xD0, 0);
    return;
  }
  // ESC: PRINT CHR$(27), CTRL + :, or CTRL + <- (ED_ESCKEY). (RUN/STOP's $03 not: RUN/STOP has too many other uses.)
  edEsc = c == 0x1Bu;
  if (ed80) edOut(c); else zpSet(0xD0, 0);
}

// Core 0 (setup, !w80 on): the hook in, the 80 column screen first, its cursor where the 40's was.
static void edStart() {
  ed80Pos[0] = ram[0xD3] > 79u ? 79u : ram[0xD3];
  ed80Pos[1] = ram[0xD6] > 24u ? 24u : ram[0xD6];
  vdcSetOn(true);
  edHookSet(true);
  ed80Enter();
}

// Core 0 (!w80 off on the 80 column screen): its editor out, the text's first 40 columns back on the 40 column
// screen. (The hook: edHookSet(false), after.)
static void edStop() {
  edUnblink();
  edPatch(false);
  ed80 = false;
  for (uint r = 0; r < 25; r++)
    for (uint c = 0; c < 40; c++) {
      const uint8_t v = *edCell(r, c);
      ram[0x0400u + r * 40u + c] = v;
      c64Poke((uint16_t)(0x0400u + r * 40u + c), v);
    }
  uint col = ram[0xD3], row = ram[0xD6] > 24u ? 24u : ram[0xD6];
  if (col > 39u) col = 39u;
  const uint line = 0x0400u + row * 40u;
  zpSet(0xD3, (uint8_t)col);
  zpSet(0xD1, (uint8_t)line); zpSet(0xD2, (uint8_t)(line >> 8));
  zpSet(0xF3, (uint8_t)line); zpSet(0xF4, (uint8_t)(0xD8u + ((line - 0x0400u) >> 8)));
  zpSet(0xD5, 39);
  for (uint r = 0; r < 25; r++) zpSet(0xD9 + r, (uint8_t)(0x80u | ((0x0400u + r * 40u) >> 8)));
}

void ciaQuiesce() {
  if (!reuBaPcReg) {                          // no feed: the BA monitor is where it always was (before any REU DMA)
    reuBaPcReg = &emulatorPIO->sm[sm + 1].addr;
    reuBaKnownPC = (uint)bmPioOffsetSM1 + ba_monitor_offset_BA_low;
  }
  for (uint16_t cia = 0xDC00; cia <= 0xDD00; cia += 0x100) {
    writeIOByte(cia + 0x0D, 0x7F); waitWriteCompleted();   // ICR: clear all mask bits
    writeIOByte(cia + 0x0E, 0x00); waitWriteCompleted();   // CRA: timer A stopped
    writeIOByte(cia + 0x0F, 0x00); waitWriteCompleted();   // CRB: timer B stopped
    (void)readIOByte(cia + 0x0D);                          // acknowledge: _IRQ/_NMI released
  }
}

// emulator.cpp: a read of $D6xx with the mode on.
// Core 0, before the CPU starts (vicFeedBoot(), settings.col80): the mode made ready with the 40 column screen
// "showing" (CHROUT's hook in, the VDC at $D600: as after ESC X to the 40's), and CINT's JSR $E5A0 (the VIC's set up)
// made STA $D6FC, which tells the board CINT is running: w80BootCintNow().
extern bool USE_65816;
static void w80BootArm() {
  if (!edPatchesFit()) { LOG("80 columns at boot: this KERNAL's screen editor isn't the C64's\n"); return; }
  vdcReset();
  memset(edLink(), 0, 25);
  edCase = false;
  edKernal = true;
  w80Flags = 3;
  vdcSetOn(true);
  edHookSet(true);
  uint8_t* const r = &romKernal[0xE518u - 0xE000u];
  memcpy(w80BootSave, r, 3);
  r[0] = 0x8D; r[1] = 0xFC; r[2] = 0xD6;
  jitRomChanged = true;
  w80BootCint = true;
  copperOn = true;                            // core 1's copperCycle(): the display once the 80's editor is in
}

// Core 0, in the CPU's write of $D6FC from the first CINT: $E518 put back; what JSR $E5A0 would have done (the
// devices, the VIC's registers from the KERNAL's table); a clean 40 column screen and its editor's zero page for
// ESC X later (as CINT would leave them); then the 80's editor in, synchronously (as ESC X does): the rest of CINT
// clears the 80 column screen, and SCREEN says 80. Core 1 then puts the display up (copperCycle(): w80Swap()).
static void w80BootCintNow() {
  w80BootCint = false;
  memcpy(&romKernal[0xE518u - 0xE000u], w80BootSave, 3);
  jitRomChanged = true;
  zpSet(0x9A, 3);
  zpSet(0x99, 0);
  for (uint i = 0; i < 0x2Fu; i++) c64Poke((uint16_t)(0xD000u + i), romKernal[0xECB9u - 0xE000u + i]);
  if (!w80CartFits()) {   // an FC3 was attached after w80BootArm(): its banks fill cartSram
    edHookSet(false);
    vdcSetOn(false);
    copperOn = false;
    LOG("80 columns at boot: off (the FC3's banks use their memory)\n");
    return;
  }
  for (uint i = 0; i < 1000u; i++) {
    ram[0x0400u + i] = 0x20;
    c64Poke((uint16_t)(0x0400u + i), 0x20);
    c64Poke((uint16_t)(0xD800u + i), 0x0E);
    colourRAM[i] = 0xFE;                      // (what w80ColourRam() puts back: else black text on the first 40 column screen)
  }
  ed80Pos[0] = 0; ed80Pos[1] = 0;
  ed80Enter();
  // The 40's zero page as ed80Enter() keeps it (ED_ZP40, then $D9-$F2): home, line length 39, the line links.
  static const uint8_t zp40[7] = { 0x00, 0x04, 0, 39, 0, 0x00, 0xD8 };
  memcpy(ed40, zp40, sizeof zp40);
  for (uint r = 0; r < 26; r++) ed40[7 + r] = (uint8_t)(0x80u | ((0x0400u + r * 40u) >> 8));
  LOG("80 columns at boot: from CINT\n");
}

static void edLineFirst();
#include "6502/w80plan.h"                     // w80BusGateBody()
// A read's value is worked out before its bus cycle, and after turbo.h's gate (w80BusGateBody()) let it go. So the bus
// is looked at again here: the editor's work at $D6FD took CHROUT's read into the $D016 pair's cycle about 1 line in
// 500, and the side borders closed for that line (tools/c64test.py: w80print). From cycle 46, not 54: this is
// flash code, and a cache miss on the way back takes a few cycles. At 1MHz the core queues the pair itself.
static void __attribute__((noinline)) vdcReadGate() {
  if (w65Turbo && w80TurboRate && w80PairArmed()) w80BusGateBody(46);
}
static uint8_t vdcReadValue(uint lo);
uint8_t vdcRead(uint16_t addr) {
  const uint8_t v = vdcReadValue(addr & 0xFFu);
  vdcReadGate();
  return v;
}
static uint8_t vdcReadValue(uint lo) {
  if (lo >= 0xF0u) {
    if (lo == 0xFDu && edArmed) { if (ed80) edLineFirst(); edHook(); return 0; }   // (CHROUT: see edLineFirst())
    if (lo >= 0xF5u && lo <= 0xF8u) return swapRead(lo);
    return lo == 0xFBu && ed80 ? edFetch() : 0xFFu;
  }
  if (!(lo & 1u)) {                           // status: ready, the vertical blank, version 1
    const uint l = w80Line;
    return (uint8_t)(0x80u | ((l >= 251u || l < 51u) ? 0x20u : 0) | 1u);
  }
  return vdcRegRead(vdcSel);
}

// Before the editor's work at $D6FD (CHROUT's hook, a read) and $D6F9/$D6FA (CLR, RETURN): the line's jobs first if
// they're due, or due before the work could be over (before the trigger's cycle it is waited for: the work then
// starts after the line's plan, ~46us before the next trigger). This code runs from flash: after a while without it,
// its cache misses took up to 36us (a CHROUT from cycle 6 ended at 42), and the line's job then came after cycle 55,
// too late for its $D016 pair (a line of the border's colour across the side borders while typing). The cost: up to
// a line a character. The CPU's access is out already: as a hold.
// At 1MHz the line's job only plans its writes, which the 1MHz core makes between its ops (w80PlanRun()): those are
// made here too, before the work (which would have the core miss the plan's cycle: the same line, silently).
// In the wait for the trigger too: the line before's plan may have a write left for this line's cycle 5 or 8. Missed, it was
// made a line late, and in a badline the $D016 pair after it as well: both lines' side borders closed, and the next line's
// job skipped (frequent interrupts brought CHROUT to that cycle more often: tools/midi80.py's off+irq).
static void edLineFirst() {
  if (!w80On) return;
  const uint32_t t0 = timer_hw->timerawl;
  bool wait = vicCycle() < cartSram[W80_TRIGCYC_OFFSET];
  for (;;) {
    if (copperDue) { copperBoundary(); wait = false; }   // (a badline's groups take it into the next line: its trigger too)
    const bool plan = !w65Turbo && (w80PlanN | w80Plan2Op | w80Plan3Op[0]);
    if (plan) w80PlanRun();
    __asm volatile("b 1f\n .space 4\n1:");   // skipped: the flash code after this stays where it was (the 1MHz line jobs' timing)
    const uint32_t t = timer_hw->timerawl - t0;
    if (t >= 200u || !(plan || (wait && t < 70u))) return;
  }
}

// R39's bits 2 and 3: the text in its own colours (!w80 colour), and the colour cells (!w80 cells). The settings' at first
// and with those commands; between them a program's to change, over ESC X too (w80ColoursAsR39()).
#define R39_COLOUR 4u
#define R39_CELLS 8u
VIC_LATE static void w80SettingColours();
VIC_LATE static bool w80CellsAsR39();
VIC_LATE static void w80ColoursAsR39();
VIC_LATE static void w80CintAgain();

// emulator.cpp: a write to $D6xx with the mode on (it has been made on the bus too).
void vdcWrite(uint16_t addr, uint8_t v) {
  const uint lo = addr & 0xFFu;
  if (lo >= 0xF0u) {
    if (lo == 0xFCu && w80BootCint) { w80SettingColours(); swapInit(); w80BootCintNow(); return; }
    if (lo == 0xF7u || lo == 0xF8u) { swapWrite(lo, v); return; }
    if (!ed80) return;
    if (lo == 0xF9u || lo == 0xFAu) edLineFirst();
    if (lo == 0xF9u) edOut(v);
    else if (lo == 0xFAu) edReturn();
    else if (lo == 0xFCu) w80CintAgain();
    return;
  }
  if (!(lo & 1u)) vdcSel = v & 0x3Fu;
  else vdcRegWrite(vdcSel, v);
  __asm volatile("b 1f\n .space 102\n1:");   // skipped (as in w80SidesAll())
}

// The side borders' $D016 pair in turbo, by DMA: vic_line's second state machine pushes in cycle 55 of every line
// (thrown away: channel A), then the count at W80_PAIRN_OFFSET goes to channel C's trigger (B): 0 is none, 2 queues the
// two bus words at W80_PAIROP_OFFSET, and the bus program does them in cycles 56 and 57. Each line's job
// (w80Boundary()) sets both.
#define W80_PAIROP_OFFSET 0xC1E8u           // cartSram: uint32_t[2] (8 byte aligned there: channel C's read ring)
static inline void w80PairN(uint32_t n) { *(volatile uint32_t*)(cartSram + W80_PAIRN_OFFSET) = n; }
static void w80PairStop() {
  w80PairN(0);
  pio_sm_set_enabled(idlePIO, W80_PAIR_SM, false);
  const uint32_t mask = (1u << DMA_PAIR_A) | (1u << DMA_PAIR_B) | (1u << DMA_PAIR_C);
  dma_hw->abort = mask;
  while (dma_hw->abort & mask) tight_loop_contents();
  pio_sm_clear_fifos(idlePIO, W80_PAIR_SM);
}
static void w80PairStart() {                  // (before the trigger's own start, which clears the flag both wait for)
  w80PairStop();
  dma_channel_config c = dma_channel_get_default_config(DMA_PAIR_C);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, true);
  channel_config_set_write_increment(&c, false);
  channel_config_set_ring(&c, false, 3);
  channel_config_set_high_priority(&c, true);
  dma_channel_configure(DMA_PAIR_C, &c, &emulatorPIO->txf[sm], cartSram + W80_PAIROP_OFFSET, 2, false);
  c = dma_channel_get_default_config(DMA_PAIR_B);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_high_priority(&c, true);
  channel_config_set_chain_to(&c, DMA_PAIR_A);
  dma_channel_configure(DMA_PAIR_B, &c, &dma_hw->ch[DMA_PAIR_C].al1_transfer_count_trig, cartSram + W80_PAIRN_OFFSET, 1, false);
  c = dma_channel_get_default_config(DMA_PAIR_A);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_high_priority(&c, true);
  channel_config_set_dreq(&c, pio_get_dreq(idlePIO, W80_PAIR_SM, false));
  channel_config_set_chain_to(&c, DMA_PAIR_B);
  dma_channel_configure(DMA_PAIR_A, &c, &idleSink, &idlePIO->rxf[W80_PAIR_SM], 1, true);
  pio_sm_restart(idlePIO, W80_PAIR_SM);
  pio_sm_exec(idlePIO, W80_PAIR_SM, pio_encode_jmp(w80LineOffset));
  pio_sm_set_enabled(idlePIO, W80_PAIR_SM, true);
}

// The REU's bus functions: with the 80 columns' line jobs done in between (6502/w80plan.h: w80ReuSlotBody()) while the
// trigger runs, else emulator.cpp's own.
extern void (*pReuWriteFunction)(uint16_t, uint8_t);
extern void (*pReuReadReqFunction)(uint16_t);
void writeToC64(uint16_t, uint8_t);
void readFromC64(uint16_t);
void w80ReuWrite(uint16_t, uint8_t);          // 6502/m65jit.cpp, emulator65816.cpp: each in its CPU's overlay
void w80ReuRead(uint16_t);
void w80ReuWrite816(uint16_t, uint8_t);
void w80ReuRead816(uint16_t);
static void w80ReuHook(bool on) {
  if (!pReuWriteFunction) return;             // (no REU)
  pReuWriteFunction = !on ? writeToC64 : USE_65816 ? w80ReuWrite816 : w80ReuWrite;
  pReuReadReqFunction = !on ? readFromC64 : USE_65816 ? w80ReuRead816 : w80ReuRead;
}

// The trigger: vic_line's pushes to copperDue (DMA A, paced by it), then 1 to the boundary check (DMA B).
extern bool vicRestorePending;
static void w80TriggerStart() {
  const uint32_t mask = (1u << DMA_W80A) | (1u << DMA_W80B);
  dma_hw->abort = mask;
  while (dma_hw->abort & mask) tight_loop_contents();
  w80One = 1;
  w80PairStart();
  dma_channel_config c = dma_channel_get_default_config(DMA_W80B);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_chain_to(&c, DMA_W80A);
  dma_channel_configure(DMA_W80B, &c, &vicRestorePending, &w80One, 1, false);
  c = dma_channel_get_default_config(DMA_W80A);
  channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
  channel_config_set_read_increment(&c, false);
  channel_config_set_write_increment(&c, false);
  channel_config_set_dreq(&c, pio_get_dreq(idlePIO, W80_LINE_SM, false));
  channel_config_set_chain_to(&c, DMA_W80B);
  dma_channel_configure(DMA_W80A, &c, (void*)&copperDue, &idlePIO->rxf[W80_LINE_SM], 1, true);
  pio_sm_set_enabled(idlePIO, W80_LINE_SM, false);
  pio_sm_clear_fifos(idlePIO, W80_LINE_SM);
  pio_sm_restart(idlePIO, W80_LINE_SM);
  pio_sm_exec(idlePIO, W80_LINE_SM, pio_encode_jmp(w80LineOffset));
  idlePIO->irq = 1u << 4;                     // (set every line meanwhile)
  pio_sm_set_enabled(idlePIO, W80_LINE_SM, true);
  w80ReuHook(true);
}
static void w80TriggerStop() {
  w80ReuHook(false);
  w80PairStop();
  pio_sm_set_enabled(idlePIO, W80_LINE_SM, false);
  const uint32_t mask = (1u << DMA_W80A) | (1u << DMA_W80B);
  dma_hw->abort = mask;
  while (dma_hw->abort & mask) tight_loop_contents();
  pio_sm_clear_fifos(idlePIO, W80_LINE_SM);
}

// Core 0: queue a write once the bus program is idle and the cycle is FROM or later (FROM - 1: it lands in FROM).
static inline void w80WriteFrom(uint from, uint16_t a, uint8_t v) {
  while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);
  while (vicCycle() < from - 1u);
  writeIOByte(a, v);
}

static uint w80ReadLine() {
  const uint32_t s1 = lastBusSample, s2 = stallBusSample;
  const bool st = lastReadStalled;
  const uint lo = readIOByte(0xD012), hi = readIOByte(0xD011);
  lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
  return ((hi & 0x80u) << 1) | lo;
}

// Core 0, from copperBoundary(): the line's writes.
// The CPU in code whose timing the line jobs' writes and waits would break: the serial bus (JiffyDOS times each byte
// to the cycle, about a raster line, and only steers clear of badlines). The jobs are left out meanwhile: the picture
// may glitch while the disk runs, the data doesn't.
extern bool USE_65816;
extern uint16_t currentPCForStats();          // emulator6510.cpp: the last instruction's PC (its trace)
extern volatile uint32_t w65StatPC;           // emulator.cpp: the 65816's (pbr << 16 | pc), set at its boundaries
// The booted CPU's PC (currentPCForStats() is in the 6510's overlay). The 65816's: 0 outside bank 0.
static inline uint pc816() { const uint32_t p = w65StatPC; return p > 0xFFFFu ? 0u : p; }
static inline uint cpuPC() { return currentPCForStats(); }   // (the 65816's copy at its address: pc816())
static inline bool w80SerialAt(uint pc);
// From an overlay's copy (K816: the 65816's): its own CPU's PC, no reference into the other overlay.
template <bool K816> static inline bool w80SerialPCK() { return w80SerialAt(K816 ? pc816() : currentPCForStats()); }
static inline bool w80SerialPC() { return w80SerialAt(cpuPC()); }
static inline bool w80SerialAt(uint pc) {
  return (pc >= 0xED00u && pc < 0xEF00u) ||   // the serial routines (JiffyDOS's in them too)
         (pc >= 0xF0D8u && pc < 0xF0E2u) ||   // JiffyDOS: sprites off and a wait
         (pc >= 0xF8E4u && pc < 0xF911u) ||   // JiffyDOS: the drive's detection
         (pc >= 0xFAD0u && pc < 0xFCA0u);     // JiffyDOS: its load loop, send and receive (the stock KERNAL's tape)
}

extern volatile bool w65Turbo;                // emulator.cpp: turbo (else the 1MHz core, w80PlanRun())
// A badline (DEN on in line $30: the colour cells, !w80 cells on; YSCROLL as the 80's $D011 has it).
static inline bool w80Badline(uint l) {
  return (w80Flags & 0x10u) && l >= 0x30u && l <= 0xF7u && (l & 7u) == (w80D011 & 7u);
}
// The side borders' $D016 pair, 38 columns in cycle 56 and 40 in 57 (6502/m65jit.cpp, in SRAM).
void w80D016At56(uint32_t op38, uint32_t op40);
static inline void w80D016Pair() {
  w80D016At56(MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 & ~0x08u)),
              MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 | 0x08u)));
}
static inline bool cuListOn();                // the console's copper list runs
static inline bool clDueIn(uint line);        // the program's list has a group handed over for the start of LINE
static void w80Boundary() {
  const uint32_t now = timer_hw->timerawl;
  const uint cyc = vicCycle();
  if (cyc < W80_TRIGGER - 4u) return;         // not the trigger (some other copperDue): nothing to do
  uint line;
  if (!w80Known) {
    line = w80ReadLine();
    w80Known = true;
    w80Resyncs++;
  } else {
    // Whole lines since the last job: the cycle in the line is the counter's, exact, so the time need only say which
    // line (right to +-31 cycles). (Rounding the time alone to lines went wrong for jobs far apart in their lines, as
    // the copper's holds make them: cycle 40, then the next line's 9, is 32 cycles. The count slipped a line or two
    // until line 280's check: line 260's restart, the copper's frame time, a line or two early.)
    const uint32_t el = (uint32_t)(((uint64_t)(now - w80LastUs) * 64568u) >> 16);   // cycles (x 0.985248)
    const int32_t k = (int32_t)(cartSram[W80_LASTCYC_OFFSET] + el) - (int32_t)cyc + 31;
    const uint32_t lines = k > 0 ? (uint32_t)k / 63u : 0u;
    if (!lines) return;                       // this line's done
    line = (w80Line + lines) % 312u;
    if (lines > 1u) w80Late += lines - 1u - (lines == 2u && w80Badline((w80Line + 1u) % 312u) ? 1u : 0u);   // (a badline's trigger
                                                                    // taken after its end: its jobs were the line before's)
    if (lines > 1u && !(lines == 2u && w80Badline((w80Line + 1u) % 312u))) {   // debug: the last 16 skips (W80_SKIPLOG)
      uint32_t* const lg = (uint32_t*)(cartSram + W80_SKIPLOG_OFFSET);
      const uint n = lg[0]++;
      lg[1u + (n & 15u)] = ((uint32_t)cpuPC() << 16) | ((uint32_t)(lines < 127u ? lines : 127u) << 9) | ((w80Line + 1u) % 312u);
    }
  }
  w80Line = (uint16_t)line;
  w80LastUs = now;
  cartSram[W80_LASTCYC_OFFSET] = (uint8_t)cyc;
  // Turbo: this line's $D016 pair by DMA (w80PairStart()), badlines' too. With a program's copper list as well (clRun()
  // keeps off the pair's cycles: held for a badline's pair a line ahead, its group in the badline came a line late, and
  // the next line's after it). Not with the console's (!copper on): its writes don't.
  const bool pairDma = w65Turbo && w80TurboRate && !cuListOn() && (w80Flags & 2) && line >= 50u && line <= 250u && !w80SerialPC();
  if (pairDma) {
    volatile uint32_t* const op = (volatile uint32_t*)(cartSram + W80_PAIROP_OFFSET);
    op[0] = MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 & ~0x08u));
    op[1] = MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 | 0x08u));
  }
  w80PairN(pairDma ? 2u : 0u);
  if (w80SerialPC()) { w80Paused = w80Paused + 1u; return; }
  if (line == W80_CHECK_LINE && w80ReadLine() != line) { w80Known = false; return; }

  if (line == W80_FLUSH_LINE) {               // $D018: its case bit (SHIFT + C=, POKE 53272) is the editor's case
    { const uint32_t t1 = lastBusSample, t2 = stallBusSample;   // the border's colour (see w80Paper()): $D020 written
      const bool tst = lastReadStalled;                           //   only when it's the paper's and changed
      const uint8_t last = cartSram[W80_BORDER_OFFSET], own = vdcReg[39] & 2u;
      uint8_t b;
      if (own && (last & 0x80u)) {            // the program's, as it is now (and back on the 40 columns)
        b = (uint8_t)(readIOByte(0xD020) & 0x0Fu);
        w80B20 = b;
      }
      else if (own) writeIOByte(0xD020, b = w80OwnBorder());                  // just switched: the menu's, or the one it had
      else if ((b = (w80Flags & 0x10u) ? w80Paper() : 0u) != last) writeIOByte(0xD020, b);   // (bit 7 differs too)
      lastBusSample = t1; stallBusSample = t2; lastReadStalled = tst;
      cartSram[W80_BORDER_OFFSET] = (uint8_t)(b | (own ? 0x80u : 0u));
    }
    const uint32_t s1 = lastBusSample, s2 = stallBusSample;   // set; the screen back at $3000 (the sprite pointers)
    const bool st = lastReadStalled;                          // if a program (or RESTORE) moved it
    const uint8_t v = readIOByte(0xD018);
    lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
    if (w80Flags & 0x10u) {                   // display state: bit 1 the case set's, SHIFT + C=, OR 2, AND 253 as
      const bool lower = v & 2u;              //   on a C64; any other write ($15/$17) is put back to $CC/$CE
      if (vdcOn) edCase = lower;
      w80D018 = (uint8_t)((w80D018 & ~2u) | (lower ? 2u : 0u));
      if ((v & 0xFCu) != 0xCCu) writeIOByte(0xD018, w80D018Hw());
    } else {
      if (vdcOn) edCase = v & 2u;
      w80D018 = (uint8_t)((w80D018 & 0xF0u) | (v & 0x0Fu));   // the case set followed; the 40's screen address
                                                               // kept (v's is $3000: put back, ESC X showed it)
      if ((v & 0xF0u) != 0xC0u) writeIOByte(0xD018, (uint8_t)(0xC0u | (v & 0x0Fu)));
    }
    // The sprite registers: the program's bits followed, the board's put back if a write changed them.
    for (uint i = 0; i < 6; i++) {
      const uint16_t a = (uint16_t)(0xD000u + W80_SP_REGS[i]);
      const uint8_t r = readIOByte(a), want = (uint8_t)(w80BoardSp(i) | (r & W80_PROG_SP));
      w80ProgSp[i] = (uint8_t)(r & W80_PROG_SP);
      if (r != want) writeIOByte(a, want);
    }
    w80SpSeen[0] = w80ProgSp[0];
    w80SpSeen[1] = w80ProgSp[2];
    static const uint8_t ys[4] = { 0x01, 0x0B, 0x0D, 0x0F }, bit[4] = { 0x01, 0x20, 0x40, 0x80 };
    for (uint i = 0; i < 4; i++)
      w80SpSeen[2 + i] = (w80ProgSp[0] & bit[i]) ? readIOByte((uint16_t)(0xD000u + ys[i])) : 0;
    lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
    w80ProgPointers();
    if (w80Disp()) {                          // the cells' colours that changed to the colour RAM (600 at most: ~10
      uint8_t* const cc = cartSram + W80_CELLCOL_OFFSET;   // lines; none of them has a job)
      uint left = 600;
      for (uint i = 0; i < 1000u && left; i++) {
        const uint8_t v = cc[i];
        if (!(v & 0x80u)) continue;
        writeIOByte((uint16_t)(0xD800u + i), (uint8_t)(v & 0x0Fu));
        if (cc[i] == v) cc[i] = (uint8_t)(v & 0x0Fu);
        left--;
      }
    }
    return;
  }
  // A badline's own trigger comes after its stall (cycle 55 on): its $D016 writes are the line before's job.
  const bool bad = w80Badline(line);
  const bool d011Line = line == 47 || line == 49, sides = (w80Flags & 2) && line >= 50 && line <= 250 && !bad;
  const bool badNext = sides && line < 250u && w80Badline(line + 1u);
  // A text row's first line next (rows 1-24; row 0's is line 50's job): its colour, $D021 in that line's cycle 5
  // (after sprites 1-4's DMA, before the picture's left edge), if it isn't the row above's.
  const uint8_t* const rowCol = w80RowCol();
  const bool disp = w80Disp();
  const bool rowLine = !disp && sides && line >= 58u && line <= 242u && ((line - 50u) & 7u) == 0 &&
                       rowCol[(line - 50u) / 8u] != rowCol[(line - 50u) / 8u - 1u];
  // The display state: a text row's first line next: the side sprites' colours for it (if not the row above's).
  // The left ones' now (this line's have shown: cycles 10-15), the right ones' in the next line's cycle 8, 9 (this
  // line's show from cycle 56).
  const uint8_t* const sideCol = cartSram + W80_SIDECOL_OFFSET + ((line - 50u) / 8u) * 4u;
  const bool colLine = disp && sides && line <= 242u && ((line - 50u) & 7u) == 0;
  const bool leftNew = colLine && (line == 50u || sideCol[0] != sideCol[-4] || sideCol[1] != sideCol[-3]);
  const bool rightNew = colLine && (line == 50u || sideCol[2] != sideCol[-2] || sideCol[3] != sideCol[-1]);
  const bool sprites = w80Flags & 1;
  // A badline's sprite jobs (its trigger comes after the line's end) are the line before's too: the Y a line early (the
  // old block's DMA on still: no effect until its end), the pointers after the badline's cycle 4 (core 0 held to it).
  const bool nextBad = w80Badline(line + 1u);
  const uint yAt = !sprites || bad ? 0u : w80BlockLine(line + 1u) ? line + 1u : nextBad && w80BlockLine(line + 2u) ? line + 2u : 0u;
  const bool yLine = yAt != 0u, ptrLine = sprites && !bad && w80BlockLine(line) && line < W80_SP_END;
  const bool ptrEarly = sprites && nextBad && w80BlockLine(line + 1u) && line + 1u < W80_SP_END;
  if (!d011Line && !sides && !yLine && !ptrLine && line != W80_LINE0 && line != W80_RSEL_LINE) return;
  if (cyc >= (bad ? 58u : d011Line ? 54u : 55u)) { w80TooLate++; return; }   // (a badline's: the sprites' Y, pointers)
  w80Jobs++;
  // A sprite block starts in the next line: its Y now (the sprites showing go on: their DMA is on). Then, in its
  // line (after sprite 3's last pointer fetch of the old block, cycle 1), the pointers.
  // Held (turbo, lines 50 and 250, the pointers early): the Y after the line's $D016 pair, as the VIC compares it
  // only in the next line's cycle 55. (Before it, with the left colours and a trigger late by an instruction at
  // 1MHz, line 90's $D016 now and then missed cycle 56 in the colour cells: the side border closed for a line.)
  const bool held = w65Turbo || line == 50u || line == 250u || ptrEarly;
  const uint8_t yVal = (uint8_t)(yAt < W80_SP_END ? yAt : 255u);
  if (yLine && !held) for (uint i = 0; i < 4; i++) writeIOByte((uint16_t)(0xD001 + 2 * (W80_SP0 + i)), yVal);
  if (ptrLine) {
    const uint blk = (line - W80_SP_Y0) / 21u;
    w80Pointers(blk);
  }
  if (leftNew) {
    writeIOByte((uint16_t)(0xD027u + W80_SP0), sideCol[0]);
    writeIOByte((uint16_t)(0xD028u + W80_SP0), sideCol[1]);
  }
  // (Until the stream's first restart, line 260, the display stays off: its border closed, not the stream out of
  // place on white.)
  const uint8_t d011 = (uint8_t)((line == 47 && !(w80Flags & 0x10u)) || w80Fresh ? (w80D011 | 0x08u) & ~0x10u : w80D011 | 0x18u);
  if (!w65Turbo && bad) {
    if (w80PlanN) { w80PlanN = 0; w80PlanBad = 0; w80Plan2Op = 0; w80Plan3Op[0] = 0; w80TooLate++; }   // (its plan missed)
  } else if (!w65Turbo && line != 50u && line != 250u && !ptrEarly) {
    // 1MHz: the plan, and back to the CPU (the 1MHz core queues it in time: no CPU cycles waited away here).
    uint n = 0;
    if (d011Line) w80PlanOp[n++] = MK_ADDRESS(0xD011, true) | MK_DATA_WRITE(d011);
    if (sides) {
      w80PlanOp[n++] = MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 & ~0x08u));
      w80PlanOp[n++] = MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 | 0x08u));
    }
    w80PlanCyc = d011Line ? 55u : 56u;
    w80PlanUs = timer_hw->timerawl;
    w80Plan2Cyc = badNext ? 8u : 5u;   // (a badline next: the 1MHz core's first op after sprites 1-4's DMA is in cycle 7)
    w80Plan2Op = rowLine ? MK_ADDRESS(0xD021, true) | MK_DATA_WRITE(rowCol[(line - 50u) / 8u]) : 0u;
    w80Plan2Op2 = 0;
    if (rightNew) {
      w80Plan2Op = MK_ADDRESS(0xD029u + W80_SP0, true) | MK_DATA_WRITE(sideCol[2]);
      w80Plan2Op2 = MK_ADDRESS(0xD02Au + W80_SP0, true) | MK_DATA_WRITE(sideCol[3]);
    }
    w80PlanBad = 0;
    w80Plan3Op[0] = 0;
    if (badNext) {
      // Group 2 always (the row's colour again if it's the same: nothing changes): it carries the plan to the next
      // line's cycle 5, from where cycle 56 is less than a line on (the distances, mod 63).
      const uint r = line + 1u >= 51u ? (line + 1u - 51u) / 8u : 0u;
      if (!w80Plan2Op) w80Plan2Op = MK_ADDRESS(0xD021, true) | MK_DATA_WRITE(disp ? w80Paper() : rowCol[r < 25u ? r : 24u]);
      w80Plan3Op[0] = MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 & ~0x08u));
      w80Plan3Op[1] = MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 | 0x08u));
    }
    w80PlanN = (uint8_t)n;
    // This job's own writes (the sprites' Y, pointers) may reach up to the plan's cycle, and the rest of the boundary
    // (flash code, ~1us) may take the CPU's next op past it: the plan's cycle would go by with the bus idle. So looked
    // at here as the core does (bus idle, the next op's cycle): due within 8 cycles, waited for and queued now
    // (with 4, the rest of the boundary, a flash cache miss or two, reached the plan's cycle late now and then).
    if (n) {
      while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);
      uint next = 64u - vicCycleWord;
      if (next < w80PlanCyc && next + 8u >= w80PlanCyc) {
        while (64u - vicCycleWord < w80PlanCyc) tight_loop_contents();
        next = w80PlanCyc;
      }
      if (next == w80PlanCyc) {
        for (uint i = 0; i < n; i++) pio_sm_put(emulatorPIO, sm, w80PlanOp[i]);
        w80PlanN = 0;
      } else if (next > w80PlanCyc) {
        w80PlanN = 0;
        w80TooLate++;
      }
      if (!w80PlanN && w80Plan2Op) {          // the row's colour next (as w80PlanRun() moves it on)
        w80PlanOp[0] = w80Plan2Op;
        w80PlanOp[1] = w80Plan2Op2;
        w80PlanCyc = w80Plan2Cyc;
        w80Plan2Op = 0;
        w80PlanUs = timer_hw->timerawl;
        w80PlanN = w80Plan2Op2 ? 2u : 1u;
      }
    }
  } else {
    if (d011Line) w80WriteFrom(55, 0xD011, d011);
    if (sides && !pairDma) {
      w80D016Pair();
    }
    if (pairDma) {                            // the rest is after the pair: nothing more, the CPU goes on now
      if (!yLine && !rowLine && !rightNew && !ptrEarly && line != 50u && line != 250u && line != W80_RSEL_LINE) return;
      while (vicCycle() < 56u);
    }
    if (yLine && held) for (uint i = 0; i < 4; i++) writeIOByte((uint16_t)(0xD001 + 2 * (W80_SP0 + i)), yVal);
    if (rowLine) {
      while (vicCycle() >= 55);
      w80WriteFrom(5, 0xD021, rowCol[(line - 50u) / 8u]);
    }
    if (sides && (line == 50u || line == 250u)) {   // $D021 in the next line's cycle 5 (see w80Run()), before the right
      while (vicCycle() >= 55);                    // colours (8, 9): after them it came near line 51's stall (from 12),
      w80WriteFrom(5, 0xD021, line != 50u ? (uint8_t)(cartSram[W80_BORDER_OFFSET] & 0x0Fu) :   // was held to 55, and
                              disp ? w80Paper() : rowCol[0]);                                    // made line 51's pair late
    }
    if (rightNew) {
      while (vicCycle() >= 55);
      w80WriteFrom(8, (uint16_t)(0xD029u + W80_SP0), sideCol[2]);
      writeIOByte((uint16_t)(0xD02Au + W80_SP0), sideCol[3]);
    }
    if (ptrEarly) {
      // (From cycle 8: at the cycle counter's 4 the old block's last fetches, sprites 3 and 4 in cycles 1-4, weren't
      // always over: a line of the wrong image now and then, in the colour cells at the 6th row's top, line 91.
      // The pointers are next read from cycle 60. A copper group due there: from 6, for its cycle 10.)
      while (vicCycle() >= 55);
      while (vicCycle() < (clDueIn(line + 1u) ? 6u : 8u));
      w80Pointers((line + 1u - W80_SP_Y0) / 21u);
    }
    if (badNext && !pairDma && !w65Turbo) {   // 1MHz: planned, as a badline's pair is without the pointers: a copper
      w80PlanOp[0] = MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 & ~0x08u));   // group in the badline first
      w80PlanOp[1] = MK_ADDRESS(0xD016, true) | MK_DATA_WRITE((uint8_t)(w80D016 | 0x08u));
      w80Plan2Op = 0;
      w80Plan3Op[0] = 0;
      while (vicCycle() >= 55);
      w80PlanCyc = 56u;
      w80PlanUs = timer_hw->timerawl;
      w80PlanBad = 1;
      w80PlanN = 2;
    } else if (badNext && !pairDma) {
      while (vicCycle() >= 55);
      w80D016Pair();
    }
  }
  // 24 rows (RSEL 0) between their bottom line (247) and 25 rows' (251): the vertical border never closes, so it is
  // open in line 50 too, and line 51's left border (before the window's X 24, where it would open) shows sprites 1, 2:
  // the text's first line there. (Lines 47, 49 put RSEL back to 1.)
  if (line == W80_RSEL_LINE) writeIOByte(0xD011, (uint8_t)((w80D011 & ~0x18u) | (w80Fresh ? 0u : 0x10u)));
  if (line == W80_LINE0) {                    // the stream from its start: between the fetches of cycles 57, 59
    w80RestartAt58();
    cl()->w80FrameUs = timer_hw->timerawl;   // the copper API's frame sync in 80 columns
    cl()->w80Frames = cl()->w80Frames + 1u;
    w80Restarts++;
    w80Fresh = false;
  }
}

static const char* const BT_DEFAULT[BT_ROWS] = {
  "CHIMERA-64: TEXT IN THE TOP BORDER", "", "THE BOARD FEEDS THE VIC-II'S IDLE", "FETCHES FROM A STREAM",
  "AND IN THE BOTTOM BORDER", "", "40 COLUMNS, ONE BYTE A FETCH", "", "!BORDERTEXT R TEXT TO CHANGE A ROW" };

// The console's UART output (stdio) with the copper's and the 80 columns' work kept going: printf waits on the UART
// (115200 baud, ~87us a character), and on core 1 (where the console's commands run) that was time copperCycle()
// didn't get: the 80 columns' stream and the copper's groups stopped. c64term's screen reads (!w80, ~900 characters)
// held core 1 ~75ms each, and the EasyFlash test cart's COPPER check lost those frames' writes. So while the UART's
// FIFO is full, core 1 runs copperCycle() once a cycle, as its loop does (emulator.cpp core1_entry(): PHI2 low, then
// LATE_SAMPLE_NS). stdout's mutex is let go meanwhile: copperCycle() may LOG, and a print from inside it, which
// would otherwise wait 1s for the mutex (not recursive), writes straight to the UART. (As passiveRomBoot.cpp's
// printFollowing() does for passive mode.) stdio_uart's output, with the feed (80 columns at boot).
extern "C" bool stdout_serialize_begin(void);
extern "C" void stdout_serialize_end(void);
#define W80_UARTWORK_OFFSET 0xC1E3u         // cartSram: 1 while w80UartOut() runs copperCycle() (.bss is full)
// Waits until the UART's flag bits BITS are clear, running core 1's cycle work meanwhile when it may. MUTEX: called
// with stdout's mutex held (out_chars; stdio_flush() holds none), let go for the work.
static void w80UartWait(uint32_t bits, bool& released, bool mutex) {
  uart_hw_t* const u = uart_get_hw(uart0);
  volatile uint8_t* const working = &cartSram[W80_UARTWORK_OFFSET];
  const bool work = get_core_num() == 1 && !*working && !released;
  if (work && (u->fr & bits) && copperOn) { released = true; *working = 1; if (mutex) stdout_serialize_end(); }
  while (u->fr & bits) {
    if (!released || !copperOn) continue;
    waitPHI2High();
    sleepUntilNsSince(getSysTick(), 200);     // (as core 1's loop: PHI2 debounced before looking for LOW)
    waitPHI2Low();
    sleepUntilNsSince(getSysTick(), 440);     // LATE_SAMPLE_NS (emulator.cpp)
    copperCycle();
  }
}
static void w80UartOut(const char* buf, int len) {
  bool released = false;
  for (int i = 0; i < len; i++) {
    w80UartWait(UART_UARTFR_TXFF_BITS, released, true);
    uart_get_hw(uart0)->dr = (uint8_t)buf[i];
  }
  if (released) { stdout_serialize_begin(); cartSram[W80_UARTWORK_OFFSET] = 0; }
}
// fflush(stdout) (LOG flushes every line): stdio_uart's waits for the UART to send all it holds (a full FIFO: ~2.8ms).
static void w80UartFlush() {
  bool released = false;
  w80UartWait(UART_UARTFR_BUSY_BITS, released, false);
  if (released) cartSram[W80_UARTWORK_OFFSET] = 0;
}
static void w80UartInstall() {
  cartSram[W80_UARTWORK_OFFSET] = 0;
  stdio_uart.out_chars = w80UartOut;          // (in place: no room in .bss for a driver of its own)
  stdio_uart.out_flush = w80UartFlush;
}

// The four state machines swapped in, the feed off. False: something is in the way.
static __attribute__((noinline)) bool feedLoad() {
  if (!pio_can_add_program(feedPIO1, &ba_monitor_feed_program) ||
      pio_set_gpio_base(feedPIO1, 0) != PICO_OK) {
    LOG("VIC feed: pio1 is in use: not loaded\n");
    return false;
  }
  if (!feedDmaFree()) {
    LOG("VIC feed: DMA channels %u-%u are in use: not loaded\n", DMA_A, DMA_C);
    return false;
  }
  // _ROMH (GPIO 5), addr_dir's JMP pin: an input with its pad out of isolation, else the cart port's /ROMH
  // isn't seen. Rev 19 on: wired directly, and the PLA overrides the pull-down. Earlier boards: not wired, the
  // pull-down reads LOW and every VIC fetch counts as ROMH.
  gpio_init(_ROMH);
  gpio_pull_down(_ROMH);
  // pio1's programs first: nothing runs them yet.
  baOffset1 = pio_add_program(feedPIO1, &ba_monitor_feed_program);
  dirOffset1 = pio_add_program(feedPIO1, &addr_dir_program);
  ba_monitor_feed_program_init(feedPIO1, P1_BA_SM, baOffset1, clkdiv);

  // rd_wr_byte_async idle at its PULL with nothing queued (nothing else uses the bus now: core 1 isn't running).
  while (!pio_sm_is_tx_fifo_empty(pio0, sm));
  while (pio0->sm[sm].addr != (uint)bmPioOffsetSM0);

  const uint32_t irqs = save_and_disable_interrupts();
  // In the C64's half with BA HIGH: no VIC-II countdown for ba_monitor_feed to pick up part way through.
  do { cpuHalfStart(); } while (!gpio_get(BA));
  hw_clear_bits(&pio0->ctrl, smEnableBits((1u << sm) | (1u << FEED_SM)));
  pio_remove_program(pio0, &ba_monitor_program, bmPioOffsetSM1);
  feedOffset = pio_add_program(pio0, &vic_feed_table_program);  // the 12 instructions ba_monitor had
  vic_feed_table_program_init(pio0, FEED_SM, feedOffset, clkdiv);
  vicFeedTableRegs();
  feedDmaInit();
  addr_dir_program_init(feedPIO1, P1_DIR_SM, dirOffset1, clkdiv);  // takes ADDR_DIR over from the SIO (outward)
  pio0->irq = (1u << IRQ_RW_BEGIN) | (1u << IRQ_VIC_3CYCLE) | (1u << FEED_IRQ) | (1u << ROMH_IRQ);
  // All four dividers restarted together: lockstep from here on. Then rd_wr (where it was: its PULL),
  // ba_monitor_feed and addr_dir. vic_feed waits for !feed.
  hw_set_bits(&feedPIO1->ctrl, ((3u << PIO_CTRL_CLKDIV_RESTART_LSB) & PIO_CTRL_CLKDIV_RESTART_BITS) |
                               PIO_CTRL_NEXTPREV_CLKDIV_RESTART_BITS |
                               ((3u << PIO_CTRL_PREV_PIO_MASK_LSB) & PIO_CTRL_PREV_PIO_MASK_BITS));
  hw_set_bits(&feedPIO1->ctrl, smEnableBits((1u << P1_BA_SM) | (1u << P1_DIR_SM)) |
                               PIO_CTRL_NEXTPREV_SM_ENABLE_BITS |
                               (((1u << sm) << PIO_CTRL_PREV_PIO_MASK_LSB) & PIO_CTRL_PREV_PIO_MASK_BITS));
  restore_interrupts(irqs);

  // The REU's DMA writes wait for the BA monitor's BA_low: here now.
  reuBaPcReg = &feedPIO1->sm[P1_BA_SM].addr;
  reuBaKnownPC = baOffset1 + ba_monitor_feed_offset_BA_low;

  feedLoaded = true;
  feedOn = false;
  return true;
}

uint8_t* vicFeedDiagTable() { return feedLoaded || feedLoad() ? feedTable : nullptr; }
void vicFeedDiagStart() { feedStart(); }
void vicFeedDiagStop() {
  if (!feedLoaded) return;
  feedOff();
  const uint32_t irqs = save_and_disable_interrupts();
  cpuHalfStart();                             // (ADDR_DIR is LOW now, as the SIO has it with the bus owned)
  gpio_set_function(ADDR_DIR, GPIO_FUNC_SIO);
  restore_interrupts(irqs);
}
// addr_dir ran on without its pin, following PHI2 and _BUS_EN: with SM0 back it is in step again within a cycle.
void vicFeedDiagResume() {
  if (!feedLoaded) return;
  busy_wait_us(10);
  const uint32_t irqs = save_and_disable_interrupts();
  cpuHalfStart();
  gpio_set_function(ADDR_DIR, GPIO_FUNC_PIO1);
  restore_interrupts(irqs);
  feedStart();
}

void vicFeedBoot() {
  // Only with the 80 column mode at boot (the options menu's 80 COLUMNS, which brings the copper API with it): the
  // feed takes pio1, part of pio2 and DMA channels, and its BA monitor paces every CPU bus cycle. settings.vicFeed
  // (!vicfeed) no longer loads it on its own.
  if (!settings.col80 || feedLoaded) return;
  if (!feedLoad()) return;
  w80UartInstall();
  idleBoot();
  cycleBoot();
  if (w80CartFits() && cycleLoaded) clReset();          // the copper API: locked, $D6DC-$D6DF watched
  if (settings.col80 && w80CartFits()) w80BootArm();   // the 80 columns from the first CINT
  LOG("VIC feed: loaded (pio0 SM1 vic_feed_table at %u, pio1 ba_monitor_feed at %u, addr_dir at %u; table at %p, "
      "DMA %u-%u): off until !feed\n", feedOffset, baOffset1, dirOffset1, feedTable, DMA_A, DMA_C);
}

void vicFeedStop() {
  if (!feedLoaded) return;
  feedOff();
  // addr_dir off in the C64's half (ADDR_DIR LOW, outward: as the SIO has it with the bus owned), then the SIO
  // drives the pin again. ba_monitor_feed keeps running: rd_wr still needs its flags.
  const uint32_t irqs = save_and_disable_interrupts();
  cpuHalfStart();
  hw_clear_bits(&feedPIO1->ctrl, smEnableBits(1u << P1_DIR_SM));
  gpio_set_function(ADDR_DIR, GPIO_FUNC_SIO);
  restore_interrupts(irqs);
  dma_hw->abort = (1u << DMA_A) | (1u << DMA_B) | (1u << DMA_C);
  feedLoaded = false;
}

// The drive's delay (vic_feed_table drives the byte N + 2 PIO cycles before turning the transceivers off): as
// patched, or as loaded. (INSTR_MEM is write only: kept here.)
static uint feedHold() { return holdPatched ? holdPatched - 1u : VF_DRIVE_DELAY; }

static void setFeedHold(uint n) {
  const bool wasOn = feedOn;
  feedOff();                                  // only patch it stopped
  pio0->instr_mem[feedOffset + VF_DRIVE] = (uint16_t)((vic_feed_table_program_instructions[VF_DRIVE] & ~0x0700u) | (n << 8));
  holdPatched = (uint8_t)(n + 1);
  if (wasOn) feedStart();
}

// !feedpatch I HHHH: replace vic_feed's instruction I (JMPs relocated) while stopped; reset: the program as
// loaded. For finding faults on the board without a reflash.
static void patchFeed(uint i, uint16_t instr) {
  const bool wasOn = feedOn;
  feedOff();
  if ((instr & 0xe000) == 0) instr = (uint16_t)((instr & ~0x1fu) | ((instr + feedOffset) & 0x1f));  // JMP
  pio0->instr_mem[feedOffset + i] = instr;
  if (wasOn) feedStart();
}

// A DMA error in the look-up's chain (then vic_feed_table waits at its OUT for good: !feed off, !feed again).
static bool feedDmaError() {
  for (uint ch = DMA_A; ch <= DMA_C; ch++) {
    if (dma_hw->ch[ch].ctrl_trig & DMA_CH0_CTRL_TRIG_AHB_ERROR_BITS) {
      printf("ERR feed: DMA channel %u bus error (read address %08lX)\n", ch, (unsigned long)dma_hw->ch[ch].read_addr);
      return true;
    }
  }
  return false;
}

// !feedlat: the look-up's time on the board, with the feed off: vic_feed_table pushes the table's address (exec'd
// IN), the CPU counts its cycles (DWT) until the word is in the TX FIFO. Includes the CPU's own polling.
static void feedLatency() {
  if (feedOn) { printf("ERR feedlat: !feed off first\n"); return; }
  volatile uint32_t* const demcr = (volatile uint32_t*)0xE000EDFCu;
  volatile uint32_t* const dwtCtrl = (volatile uint32_t*)0xE0001000u;
  volatile uint32_t* const cyccnt = (volatile uint32_t*)0xE0001004u;
  *demcr |= 1u << 24;                         // TRCENA
  *dwtCtrl |= 1u;                             // CYCCNTENA
  feedDmaInit();
  uint32_t best = ~0u, worst = 0, sum = 0;
  const uint n = 64;
  for (uint i = 0; i < n; i++) {
    vicFeedTableRegs();                       // ISR = Y (20 bits): 12 more bits push the table's base
    const uint32_t irqs = save_and_disable_interrupts();
    const uint32_t t0 = *cyccnt;
    pio0->sm[FEED_SM].instr = pio_encode_in(pio_null, 12);
    while ((pio0->flevel & PIO_FLEVEL_TX1_BITS) == 0) tight_loop_contents();
    const uint32_t t = *cyccnt - t0;
    restore_interrupts(irqs);
    if (t < best) best = t;
    if (t > worst) worst = t;
    sum += t;
  }
  vicFeedTableRegs();
  if (feedDmaError()) return;
  // Integers only (printf's %f would pull float code into the pinned SRAM .text). PIO cycles in tenths.
  const uint32_t mhz = (uint32_t)CLK_MHZ;
  printf("OK feedlat push to TX FIFO: %lu-%lu CPU cycles, mean %lu (%lu-%luns, %lu.%lu-%lu.%lu PIO cycles of 12.5ns)\n",
         (unsigned long)best, (unsigned long)worst, (unsigned long)(sum / n),
         (unsigned long)(best * 1000u / mhz), (unsigned long)(worst * 1000u / mhz),
         (unsigned long)(best * 800u / mhz / 10u), (unsigned long)(best * 800u / mhz % 10u),
         (unsigned long)(worst * 800u / mhz / 10u), (unsigned long)(worst * 800u / mhz % 10u));
}

void consoleDumpRam(uint32_t from, uint32_t to, const char* title, const char* addrFmt, const char* byteFmt,
                    const char* end) {
  puts(title);
  for (uint32_t a = from; a < to; a += 32) {
    printf(addrFmt, (unsigned long)a);
    for (uint32_t i = 0; i < 32; i++) printf(byteFmt, ram[a + i]);
    putchar('\n');
  }
  puts(end);
}

// ---- The copper (vicFeed.h) ----
// Events are kept in time order from the sync point (the end of the frame's first badline), so core 1 only
// ever looks at the next one. All its variables are core 1's except the hand over (copperDue and the ones
// marked core 0), which core 0 reads.
#define COPPER_MAX 16
#define COPPER_FRAME (63u * 312u)    // PAL cycles a frame
#define COPPER_LEAD_US 12            // flagged this early: the next boundary and SM0's queue fit in it
#define COPPER_LATE_US 20            // core 0 later than this (e.g. busy in an REU DMA): the event is skipped
#define COPPER_STREAM 0x0000         // an event's address: not a write, restart the border text's stream
#define COPPER_BLOCK 0x0001          // an event's address: the writes of block val, back to back
#define COPPER_BLOCKS 6
#define COPPER_BLOCK_MAX 24
struct CopperEvent { uint16_t rel; uint16_t line; uint8_t cycle; uint8_t val; uint16_t addr; };
struct CopperWrite { uint16_t addr; uint8_t val; };  // $Dxxx: I/O, else RAM (the RAM cache too)
static CopperEvent LATE(copperList)[COPPER_MAX];
static uint LATE(copperCount);
static inline bool cuListOn() { return copperCount != 0; }
static uint LATE(copperSyncLine);    // 0: 51 (YSCROLL 3)
static CopperWrite LATE(copperBlock)[COPPER_BLOCKS][COPPER_BLOCK_MAX];
static uint8_t LATE(copperBlockLen)[COPPER_BLOCKS];
volatile bool LATE(copperOn);
volatile bool LATE(copperDue);
static CopperWrite LATE(copperOne);                      // a single write's event
static const CopperWrite* volatile LATE(copperWrites);   // core 0: the writes, and how many (0: none; core 0
static volatile uint8_t LATE(copperWriteCount);          //   sets it back to 0 when they're done)
static volatile uint32_t LATE(copperAtUs);               // core 0: when the first is due
static volatile uint16_t LATE(copperFlushAddr);          // core 0: C64 RAM to write from the RAM cache, untimed
static volatile uint16_t LATE(copperFlushLen);           //   (0: none)
static volatile uint16_t LATE(copperFlushBad);           // core 0: bytes that didn't read back the first time
static volatile uint16_t LATE(copperFlushStill);         //   and after the retries
static volatile uint32_t LATE(copperFlushT0);            // core 0: when it started and finished (timer us)
static volatile uint32_t LATE(copperFlushT1);
static uint32_t LATE(cuBaLow);       // when BA was first seen LOW (0: it's HIGH)
static uint32_t LATE(cuLastBadUs);   // when the last badline ended
static uint32_t LATE(cuSyncUs);      // when this frame's first badline ended
static uint LATE(cuNext);            // the next event (copperCount: none until the next sync)
static volatile uint32_t LATE(copperSyncs);
static volatile uint32_t LATE(copperDone);
static volatile uint32_t LATE(copperMissed);
extern bool vicRestorePending;       // cart.h: the boundary check
// Set through a volatile access: it isn't volatile, and in a wait loop the compiler moved the store after the loop
// (core 0 only saw the request once the wait had given up: the sprite images were never written).
static inline void boundaryRequest() { *(volatile bool*)&vicRestorePending = true; }

static uint copperSync() { return copperSyncLine ? copperSyncLine : 51; }
static inline uint32_t cyclesToUs(uint32_t c) { return (c * 66518u) >> 16; }  // x 1.014972 (PAL: 985248Hz)

// The cycles from the sync point (cycle 55 of the sync line) to cycle CC of line LLL, in this frame or the next.
static uint16_t copperRel(uint line, uint cycle) {
  const uint at = line * 63u + (cycle - 1u), sync = copperSync() * 63u + 54u;
  return (uint16_t)((at + COPPER_FRAME - sync) % COPPER_FRAME);
}

static void copperSort() {
  for (uint i = 0; i < copperCount; i++) copperList[i].rel = copperRel(copperList[i].line, copperList[i].cycle);
  for (uint i = 1; i < copperCount; i++)
    for (uint j = i; j > 0 && copperList[j - 1].rel > copperList[j].rel; j--) {
      const CopperEvent t = copperList[j]; copperList[j] = copperList[j - 1]; copperList[j - 1] = t;
    }
  cuNext = copperCount;  // from the next sync
}

static bool copperAdd(uint line, uint cycle, uint addr, uint val) {
  if (copperCount >= COPPER_MAX || line >= 312 || cycle < 1 || cycle > 63) return false;
  copperList[copperCount++] = { 0, (uint16_t)line, (uint8_t)cycle, (uint8_t)val, (uint16_t)addr };
  copperSort();
  return true;
}

// ---- The wide screen (!wide): the main screen drawn by the board ----
// Character mode with the characters at $3000 (the table, $D018 = $1C): screen RAM holds codes 0-39 in even rows
// and 40-79 in odd ones, so each row's 320 bytes of pixels are the table's 0-319 or 320-639. Core 1 copies the
// next row there from the board's framebuffer (the C64's bitmap layout, 8000 bytes) while the VIC shows the row
// before it from the other half: row k at the start of row k-1's second line, row 0 after row 24 is done.
#define WIDE_ROWS 25
#define WIDE_FB_OFFSET 0x8000u                  // in cartSram (the border text's stream is below)
static inline uint8_t* wideFb() { return cartSram + WIDE_FB_OFFSET; }
static inline void wideCopy(uint row) {
  memcpy(feedTable + (row & 1u) * 320u, wideFb() + row * 320u, 320);
  wideCopies++;
}
static inline uint32_t wideAtUs(uint k) {       // row k's copy, from the sync (row 0's badline, cycle 55)
  const uint32_t c = (k < WIDE_ROWS ? (k - 1u) * 8u * 63u : WIDE_ROWS * 8u * 63u) + 63u;
  return cuSyncUs + cyclesToUs(c);
}

// Core 1: core 0 to do w80SetupReq's job at its next boundary (false: it never did).
static bool w80Req(uint8_t req) {
  w80SetupReq = req;
  copperDue = true;
  const uint32_t t = timer_hw->timerawl;
  while (w80SetupReq && timer_hw->timerawl - t < 2000000u) boundaryRequest();
  if (!w80SetupReq) return true;
  w80SetupReq = 0;
  return false;
}

// Core 1: the 80 column display on (!w80 on, ESC X), with w80Flags; VDC RAM as it is.
static bool w80Show() {
  // The colour cells (the display state) as the setting has it (not the test pictures').
  w80Flags = (uint8_t)((w80Flags & ~0x10u) | ((settings.col80Cells || w80PaperDef()) && !(w80Flags & 8u) ? 0x10u : 0u));
  w80Mono = !settings.col80Colour;
  vdcReg[39] = (uint8_t)((vdcReg[39] & ~2u) | (w80OwnFrame() ? 2u : 0u));
  w80RowColours();
  w80Build(w80Flags & 1);
  feedOff();
  copperOn = false;
  memset(feedTable, 0, sizeof feedTable);
  if (w80Disp()) memset(feedTable + W80_SCREEN, 0xFF, 1000);   // each cell's screen code: $FF
  w80SidesAll();                              // the side sprites' images: fed, at $3400
  idleDmaStart(true);
  btRestart();
  feedSource = -4;
  feedStart();
  if (!w80Req(1)) { feedOff(); return false; }
  w80Known = false;
  w80Jobs = 0; w80Late = 0; w80TooLate = 0; w80Resyncs = 0; w80Restarts = 0; w80Paused = 0; w80Quiet = false; w80Quiets = 0; w80Fresh = true;
  w80QHead = 0; w80QTail = 0; w80ScanPos = 0; w80Renders = 0; w80QWrites = 0;
  copperCount = 0; cuNext = 0;
  w80On = true;
  copperOn = true;                            // (core 1's copperCycle(): the text's drawing)
  w80TriggerStart();
  return true;
}

// Core 1: the 80 column display off: req 2 (!w80 off: the text carried back) or 5 (ESC X: the VIC alone).
static void w80SpeedRelease();
static inline void w80SpeedHold();
static void w80Hide(uint8_t req) {
  w80TriggerStop();
  w80Quiet = false;
  w80On = false;
  copperOn = clActive();                      // (the copper API's list goes on)
  (void)w80Req(req);
  feedOff();
  w80TurboRate = 0;
  w80Held = false;
  w80SpeedRelease();
}

// Core 1: ESC X swapped the editors (core 0, in CHROUT): the display to follow. copperOn stays on for this (the
// 40 column screen showing too).
static void w80Swap() {
  if (ed80) {
    // 1MHz before the display (turbo leaves at core 0's next boundary); and a whole frame of the 40's display first:
    // the cycle counter (vic_cycle) only finds its phase in a badline. At boot $D011 was 0 until CINT, and the 80's
    // VIC is idle (no badlines): shown at once, the counter kept its start-up phase and every line job's cycle was
    // off by it (the text shifted right by a different amount each boot, white where the sides' sprites should be).
    w80SpeedHold();
    const uint32_t t = timer_hw->timerawl;
    w80DrawAll();
    while (timer_hw->timerawl - t < 45000u) tight_loop_contents();
    if (!w80Show()) copperOn = true;
  } else {
    w80Hide(5);
    copperOn = true;
  }
}

// Core 1: the serial bus in use (the CPU in its code): JiffyDOS times each byte to the cycle, and core 0's line jobs
// (flash code: with core 1's drawing, it waits on the flash's cache) would cost the CPU cycles in it. So the line
// trigger is stopped and the screen blanked (no badlines; no sprites, which JiffyDOS would otherwise switch off and
// wait for at every byte) until 100ms after the last of it; then the VIC's registers again and the trigger.
W80_OVL_PAIR(w80QuietCheck)
template <bool K816> static inline __attribute__((always_inline)) void w80QuietCheckBody() {
  const uint32_t now = timer_hw->timerawl;
  if (w80SerialPCK<K816>()) {
    w80SerialUs = now;
    if (!w80Quiet) {
      w80TriggerStop();
      w80Quiet = true;
      w80Quiets = w80Quiets + 1u;
      (void)w80Req(6);
    }
  } else if (w80Quiet && now - w80SerialUs > 100000u) {   // (not in a load's short gaps: the picture would flash)
    idleDmaStart(true);
    btRestartK<K816>();
    (void)w80Req(3);
    w80Known = false;
    w80Fresh = true;
    w80Quiet = false;
    w80TriggerStart();
  }
  if (w80Quiet) btRestartK<K816>();                  // (no line jobs: the stream kept at its start)
}

// Turbo off while the 80 column screen shows: core 0's line jobs come at instruction boundaries, and in turbo
// (unthrottled at max, or batched) they come too late or not at all: the picture breaks up. Core 1 holds
// restrictReadWriteSpeed (superCPU.hpp: 1MHz, as for disk access) on while w80On, setting it again if modeChanged()
// cleared it (after a disk access); w80SpeedRelease() puts it back to what modeChanged() would make it.
extern volatile bool restrictReadWriteSpeed, reset, slowToNormal, diskAccessing, w65Attention;
static inline void w80SpeedHold() {
  w80Held = true;
  if (!restrictReadWriteSpeed) {
    restrictReadWriteSpeed = true;
    w65Attention = true;
  }
}
static void w80SpeedRelease() {
  restrictReadWriteSpeed = reset || slowToNormal || diskAccessing;
  w65Attention = true;
}

// Core 1, while the 80 column screen shows: turbo again once its first frame is up (the hold's reason: the cycle
// counter's phase, w80Swap()). (The 6510's: not on the 65816, w80Start().)
// Core 1: vic_line's count for a trigger in cycle CYC (its OSR, pulled again; running or stopped, as it was).
static void w80TriggerCycle(uint cyc) {
  const bool on = idlePIO->ctrl & (1u << (PIO_CTRL_SM_ENABLE_LSB + W80_LINE_SM));
  pio_sm_set_enabled(idlePIO, W80_LINE_SM, false);
  pio_sm_clear_fifos(idlePIO, W80_LINE_SM);
  pio_sm_put(idlePIO, W80_LINE_SM, w80TriggerLoops(cyc));
  pio_sm_exec(idlePIO, W80_LINE_SM, pio_encode_pull(false, false));
  pio_sm_exec(idlePIO, W80_LINE_SM, pio_encode_jmp(w80LineOffset));
  cartSram[W80_TRIGCYC_OFFSET] = (uint8_t)cyc;
  if (on) pio_sm_set_enabled(idlePIO, W80_LINE_SM, true);
}
static inline void w80TurboCheck() {
  if (w80Held && !w80Fresh && !w80Quiet) { w80Held = false; w80SpeedRelease(); }
  // (With a copper list its groups need core 0 back more often, 50us after core 1 hands them over: short batches.)
  const volatile ClState* const s = cl();
  w80TurboRate = __builtin_expect((s->unlock == 2 && s->count) || copperCount, 0) ? W80_COPPER_RATE : W80_TURBO_RATE;
  const uint want = w65Turbo ? W80_TRIGGER_TURBO : W80_TRIGGER;   // (the trigger: vicFeed.h)
  if (__builtin_expect(cartSram[W80_TRIGCYC_OFFSET] != want, 0)) w80TriggerCycle(want);
}

// Core 1: the 80 column mode on (!w80 on, or at boot): F as !w80 on's. Returns why not, or nullptr.
static const char* w80Start(uint flags) {
  if (!feedLoaded || !idleLoaded || !cycleLoaded || !w80LineLoaded)
    return "w80 on: needs the feed, pio2's stream, the cycle counter and vic_line";
  if (!w80CartFits()) return "w80: the FC3's banks fill the SRAM it uses";
  if ((uint32_t)(uintptr_t)w80RingBase() & 0xFFFu) return "w80: its ring isn't 4KB aligned (cartSram moved: W80_RING_OFFSET)";
  if (w80On || edArmed)
    return w80On ? "w80 is on: !w80 off first" : "w80 is on: !w80 off first (the 40 column screen is showing: ESC X for the 80's)";
  edKernal = !(flags & 8);
  if (edKernal && !edPatchesFit()) return "w80 on: this KERNAL's screen editor isn't the C64's (F 8: the test picture without it)";
  w80Flags = (uint8_t)(flags & 7);
  w80SettingColours();
  swapInit();
  if (edKernal) {                             // the 40 column screen's text, carried over
    vdcReset();
    memset(edLink(), 0, 25);
    edCase = false;
    for (uint r = 0; r < 25; r++)
      for (uint c = 0; c < 40; c++) *vdcMem(r * 80u + c) = ram[0x0400u + r * 40u + c];
    w80DrawAll();
  } else {
    w80Test();
  }
  w80SpeedHold();                             // 1MHz first: the line jobs from the first frame (turbo leaves at
  for (const uint32_t t = timer_hw->timerawl; timer_hw->timerawl - t < 5000u;) tight_loop_contents();  // a boundary)
  if (!w80Show()) return "w80 on: core 0 never set the VIC up";
  return nullptr;
}

const char* w80MenuLabel() { return "80 COLUMNS"; }
const char* w80MenuValue(int on) { return on ? "On, copper (CTRL+_ X)" : "Off (no copper)"; }   // _: <- (optionsMenu.cpp)

// Core 1: the line jobs going wrong in a good share of the lines (core 0 stalled in their window, line after line:
// at boot, 1 in 3 times, the cycle counter's phase wasn't the VIC's; it only finds it in a badline, and the 80's
// VIC has none): the 40's display for a few frames (badlines), then the 80's again, as !w80 off / on put it right.
W80_OVL_PAIR(w80HealCheck)
template <bool K816> static inline __attribute__((always_inline)) void w80HealCheckBody() {
  const uint32_t now = timer_hw->timerawl, bad = w80Late + w80TooLate;
  if (bad < w80HealBad || w80Quiet) { w80HealBad = bad; w80HealUs = now; return; }   // (counts reset by a show)
  if (now - w80HealUs < 250000u) return;
  const uint32_t d = bad - w80HealBad;
  w80HealBad = bad; w80HealUs = now;
  if (d < 150u) return;                       // (good: a dozen in all; wrong: ~600 in 250ms)
  w80Heals++;
  w80Hide(5);
  const uint32_t t = timer_hw->timerawl;
  while (timer_hw->timerawl - t < 45000u) tight_loop_contents();
  w80SpeedHold();
  if (!w80Show()) copperOn = true;
  w80HealBad = 0; w80HealUs = timer_hw->timerawl;
}

// ---- The copper API: registers, Apply, and running the list ----
extern uint8_t colourRAM[1024];
static inline bool clAvailable() { return feedLoaded && cycleLoaded && w80CartFits(); }
static inline bool clActive() { return clAvailable() && cl()->unlock == 2; }
static inline uint clVicReg(uint a) { return (a >= 0xD000u && a < 0xD400u) ? (a & 0x3Fu) : 0xFFu; }   // (mirrors)

// Core 0, the CPU's write ($D6DC + r).
static void clWrite(uint r, uint8_t v) {
  volatile ClState* const s = cl();
  if (r == 3) {
    if (s->unlock != 2) {                    // C then H unlocks
      s->unlock = v == 0x43u ? 1u : (s->unlock == 1u && v == 0x48u) ? 2u : 0u;
      if (s->unlock == 2u) { d6Read = d6ReadAll; copperOn = true; }
      return;
    }
    s->hold = v & 1u;                        // bit 0: hold the queue's edits (0: make them)
    s->ebN = 0;
    return;
  }
  if (s->unlock != 2) return;
  if (r == 0) { s->addr = (uint16_t)((s->addr & 0x700u) | v); s->ebN = 0; }
  else if (r == 1) { s->addr = (uint16_t)(((v & 0x07u) << 8) | (s->addr & 0xFFu)); s->ebN = 0; }
  else {
    const uint k = s->ebN;
    s->eb[k] = v;
    if (k < 7u) { s->ebN = (uint8_t)(k + 1u); return; }
    s->ebN = 0;                              // the 8th byte: the edit to the queue
    const uint t = s->qTail, nt = (t + 1u) % CL_Q;
    if (nt == s->qHead) { s->dropN++; return; }
    uint8_t* const q = clQ(t);
    for (uint i = 0; i < 8u; i++) q[i] = s->eb[i];
    __dmb();
    s->qTail = (uint8_t)nt;
  }
}

// Core 0, the CPU's read ($D6DC + r), unlocked.
static uint8_t clRead(uint r) {
  volatile ClState* const s = cl();
  if (r == 0) return (uint8_t)s->addr;
  if (r == 1) return (uint8_t)(s->addr >> 8);
  if (r == 2) {                              // the live list, as 8 byte entries ending with line $FFFF
    const uint i = s->addr >> 3, b = s->addr & 7u;
    s->addr = (uint16_t)((s->addr + 1u) & 0x7FFu);
    if (i > s->count) return 0;
    if (i == s->count) return b < 2u ? 0xFFu : 0;
    const ClEv& e = clEv()[i];
    const uint line = e.pos / 63u;
    const uint8_t by[8] = { (uint8_t)line, (uint8_t)(line >> 8), (uint8_t)(e.pos % 63u + 1u), (uint8_t)e.addr,
                            (uint8_t)(e.addr >> 8), e.val, e.mask, 0 };
    return by[b];
  }
  const uint8_t rn = (uint8_t)(s->refusedN + s->dropN);
  const bool refused = rn != s->refusedSeen;
  s->refusedSeen = rn;
  return (uint8_t)(0x80u | (s->qHead != s->qTail ? 0x40u : 0) | (refused ? 0x20u : 0) |
                   ((s->qTail + 1u) % CL_Q == s->qHead ? 0x10u : 0) | CL_VERSION);
}

// emulator.cpp's $D6xx (d6Read / d6Write): the copper's four registers, else the 80 column mode's VDC.
uint8_t d6ReadAll(uint16_t addr) {
  const uint lo = addr & 0xFFu;
  if (lo >= 0xDCu && lo <= 0xDFu && clActive()) return clRead(lo - 0xDCu);
  return vdcOn ? vdcRead(addr) : 0xFFu;      // (the SID's mirror otherwise: not seen while unlocked)
}
void d6WriteAll(uint16_t addr, uint8_t v) {
  const uint lo = addr & 0xFFu;
  if (lo >= 0xDCu && lo <= 0xDFu) { if (clAvailable()) clWrite(lo - 0xDCu, v); return; }
  if (vdcOn) vdcWrite(addr, v);
}
static void clHooks() {
  d6Write = (vdcOn || clAvailable()) ? sidPage : nullptr;   // (sidCapture.cpp: to d6WriteAll())
  d6Read = (vdcOn || clActive()) ? d6ReadAll : nullptr;
}
static void clReset() {                      // the C64's RESET: locked, no list
  memset((void*)cl(), 0, sizeof(ClState));
  cl()->yscroll = 3;                         // the KERNAL's
  clHooks();
}

// A mask other than $FF where the old value can't be had (README: Masked writes).
static bool clMaskBad(uint a) {
  if ((a >> 12) != 0xDu || (a >= 0xD800u && a < 0xDC00u)) return false;   // RAM, colour RAM
  const uint r = clVicReg(a);
  return r == 0xFFu || r == 0x19u || r == 0x1Eu || r == 0x1Fu;            // not the VIC, or ones that act on access
}

static inline uint32_t clRel(uint pos) { return (pos + CL_FRAME - cl()->syncPos) % CL_FRAME; }

// Core 1: this frame's events from place POS on.
static void clSeek(uint pos) {
  volatile ClState* const s = cl();
  const ClEv* const ev = clEv();
  const uint n = s->count, from = clRel(pos);
  uint first = n, left = 0;
  for (uint i = 0; i < n; i++)
    if (clRel(ev[i].pos) >= from) { left++; if (first == n || clRel(ev[i].pos) < clRel(ev[first].pos)) first = i; }
  s->next = (uint16_t)(first == n ? 0 : first);
  s->left = (uint16_t)left;
}

// Core 1: the groups within the limits (CL_GROUPS, each up to CL_GROUP_MAX writes on consecutive cycles).
static bool clGroupsOk() {
  const ClEv* const ev = clEv();
  const uint n = cl()->count;
  uint groups = 0, run = 0;
  for (uint i = 0; i < n; i++) {
    const bool joins = i && ev[i].pos == ev[i - 1].pos + 1u && ev[i].pos / 63u == ev[i - 1].pos / 63u;
    run = joins ? run + 1u : 1u;
    if (!joins) groups++;
    if (run > CL_GROUP_MAX || groups > CL_GROUPS) return false;
  }
  return true;
}

// Core 1: has the beam passed place POS this frame, with its entries all run (none handed over: the caller's)? Then
// an edit there first runs in the next frame, and the list running never meets it half made. In the frame's last
// line with all of it run, everything has.
static bool clPassed(uint pos, uint32_t now) {
  volatile ClState* const s = cl();
  if (!s->synced) return true;               // (nothing runs)
  const uint32_t since = now - s->syncUs;
  if (!s->left && since >= cyclesToUs(CL_FRAME - 63u)) return true;
  const uint r = clRel(pos);
  if (s->left && r >= clRel(clEv()[s->next].pos)) return false;
  return since > cyclesToUs(r) + 2u;
}

static inline bool clSpReg(uint a) { return a == 0xD015u || a == 0xD017u || a == 0xD001u || a == 0xD00Bu || a == 0xD00Du || a == 0xD00Fu; }

// Core 1: entry I out of the live list.
static void clErase(uint i) {
  volatile ClState* const s = cl();
  ClEv* const ev = clEv();
  const uint n = s->count;
  if (clSpReg(ev[i].addr)) s->spDirty = 1;
  memmove(&ev[i], &ev[i + 1u], (n - i - 1u) * sizeof(ClEv));
  s->count = (uint16_t)(n - 1u);
  if (s->left && i < s->next) s->next--;
}

// Core 1: the queue's next edit, made once the beam has passed its place (false: not yet). Bytes as the program
// wrote them: line (2), cycle, address (2), value, mask, op (0 set, 1 remove, 2 clear lines line to address,
// 3 clear all).
static bool clEdit(const uint8_t* q, uint32_t now) {
  volatile ClState* const s = cl();
  ClEv* const ev = clEv();
  const uint line = q[0] | (q[1] << 8), cyc = q[2], a = q[3] | (q[4] << 8), op = q[7];
  auto refuse = [&]() { s->refusedN++; s->refusals++; return true; };
  if (op >= 2u) {                            // the clears: once the beam has passed the last of their entries
    if (op == 2u ? (line > a || a > 311u) : op != 3u) return refuse();   // (op 4-255: refused, the list as it was)
    const uint lo = op == 2u ? line : 0u, hi = op == 2u ? a : 311u;
    uint worst = CL_FRAME, wr = 0;
    for (uint i = 0; i < s->count; i++) {
      const uint l = ev[i].pos / 63u;
      if (l >= lo && l <= hi && (worst == CL_FRAME || clRel(ev[i].pos) > wr)) { worst = ev[i].pos; wr = clRel(worst); }
    }
    if (worst != CL_FRAME && !clPassed(worst, now)) return false;
    for (uint i = s->count; i-- > 0;) { const uint l = ev[i].pos / 63u; if (l >= lo && l <= hi) clErase(i); }
    s->edits++;
    __asm volatile("b 1f\n .space 2\n1:");   // skipped: the flash code after this function stays where it was
    return true;
  }
  if (line > 311u || cyc < 1u || cyc > 63u || (op == 0u && q[6] != 0xFFu && clMaskBad(a))) return refuse();
  const uint pos = line * 63u + cyc - 1u;
  if (!clPassed(pos, now)) return false;
  uint i = 0;
  while (i < s->count && (ev[i].pos < pos || (ev[i].pos == pos && ev[i].addr != a))) i++;
  const bool found = i < s->count && ev[i].pos == pos && ev[i].addr == a;
  if (op == 1u) { if (found) clErase(i); s->edits++; return true; }
  if (clSpReg(a)) s->spDirty = 1;
  if (found) { ev[i].val = q[5]; ev[i].mask = q[6]; s->edits++; return true; }
  const uint n = s->count;
  if (n >= CL_MAX) return refuse();
  memmove(&ev[i + 1u], &ev[i], (n - i) * sizeof(ClEv));
  ev[i] = { (uint16_t)pos, (uint16_t)a, q[5], q[6] };
  s->count = (uint16_t)(n + 1u);
  if (s->left && i <= s->next) s->next++;
  if (!clGroupsOk()) { clErase(i); return refuse(); }
  s->edits++;
  return true;
}

// In 80 columns these are the mode's (README): skipped.
static bool clSkip80(const ClEv& e) {
  const uint line = e.pos / 63u, cyc = e.pos % 63u + 1u, r = clVicReg(e.addr);
  if (cyc >= W80_TRIGGER && cyc <= 57u) return true;
  if (line >= 50u && line <= 250u && (cyc == 5u || (cyc >= 12u && cyc <= 14u))) return true;
  return r == 0x11u || r == 0x16u || r == 0x18u || r == 0x21u || (r >= 0x02u && r <= 0x09u) || (r >= 0x28u && r <= 0x2Bu);
}

// Core 1, every cycle while unlocked: the frame's sync, Apply's swap at line 260, and the next group to core 0. In the
// CPU's overlay (SRAM), as copperCycle(): from flash, its 2KB pushed the line jobs' code out of the XIP cache, and with a
// copper list a job at 1MHz now and then took over 24us: its $D016 pair late, a line of the border's colour.
template <bool K816> static inline __attribute__((always_inline)) void clCycleBody(uint32_t now) {
  volatile ClState* const s = cl();
  const uint32_t seen = w80On ? s->w80Frames : copperSyncs;
  if (seen != s->syncSeen) {                 // a new frame: 80 columns' line 260, else the first badline
    s->syncSeen = seen;
    s->syncUs = w80On ? s->w80FrameUs : cuSyncUs;
    s->syncPos = w80On ? 260u * 63u + 57u : (48u + s->yscroll) * 63u + 54u;   // the first badline's end
    s->synced = 1;
    if (s->left) s->missed += s->left;
    if (!s->grpN) clSeek(s->syncPos);
    else s->left = 0;
    if (s->spDirty && w80On) { s->spDirty = 0; w80BuildStream(w80Flags & 1); }   // the program's sprites as the list moves them
  } else if (s->synced && now - s->syncUs > 45000u) {
    s->synced = 0;                           // no sync (the screen blanked, no badlines): nothing runs
    s->left = 0;
  }
  if (!s->grpN && !s->hold)                  // the queue's edits (a few a call: core 1 has the 80's lines too)
    for (uint k = 0; k < 4u && s->qHead != s->qTail; k++) {
      __dmb();
      if (!clEdit(clQ(s->qHead), now)) break;
      s->qHead = (uint8_t)((s->qHead + 1u) % CL_Q);
    }
  if (!s->synced || s->grpN || !s->left) return;
  const ClEv* const ev = clEv();
  const uint n = s->count;
  while (s->left) {
    const ClEv& e = ev[s->next];
    const uint32_t at = s->syncUs + cyclesToUs(clRel(e.pos));
    // Handed over in a badline, core 0 would get it only after the CPU's stall (cycle 55 on): then from before
    // that badline's stall instead (the CPU loses nothing it hadn't lost to the VIC).
    uint lead = w80On ? CL_LEAD80_US : CL_LEAD_US;
    if (w80On && !w65Turbo) {                // (from cycle 20 of the line before, core 1 can be late: core 0 takes it
                                             // with that line's job, not by a stop of its own just before the $D016 pair)
      const uint hp = (e.pos + CL_FRAME - CL_LEAD80_US) % CL_FRAME, hc = hp % 63u + 1u;
      if (hc >= 4u && hc <= 55u && w80Badline(hp / 63u)) lead += hc + 43u;
    }
    if (!w80On) {
      const uint hp = (e.pos + CL_FRAME - CL_LEAD_US) % CL_FRAME, hl = hp / 63u, hc = hp % 63u + 1u;
      if (hl >= 48u && hl <= 247u && (hl & 7u) == s->yscroll && hc >= 4u && hc <= 55u) lead += hc - 3u;
    }
    if ((int32_t)(now - (at - lead)) < 0) return;
    const bool skip80 = w80On;
    if (skip80 && clSkip80(e)) {
      s->skipped++;
      s->next = (uint16_t)((s->next + 1u) % n);
      s->left--;
      continue;
    }
    uint g = 1;
    while (g < s->left && g < CL_GROUP_MAX && s->next + g < n) {
      const ClEv& f = ev[s->next + g];
      if (f.pos != e.pos + g || f.pos / 63u != e.pos / 63u || (skip80 && clSkip80(f))) break;
      g++;
    }
    s->grpFirst = s->next;
    s->grpAtUs = at;
    s->next = (uint16_t)((s->next + g) % n);
    s->left = (uint16_t)(s->left - g);
    s->handUs = now;
    s->grpN = (uint16_t)g;                   // (last: core 0 goes by it)
    copperDue = true;
    boundaryRequest();
    return;
  }
}

// Cycles from now to cycle C (mod 63), as w80PlanRun() counts them.
static inline uint32_t clPlanDist(uint32_t c) { return (c + 126u - (64u - vicCycleWord)) % 63u; }

// Turbo with the 80 columns: off the bus from N cycles before the side borders' $D016 pair (56, 57, by DMA) to its end.
static inline void clPairClear(uint n) {
  if (!w65Turbo || !w80On || !w80PairArmed()) return;
  for (uint c = vicCycle(); c + n >= 54u && c <= 57u; c = vicCycle()) tight_loop_contents();
}
// The 80 columns: the raster line and cycle now, from the last line job's (as w80Boundary() counts them): no reads of the
// VIC, which take 2-3 cycles, or until cycle 7 when sprites 1-4's DMA stalls them. False: not known.
static inline bool clBeam(uint& line, uint& now, uint32_t& nowUs) {
  if (!w80On || !w80Known) return false;
  do { now = vicCycle(); nowUs = timer_hw->timerawl; } while (vicCycle() != now);
  const uint32_t el = (uint32_t)(((uint64_t)(nowUs - w80LastUs) * 64568u) >> 16);   // cycles
  const int32_t k = (int32_t)(cartSram[W80_LASTCYC_OFFSET] + el) - (int32_t)now + 31;
  if (el > 63u * 20u) return false;          // (no job for 20 lines)
  line = (w80Line + (k > 0 ? (uint32_t)k / 63u : 0u)) % CL_LINES;
  return true;
}
// At 1MHz, held in a badline: is the list's next group in the line after it (LINE + 1)? The CPU would be stalled until 55,
// and then by the sprites until 7: too late for it. So held on, until core 1 hands it over.
static inline bool clNextLine(uint line) {
  volatile ClState* const s = cl();
  if (!w80On || w65Turbo || !s->left || !w80Badline(line)) return false;
  const uint p = clEv()[s->next].pos;
  return p / 63u == line + 1u && p % 63u + 1u < W80_TRIGGER;
}
static inline bool clDueIn(uint line) {
  volatile ClState* const s = cl();
  if (!clAvailable() || !s->grpN) return false;
  const uint p = clEv()[s->grpFirst].pos;
  return p / 63u == line && p % 63u + 1u < 12u;
}
static bool clRunOne();
static void clRun() {
  volatile ClState* const s = cl();
  while (clRunOne()) {                       // (the line jobs and their plans go on meanwhile)
    for (const uint32_t t0 = timer_hw->timerawl; !s->grpN && s->left && timer_hw->timerawl - t0 < 70u;) {
      if (copperDue) { copperDue = false; w80Boundary(); }
      if (w80PlanN || w80Plan2Op || w80Plan3Op[0]) w80PlanRun();
    }
    if (!s->grpN) return;
  }
}
// Core 0 (copperBoundary()): core 1's group. Masked values first (the CPU is held here, so nothing writes the
// registers before the group does), then the first write in its cycle and the rest back to back, each with BA HIGH.
// One group; true: stay, the next is in the line after this badline.
static bool clRunOne() {
  volatile ClState* const s = cl();
  const uint n = s->grpN;
  const ClEv* const e = clEv() + s->grpFirst;
  const uint32_t at = s->grpAtUs;
  // 1MHz: a line's planned writes that are near first (taken just before the $D016 pair, the work here went past it).
  if (w80On && !w65Turbo) while (w80PlanN && clPlanDist(w80PlanCyc) <= 20u) w80PlanRun();
  if (w80On) {
    // Early (80 columns' lead): left for the line's trigger to bring core 0 here again, after the line's own job
    // (copperBoundary() runs it first), if that comes in time; else taken now, its job run from the hold's wait.
    const int32_t left = (int32_t)(at - timer_hw->timerawl);
    const uint toTrig = (cartSram[W80_TRIGCYC_OFFSET] + 8u + 63u - vicCycle()) % 63u;
    uint l = 0, c = 0;
    uint32_t u = 0;
    // (At 1MHz not to a badline's: it comes after the stall.)
    const bool stall = !w65Turbo && clBeam(l, c, u) && w80Badline(c < cartSram[W80_TRIGCYC_OFFSET] ? l : l + 1u);
    if (left > 45 && left - (int32_t)cyclesToUs(toTrig) >= 20 && !stall) return false;
  }
  { const uint32_t tk = (timer_hw->timerawl - s->handUs) / 4u; s->takeHist[tk > 7u ? 7u : tk]++; }
  if ((int32_t)(timer_hw->timerawl - at) > COPPER_LATE_US) { s->missed += n; s->grpN = 0; return false; }
  uint8_t v[CL_GROUP_MAX];
  const uint32_t s1 = lastBusSample, s2 = stallBusSample;
  const bool st = lastReadStalled;
  for (uint i = 0; i < n; i++) {
    const uint a = e[i].addr, m = e[i].mask;
    uint val = e[i].val;
    if (m != 0xFFu) {
      clPairClear(4u);
      const uint old = (a >> 12) != 0xDu ? ram[a] : (a >= 0xD800u && a < 0xDC00u) ? (colourRAM[a - 0xD800u] & 0x0Fu)
                                                                                    : readIOByte((uint16_t)a);
      val = (old & ~m) | (val & m);
    }
    if (w80On) {                             // the shared sprite registers: bits 1-4 the board's
      const uint r = clVicReg(a);
      for (uint k = 0; k < 6; k++) if (r == W80_SP_REGS[k]) val = (val & W80_PROG_SP) | w80BoardSp(k);
    }
    v[i] = (uint8_t)val;
  }
  while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);
  { const int32_t arr = (int32_t)(timer_hw->timerawl - (at - CL_EARLY_US)); if (arr > 0) s->lateHist[arr / 4 > 7 ? 7 : arr / 4]++; }
  // At 1MHz the 80's line job only plans its writes (the $D016 pair in cycles 56-57, a row's colour), which the
  // 1MHz core makes between its ops: none while this holds the CPU, so they're made here, the ones due before the
  // group's cycle (a group on every line took every line's pair: the display healed over and over).
  const bool plan = w80On && !w65Turbo;
  while ((int32_t)(timer_hw->timerawl - (at - CL_EARLY_US)) < 0) {
    if (w80On && copperDue) { copperDue = false; w80Boundary(); }   // the line's trigger: its job
    if (plan && (w80PlanN || w80Plan2Op || w80Plan3Op[0])) w80PlanRun();
  }
  if (plan) {
    const uint gc = e[0].pos % 63u + 1u;
    for (const uint32_t t0 = timer_hw->timerawl; timer_hw->timerawl - t0 < 70u;) {
      if (!w80PlanN && (w80Plan2Op || w80Plan3Op[0])) w80PlanRun();   // (the next one in: it moves them on)
      if (!w80PlanN || clPlanDist(w80PlanCyc) >= clPlanDist(gc)) break;
      w80PlanRun();
    }
  }
  // The time only says roughly which line: the raster itself from the VIC (the CPU is held, so these reads are
  // the board's), then whole lines counted on the cycle counter. The read's line is the counter's after it unless
  // that has just gone round (cycle 1-2: read again).
  uint line = 0, now = 0;
  uint32_t nowUs = 0;
  if (clBeam(line, now, nowUs)) s->yscroll = (uint8_t)(w80D011 & 7u);
  else for (uint k = 0; k < 3; k++) {
    clPairClear(6u);
    const uint hi = readIOByte(0xD011), lo = readIOByte(0xD012);
    now = vicCycle();
    nowUs = timer_hw->timerawl;
    line = ((hi & 0x80u) << 1) | lo;
    s->yscroll = (uint8_t)(hi & 7u);
    if (now >= 3u) break;
  }
  {
    const int32_t left = (int32_t)(at - timer_hw->timerawl);           // us to the write cycle, by the clock
    const int32_t real = (int32_t)e[0].pos - (int32_t)(line * 63u + now - 1u);   // cycles to it, by the raster
    int32_t err = real - left + 32;           // the guess's error (cycles; the raster later = negative)
    s->errHist[err < 0 ? 0 : err >= 64 ? 7 : err / 8]++;
  }
  lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
  const uint cyc = e[0].pos % 63u + 1u, before = cyc == 1u ? 63u : cyc - 1u;
  const uint want = cyc == 1u ? (e[0].pos / 63u + CL_LINES - 1u) % CL_LINES : e[0].pos / 63u;   // 'before's line
  int ahead = (int)want - (int)(before >= now ? line : line + 1u);  // whole lines still to go
  if (ahead < -(int)CL_LINES / 2) ahead += CL_LINES;
  if (ahead >= (int)CL_LINES / 2) ahead -= CL_LINES;
  s->lineOff[ahead < -3 ? 0 : ahead > 3 ? 6 : ahead + 3]++;
  if (ahead > 0) {
    uint32_t* const lg = (uint32_t*)s->aheadLog[s->aheadN & 1u];
    lg[0] = (line << 16) | now; lg[1] = e[0].pos | ((uint32_t)(ahead & 0xFF) << 24); lg[2] = (uint32_t)(int32_t)(at - timer_hw->timerawl);
    s->aheadN = s->aheadN + 1u;
  }
  if (ahead > 8) { s->missed += n; s->grpN = 0; return false; }   // the time far out (no sync really): not held for it
  // Its cycle gone by (core 0 came late): written now, late in the line, not held a whole line for the next one,
  // which took the next line's 80 column job and made the next group late too, down a list with one on every line.
  // Else waited for by the distance from the raster read, then the cycle itself for the last few us. (Waiting for
  // 'before' by the cycle alone missed it when the read ended in it or just before: the next line's, a line late,
  // with the CPU held over that line's trigger: its 80 column job lost. The test cart's group in line 100 cycle 10.)
  if (ahead < 0) { s->missed += n; s->lateLog[s->lateN & 3u] = (line << 23) | (now << 17) | e[0].pos; s->lateN = s->lateN + 1u; }
  else {
    const uint d = (before >= now ? before - now : before + 63u - now) + (uint)ahead * 63u;   // cycles to 'before'
    // The time only to 2us before 'before' (the raster read's own time and cyclesToUs() are good to about 1us),
    // then the cycle exact poll, at most 4us: if 'before' went by meanwhile, the write goes now, a cycle or two
    // late, which the test's targets and the VIC's registers take as well; a line late they don't, and the CPU held
    // for it misses the line's trigger. (No 70us timeouts left: a wait can't run into the next line any more.)
    const uint32_t due = nowUs + cyclesToUs(d);
    while ((int32_t)(timer_hw->timerawl - (due - 2u)) < 0);
    const uint32_t t = timer_hw->timerawl;
    while (vicCycle() != before && timer_hw->timerawl - t < 4u);   // (gone by: written now, a cycle or two late)
  }
  for (uint i = 0; i < n; i++) {
    if (i) while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm));   // the one before has been taken
    const uint32_t t = timer_hw->timerawl;
    while (!(sio_hw->gpio_in & (1u << BA)) && timer_hw->timerawl - t < 60u);
    clPairClear(1u);                         // (a late one: its place is never here, clSkip80())
    const uint a = e[i].addr;
    if ((a >> 12) == 0xDu) {
      writeIOByte((uint16_t)a, v[i]);
      if (a >= 0xD800u && a < 0xDC00u) colourRAM[a - 0xD800u] = (uint8_t)(v[i] | 0xF0u);
    } else {
      writeByte((uint16_t)a, v[i]);
      ram[a] = v[i];
    }
  }
  s->done += n;
  s->grpN = 0;
  return clNextLine(e[0].pos / 63u);
}

// welcome() (core 0, at $E444, once a reset), through writeC64ScreenMemory(): its text into the 80 columns' screen as
// well, when they show, in the same columns (the 40's $0400 gets it too: its bus check, and what CTRL + <- X shows).
// Spaces are skipped: its wipes between passes leave the text, and BASIC's READY. isn't written over. (Core 1 used to
// ask core 0, every 50ms up to 60 times, to read the 40 column banner back and copy it: 80 bus reads, over a line, so
// a line's jobs were lost at each try, for 3s whenever the banner wasn't CHIMERA-64's: a cart's start, ~75 a boot.)
extern uint8_t ascii_to_screencode(char c);
void w80WelcomeText(unsigned x, unsigned y, const char* str) {
  if (!edArmed || !ed80 || y >= 25u) return;
  const uint scr = vdcScreen();
  for (uint i = 0; str[i] && x + i < 80u; i++) {
    const uint8_t c = ascii_to_screencode(str[i]);
    if (c != 0x20u) *vdcMem(scr + y * 80u + x + i) = c;
  }
}

// Core 1, every cycle: from flash, its ~4KB of code kept the shared XIP cache's lines going, and core 0's line jobs
// (flash code too) then missed it, in some layouts 20-30us a line now and then: past the 1MHz plan's cycle 56 (a line
// of the border's colour across the side borders). A copy in the 6510's CPU overlay (SRAM, its room after the JIT:
// ld/section_copy_to_ram_text.incl); the 65816's in its overlay (copperCycle816()).
// Core 1: is a copper group waiting for core 0, or due within US?
static inline bool clNear(uint32_t us) {
  volatile ClState* const s = cl();
  if (!clActive() || !s->synced) return false;
  if (s->grpN) return true;
  return s->left && (int32_t)(s->syncUs + cyclesToUs(clRel(clEv()[s->next].pos)) - timer_hw->timerawl) < (int32_t)us;
}
template <bool K816> static inline __attribute__((always_inline)) void copperCycleBody();
OVL_W80(clCycleRam) static void clCycleRam(uint32_t now) { clCycleBody<false>(now); }
OVL816_W80(clCycle816) static void clCycle816(uint32_t now) { clCycleBody<true>(now); }
OVL_W80(copperCycleRam) static void copperCycleRam() { copperCycleBody<false>(); }
OVL816_W80(copperCycle816) static void copperCycle816() { copperCycleBody<true>(); }   // (the 65816's overlay)
void copperCycle() { if (USE_65816) copperCycle816(); else copperCycleRam(); }
template <bool K816> static inline __attribute__((always_inline)) void copperCycleBody() {
  if (__builtin_expect(edArmed && ed80 != w80On, 0)) { w80Swap(); return; }
  if (__builtin_expect(w80BootCint, 0)) return;   // armed at boot: nothing until the first CINT
  if (__builtin_expect(reset, 0) && clAvailable() && cl()->unlock) clReset();
  if (w80On) {
    w80TurboCheck();
    if (K816) { w80QuietCheck816(); w80Cycle816(); } else { w80QuietCheckRam(); w80CycleRam(); }
    // (Up to 553us measured, and a group goes to core 0 up to 116us before its time: not started with one due within
    // 900us. With 500 the frame's first was handed over late now and then, past its line's $D016 pair: a border line.)
    const uint32_t rc = timer_hw->timerawl - w80RowColUs;
    if (rc >= 20000u && (rc >= 60000u || !clNear(900u))) w80ColoursAsR39();
    if (w80On) { if (K816) w80HealCheck816(); else w80HealCheckRam(); }
    if (w80On && memcmp(w80SpSeen, w80SpBuilt, sizeof w80SpBuilt)) {   // the program's sprites changed: the
      memcpy(w80SpBuilt, w80SpSeen, sizeof w80SpBuilt);                 // stream again (a frame may be mixed)
      w80BuildStream(w80Flags & 1);
    }
  }
  const uint32_t now = timer_hw->timerawl;
  if (!(sio_hw->gpio_in & (1u << BA))) {
    if (!cuBaLow) cuBaLow = now | 1u;
    else if (__builtin_expect(cl()->pauseUs, 0) && now - cuBaLow >= 34u && now - cuLastBadUs > 1500) {
      const uint us = cl()->pauseUs;          // !copper pause: busy as the frame's first badline ends (a test)
      cl()->pauseUs = 0;
      while (timer_hw->timerawl - now < us) tight_loop_contents();
    }
  } else {
    // A badline: BA LOW from cycle 12 to 54 (43 cycles; some may be missed while core 1 is busy). Sprites' are
    // at most 19. The first after a gap (badlines are 8 lines, ~511us, apart) is the frame's first. Timed, not
    // counted: a busy core 1 sees fewer samples, and a missed first badline put the sync a row late.
    if (cuBaLow && now - cuBaLow >= 30u) {
      if (now - cuLastBadUs > 1500) {
        // Seen here in cycle 55 or 56. Later: core 1 was busy as BA rose (25us, once in minutes), and the time as it is
        // put the frame's writes as much later, each past its cycle. The cycle counter says how much (up to a line).
        const uint late = cycleLoaded ? (vicCycle() + 63u - 55u) % 63u : 0u;
        cuSyncUs = now;
        if (late >= 2u && late <= 60u) { cuSyncUs = now - cyclesToUs(late); cl()->syncFix = cl()->syncFix + 1u; }
        cuNext = 0; copperSyncs++; wideNext = 1;
      }
      cuLastBadUs = now;
    }
    cuBaLow = 0;
  }
  if (wideOn && wideNext && (int32_t)(now - wideAtUs(wideNext)) >= 0) {
    wideCopy(wideNext % WIDE_ROWS);
    wideNext = wideNext < WIDE_ROWS ? wideNext + 1u : 0u;
  }
  if (copperDue) { boundaryRequest(); return; }  // (again: core 0 may have just cleared it)
  if (copperWriteCount) return;                         // core 0 still busy with the last one
  if (clActive()) { if (K816) clCycle816(now); else clCycleRam(now); }
  if (cuNext < copperCount) {
    const CopperEvent& e = copperList[cuNext];
    const uint32_t at = cuSyncUs + cyclesToUs(e.rel);
    if (e.addr == COPPER_STREAM) {           // core 1's own: the border text's stream from its start
      if ((int32_t)(now - at) >= 0) { if (idleLoaded) btRestartK<K816>(); cuNext++; }
    } else if ((int32_t)(now - (at - COPPER_LEAD_US)) >= 0) {
      cuNext++;
      if (e.addr == COPPER_BLOCK) {
        if (e.val >= COPPER_BLOCKS || !copperBlockLen[e.val]) return;
        copperWrites = copperBlock[e.val];
        copperAtUs = at;
        copperWriteCount = copperBlockLen[e.val];
      } else {
        copperOne = { e.addr, e.val };
        copperWrites = &copperOne;
        copperAtUs = at;
        copperWriteCount = 1;
      }
      copperDue = true;
      boundaryRequest();
    }
  }
}

// Core 0: one write, in a cycle of its own with BA HIGH (BA LOW may be past its 3 notice cycles: AEC LOW, and the
// write would be lost). What the CPU had queued goes first (a boundary has no READ outstanding; a WRITE has no
// result to collect).
static void copperWrite(uint16_t a, uint8_t v) {
  while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);
  const uint32_t t = timer_hw->timerawl;
  while (!(sio_hw->gpio_in & (1u << BA)) && timer_hw->timerawl - t < 60);
  if ((a >> 12) == 0xD) {
    writeIOByte(a, v);
  } else {
    writeByte(a, v);
    ram[a] = v;
  }
}

// Core 0: the colour RAM the display state's (ON: all the cells' colours), or the CPU's again (the 40 column
// screen's colours, emulator.cpp's copy).
extern uint8_t colourRAM[1024];
static void w80ColourRam(bool on) {
  uint8_t* const cc = cartSram + W80_CELLCOL_OFFSET;
  for (uint i = 0; i < 1000u; i++) {
    writeIOByte((uint16_t)(0xD800u + i), (uint8_t)((on ? cc[i] : colourRAM[i]) & 0x0Fu));
    if (on) cc[i] &= 0x0Fu;
  }
}

void copperBoundary() {
  copperDue = false;                         // first: anything core 1 hands over from here is seen next time
  if (watTarget) {                           // !wat: where writes aimed at a cycle really go
    const uint8_t was = readIOByte(0xD020);
    for (uint i = 0; i < 64; i++) {
      writeAtCycle(watTarget, 0xD020, was);
      while (pio_sm_get_pc(emulatorPIO, sm) == (uint)bmPioOffsetSM0);   // it has started...
      while (pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);   // ...and is done (PHI2 HIGH is over)
      watSeen[i] = (uint8_t)vicCycle();
    }
    watTarget = 0;
  }
  if (w80SetupReq) {
    if (w80SetupReq == 1) w80Setup();
    else if (w80SetupReq == 3) w80VicApply();
    else if (w80SetupReq == 6) {             // blank: the rest of this frame black too (its border is open)
      c64Poke(0xD015, 0);
      c64Poke(0xD021, 0);
      c64Poke(0xD011, (uint8_t)((w80D011 | 0x08u) & ~0x10u));
    }
    else if (w80SetupReq == 4) { if (edArmed) { edHookSet(false); vdcSetOn(false); } }
    else if (w80SetupReq == 7) {             // !w80 vic: the VIC's registers read back (not $D01E/$D01F: reading clears them)
      const uint32_t s1 = lastBusSample, s2 = stallBusSample;
      const bool st = lastReadStalled;
      for (uint i = 0; i < 0x2Fu; i++) cartSram[W80_HITS_OFFSET + i] = (i == 0x1Eu || i == 0x1Fu) ? 0 : readIOByte((uint16_t)(0xD000u + i));
      lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
    }
    else if (w80SetupReq == 9) {             // the display state on (core 1 has the cells' colours ready)
      w80Flags = (uint8_t)(w80Flags | 0x10u);
      w80ColourRam(true);
      writeIOByte(0xD018, w80D018Hw());
      writeIOByte(0xD021, 0);
    }
    else if (w80SetupReq == 10) {            // off: the idle state again from the next frame
      w80Flags = (uint8_t)(w80Flags & ~0x10u);
      w80ColourRam(false);
      writeIOByte(0xD018, w80D018Hw());
      for (uint i = 0; i < 4; i++) writeIOByte((uint16_t)(0xD027u + W80_SP0 + i), 0);
    }
    else w80Restore(w80SetupReq == 5);
    w80SetupReq = 0;
  }
  if (w80On) w80Boundary();
  if (w80Lines) w80Run();
  if (barsLines) {                           // !bars: border colour stripes, the CPU held meanwhile
    const uint16_t a = barsAddr;
    const uint8_t was = a == 0xD020 ? readIOByte(0xD020) : barsValB;
    const bool pair = barsB == (barsA == 63 ? 1 : barsA + 1);
    for (uint32_t n = barsLines; n; n--) {
      writeAtCycle(barsA, a, barsColour);
      // The next cycle: queued at once (the bus program does them back to back); writeAtCycle() would first wait
      // for the first to finish, which is already in that cycle, and so wait a whole line.
      if (pair) { if ((a >> 12) == 0xD) writeIOByte(a, was); else writeByte(a, was); }
      else writeAtCycle(barsB, a, was);
    }
    barsLines = 0;
  }
  if (copperFillLen) {
    for (uint i = 0; i < copperFillLen; i++) copperWrite((uint16_t)(copperFillAddr + i), copperFillVal);
    copperFillLen = 0;
  }
  if (copperFlushLen) {
    copperFlushT0 = timer_hw->timerawl;
    const uint a0 = copperFlushAddr, n = copperFlushLen;
    for (uint i = 0; i < n; i++) copperWrite((uint16_t)(a0 + i), ram[(a0 + i) & 0xFFFF]);
    // Read it back from the C64 (a boundary has no READ outstanding), and write again what didn't take. The CPU's
    // interrupt sampling state is put back: these reads aren't its.
    const uint32_t s1 = lastBusSample, s2 = stallBusSample;
    const bool st = lastReadStalled;
    uint bad = 0, still = 0;
    for (uint pass = 0; pass < 4; pass++) {
      uint wrong = 0;
      for (uint i = 0; i < n; i++) {
        const uint16_t a = (uint16_t)(a0 + i);
        if (readByte(a) != ram[a]) { wrong++; copperWrite(a, ram[a]); }
      }
      if (pass == 0) bad = wrong;
      still = wrong;
      if (!wrong) break;
    }
    lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
    copperFlushBad = (uint16_t)bad;
    copperFlushStill = (uint16_t)still;
    copperFlushT1 = timer_hw->timerawl;
    copperFlushLen = 0;
  }
  if (clAvailable() && cl()->grpN) clRun();
  const uint n = copperWriteCount;
  if (!n) return;
  const uint32_t at = copperAtUs;
  if ((int32_t)(timer_hw->timerawl - at) > COPPER_LATE_US) {
    copperMissed++;
  } else {
    const CopperWrite* w = copperWrites;
    while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);
    while ((int32_t)(timer_hw->timerawl - at) < 0);
    for (uint i = 0; i < n; i++) copperWrite(w[i].addr, w[i].val);
    copperDone += n;
  }
  copperWriteCount = 0;
}

// Core 1: have core 0 write C64 RAM from the RAM cache (at its next instruction boundary) and wait for it.
static void copperFlush(uint addr, uint len) {
  if (copperFlushLen) { printf("ERR copper: the last flush isn't done yet: $%04X-$%04X not written\n", addr, addr + len - 1); return; }
  copperFlushAddr = (uint16_t)addr;
  copperFlushLen = (uint16_t)len;
  copperFlushT0 = 0;
  copperDue = true;
  const uint32_t t = timer_hw->timerawl;
  while (copperFlushLen && timer_hw->timerawl - t < 2000000) boundaryRequest();
  if (copperFlushLen) {
    printf("ERR copper: core 0 didn't finish $%04X-$%04X in 2s (%s)\n", addr, addr + len - 1,
      copperFlushT0 ? "it started" : "never started: no instruction boundary");
    return;
  }
  printf("OK copper flush $%04X-$%04X: started after %luus, took %luus\n", addr, addr + len - 1,
    (unsigned long)(copperFlushT0 - t), (unsigned long)(copperFlushT1 - copperFlushT0));
  if (copperFlushBad) printf("%s copper: $%04X-$%04X: %u of %u bytes didn't read back, %u still wrong after 3 retries\n",
    copperFlushStill ? "ERR" : "OK", addr, addr + len - 1, copperFlushBad, len, copperFlushStill);
}

// Core 1: fill I/O (colour RAM) with one byte (at core 0's next boundary) and wait for it.
static void copperFill(uint addr, uint len, uint val) {
  copperFillAddr = (uint16_t)addr;
  copperFillVal = (uint8_t)val;
  copperFillLen = (uint16_t)len;
  copperDue = true;
  const uint32_t t = timer_hw->timerawl;
  while (copperFillLen && timer_hw->timerawl - t < 2000000) boundaryRequest();
  if (copperFillLen) printf("ERR copper: core 0 didn't fill $%04X-$%04X in 2s\n", addr, addr + len - 1);
}

// Core 1: one I/O write now (at core 0's next boundary), with the copper on or off.
static void copperNow(uint addr, uint val) {
  const uint32_t t = timer_hw->timerawl;
  while (copperWriteCount && timer_hw->timerawl - t < 100000);
  copperOne = { (uint16_t)addr, (uint8_t)val };
  copperWrites = &copperOne;
  copperAtUs = timer_hw->timerawl;
  copperWriteCount = 1;
  copperDue = true;
  while (copperWriteCount && timer_hw->timerawl - t < 200000) boundaryRequest();
}

static void printCopper() {
  printf("OK copper %s, sync line %u, %lu syncs, %lu writes, %lu skipped (late), %u events\n",
    copperOn ? "on" : "off", copperSync(), (unsigned long)copperSyncs, (unsigned long)copperDone,
    (unsigned long)copperMissed, copperCount);
  for (uint i = 0; i < copperCount; i++)
    if (copperList[i].addr == COPPER_STREAM) printf("  line %3u cycle %2u: border text stream restart\n",
      copperList[i].line, copperList[i].cycle);
    else if (copperList[i].addr == COPPER_BLOCK) printf("  line %3u cycle %2u: block %u (%u writes)\n",
      copperList[i].line, copperList[i].cycle, copperList[i].val, copperList[i].val < COPPER_BLOCKS ?
      copperBlockLen[copperList[i].val] : 0u);
    else printf("  line %3u cycle %2u: %04X = %02X\n", copperList[i].line, copperList[i].cycle, copperList[i].addr,
      copperList[i].val);
}

static void copperBorder(uint d011) {
  copperCount = 0;
  copperSyncLine = 48 + (d011 & 7);
  copperAdd(249, 20, 0xD011, d011 & ~0x88u);  // bit 7: the raster IRQ line's bit 8, written as 0
  copperAdd(280, 20, 0xD011, d011 & ~0x80u);
}

static void copperStart() {
  cuNext = copperCount; cuBaLow = 0; cuLastBadUs = timer_hw->timerawl - 100000u;
  copperOn = true;
}

// ---- Sprites in the top and bottom borders (!sprites) ----
// 4 bands of the 8 sprites, unexpanded (24 x 21 pixels): 192 pixels, 24 columns of text, centred. Each band holds
// two rows (sprite lines 1-8 and 11-18). The copper moves all 8 to the next band in the line the last one ends
// (its Y + 21), from cycle 12: after the old band's last fetches (sprites 3-7: cycles 1-10) and before the VIC
// compares Y in cycle 55, so the new band starts in the next line (with the band's 8 colours: 24 writes). Every
// frame it also writes the set up (block 4: on, X), so nothing else has to keep it. A sprite of a band is a third
// of its text rows, or an icon (!spriteicon). The images are C64 RAM at $2000-$27FF (pointers 128-159),
// written once (and on !spritetext) by core 0 from the RAM cache. No feed needed: either layout.
#define SP_BANDS 4
#define SP_ROWS (SP_BANDS * 2)
#define SP_DATA 0x2000u
static const uint16_t spBandY[SP_BANDS] = { 10, 31, 250, 271 };   // the line of the Y compare (shown from +1)
static const uint8_t spRowOffset[2] = { 1, 11 };
static char LATE(spText)[SP_ROWS][25];
static uint8_t LATE(spColour);                                     // + 1 (0: white)
static bool LATE(spOn);
static uint8_t LATE(spIcon)[SP_BANDS][8];                         // 0: the band's text, else SP_ICONS[n - 1]
static uint8_t LATE(spSlotColour)[SP_BANDS][8];                   // + 1 (0: !sprites colour)

// Built-in icons, 24 x 21 hires. Vertical strokes are 2 pixels wide, as in the C64's font: on a PAL picture a single
// hires pixel in colour smears into the background (only the horizontal strokes showed, as coloured lines).
struct SpriteIcon { const char* name; uint8_t data[63]; };
static const SpriteIcon SP_ICONS[] = {
  { "DISK", { 0xFF, 0xFF, 0xFE, 0xCC, 0x00, 0x7B, 0xCC, 0x00, 0x79, 0xCC, 0x00, 0x79, 0xCC, 0x00, 0x79, 0xCF, 0xFF, 0xE1, 0xC0, 0x00, 0x01, 0xC0, 0x00, 0x01, 0xDF, 0xFF, 0xFD, 0xD8, 0x00, 0x0D, 0xDB, 0xFF, 0xED, 0xD8, 0x00, 0x0D, 0xDB, 0xFF, 0xED, 0xD8, 0x00, 0x0D, 0xDB, 0xFF, 0xED, 0xD8, 0x00, 0x0D, 0xD8, 0x00, 0x0D, 0xD8, 0x00, 0x0D, 0xDF, 0xFF, 0xFD, 0xC0, 0x00, 0x01, 0xFF, 0xFF, 0xFF } },
  { "CHIP", { 0x0D, 0xB6, 0xD8, 0x0D, 0xB6, 0xD8, 0x3F, 0xFF, 0xFE, 0x30, 0x00, 0x06, 0x3E, 0x00, 0x06, 0x3E, 0x00, 0x06, 0x30, 0x00, 0x06, 0x31, 0xFF, 0xDE, 0x31, 0xF8, 0xDE, 0x31, 0xDE, 0xDE, 0x31, 0xF8, 0xDE, 0x31, 0xFF, 0xFE, 0x30, 0x00, 0x06, 0x30, 0x00, 0x06, 0x30, 0x00, 0x06, 0x30, 0x00, 0x06, 0x30, 0x00, 0x06, 0x3F, 0xFF, 0xFE, 0x0D, 0xB6, 0xD8, 0x0D, 0xB6, 0xD8, 0x00, 0x00, 0x00 } },
  { "CLOCK", { 0x00, 0xFF, 0x80, 0x03, 0x80, 0xE0, 0x0E, 0x18, 0x38, 0x18, 0x18, 0x0C, 0x30, 0x18, 0x06, 0x30, 0x18, 0x06, 0x60, 0x18, 0x03, 0x60, 0x18, 0x03, 0xC0, 0x18, 0x01, 0xC0, 0x18, 0x01, 0xF0, 0x18, 0x07, 0xC0, 0x0C, 0x01, 0xC0, 0x06, 0x01, 0x60, 0x03, 0x03, 0x60, 0x01, 0x83, 0x30, 0x00, 0xC6, 0x30, 0x00, 0x06, 0x18, 0x18, 0x0C, 0x0E, 0x18, 0x38, 0x03, 0x80, 0xE0, 0x00, 0xFF, 0x80 } },
  { "BOLT", { 0x00, 0x03, 0xF8, 0x00, 0x07, 0xF0, 0x00, 0x0F, 0xE0, 0x00, 0x1F, 0xC0, 0x00, 0x3F, 0x80, 0x00, 0x7F, 0x00, 0x00, 0xFE, 0x00, 0x01, 0xFC, 0x00, 0x03, 0xFF, 0xFE, 0x07, 0xFF, 0xFC, 0x00, 0x0F, 0xF0, 0x00, 0x1F, 0xE0, 0x00, 0x3F, 0x80, 0x00, 0x7F, 0x00, 0x00, 0xFE, 0x00, 0x01, 0xF8, 0x00, 0x03, 0xF0, 0x00, 0x07, 0xC0, 0x00, 0x0F, 0x80, 0x00, 0x1E, 0x00, 0x00, 0x38, 0x00, 0x00 } },
  { "JOY", { 0x00, 0x3E, 0x00, 0x00, 0x7F, 0x00, 0x00, 0xFF, 0x80, 0x00, 0xFF, 0x80, 0x00, 0x7F, 0x00, 0x00, 0x3E, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x1C, 0x00, 0x0F, 0xFF, 0xF8, 0x1B, 0x80, 0x0C, 0x37, 0xC0, 0x06, 0x37, 0xC0, 0x06, 0x33, 0x80, 0x06, 0x30, 0x00, 0x06, 0x30, 0x00, 0x06, 0x18, 0x00, 0x0C, 0x0F, 0xFF, 0xF8 } },
  { "NOTE", { 0x00, 0x3F, 0xFF, 0x00, 0x3F, 0xFF, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x00, 0x38, 0x03, 0x03, 0xF8, 0x3F, 0x0F, 0xF8, 0xFF, 0x1F, 0xF9, 0xFF, 0x1F, 0xF9, 0xFF, 0x0F, 0xF0, 0xFF, 0x03, 0xC0, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
  { "HEART", { 0x00, 0x00, 0x00, 0x0F, 0xE3, 0xF8, 0x3F, 0xFF, 0xFE, 0x7F, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF, 0x3F, 0xFF, 0xFE, 0x1F, 0xFF, 0xFC, 0x0F, 0xFF, 0xF8, 0x07, 0xFF, 0xF0, 0x03, 0xFF, 0xE0, 0x01, 0xFF, 0xC0, 0x00, 0xFF, 0x80, 0x00, 0x7F, 0x00, 0x00, 0x3E, 0x00, 0x00, 0x1C, 0x00, 0x00, 0x00, 0x00 } },
  { "WARN", { 0x00, 0x1C, 0x00, 0x00, 0x3E, 0x00, 0x00, 0x3E, 0x00, 0x00, 0x77, 0x00, 0x00, 0x77, 0x00, 0x00, 0xE3, 0x80, 0x00, 0xFF, 0x80, 0x01, 0xDD, 0xC0, 0x01, 0xDD, 0xC0, 0x03, 0x9C, 0xE0, 0x03, 0x9C, 0xE0, 0x07, 0x1C, 0x70, 0x07, 0x1C, 0x70, 0x0E, 0x1C, 0x38, 0x0E, 0x00, 0x38, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x1C, 0x38, 0x00, 0x0E, 0x3F, 0xFF, 0xFE, 0x7F, 0xFF, 0xFF, 0x00, 0x00, 0x00 } },
};
#define SP_ICON_COUNT (sizeof SP_ICONS / sizeof SP_ICONS[0])

static const char* const SP_DEFAULT[SP_ROWS] = {
  "CHIMERA-64", "SPRITES IN TOP BORDER", "24 COLUMNS, 8 SPRITES", "MOVED BY THE COPPER",
  "AND IN THE BOTTOM BORDER", "ICONS NEXT", "", "!SPRITETEXT R TEXT" };

static uint8_t spColourNow() { return spColour ? (uint8_t)(spColour - 1) : 1; }

// The images in the RAM cache (core 0 writes them to the C64 with copperFlush()).
static void spBuild() {
  for (uint b = 0; b < SP_BANDS; b++)
    for (uint i = 0; i < 8; i++) {
      uint8_t* img = ram + SP_DATA + (b * 8 + i) * 64;
      memset(img, 0, 64);
      if (spIcon[b][i]) { memcpy(img, SP_ICONS[spIcon[b][i] - 1].data, 63); continue; }
      for (uint j = 0; j < 2; j++) {
        const char* t = spText[b * 2 + j];
        const uint len = strlen(t);
        for (uint line = 0; line < 8; line++)
          for (uint k = 0; k < 3; k++) {
            const uint col = i * 3 + k;
            const char ch = col < len ? t[col] : ' ';
            img[(spRowOffset[j] + line) * 3 + k] = charROM[screenCode(ch) * 8u + line];
          }
      }
    }
}

static void spBlocks() {
  for (uint b = 0; b < SP_BANDS; b++) {
    CopperWrite* w = copperBlock[b];
    uint n = 0;
    for (uint i = 0; i < 8; i++) w[n++] = { (uint16_t)(0xD001 + 2 * i), (uint8_t)spBandY[b] };
    for (uint i = 0; i < 8; i++) w[n++] = { (uint16_t)(0x07F8 + i), (uint8_t)(SP_DATA / 64 + b * 8 + i) };
    for (uint i = 0; i < 8; i++)
      w[n++] = { (uint16_t)(0xD027 + i), spSlotColour[b][i] ? (uint8_t)(spSlotColour[b][i] - 1) : spColourNow() };
    copperBlockLen[b] = (uint8_t)n;
  }
  CopperWrite* w = copperBlock[4];
  uint n = 0;
  for (uint i = 0; i < 8; i++) {
    const uint x = 24 + (320 - 192) / 2 + 24 * i;   // 88 .. 256
    w[n++] = { (uint16_t)(0xD000 + 2 * i), (uint8_t)x };
  }
  w[n++] = { 0xD010, 0x80 };                        // sprite 7's X is 256
  w[n++] = { 0xD017, 0x00 };                        // not expanded
  w[n++] = { 0xD01D, 0x00 };
  w[n++] = { 0xD01C, 0x00 };                        // hires
  w[n++] = { 0xD01B, 0x00 };                        // in front
  w[n++] = { 0xD015, 0xFF };
  copperBlockLen[4] = (uint8_t)n;
}

static void copperBorder(uint d011);
static void copperStart();

static void spritesStart() {
  bool any = false;
  for (uint r = 0; r < SP_ROWS; r++) any |= spText[r][0] != 0;
  if (!any) for (uint r = 0; r < SP_ROWS; r++) strncpy(spText[r], SP_DEFAULT[r], 24);
  copperOn = false;
  spBuild();
  copperFlush(SP_DATA, SP_BANDS * 8 * 64);
  // The open borders show the idle fetch's byte ($3FFF of the VIC's bank) in black behind the sprites: 0, no
  // stripes. (C64 RAM: BASIC's last byte below $4000.)
  ram[0x3FFF] = 0;
  copperFlush(0x3FFF, 1);
  spBlocks();
  copperBorder(0x1B);
  for (uint b = 0; b < SP_BANDS; b++) {
    const uint prev = spBandY[(b + SP_BANDS - 1) % SP_BANDS];
    copperAdd((prev + 21) % 312, 12, COPPER_BLOCK, b);
  }
  copperAdd(300, 12, COPPER_BLOCK, 4);
  spOn = true;
  copperStart();
}

static void spritesOff() {
  copperOn = false;
  spOn = false;
  copperCount = 0;
  copperNow(0xD015, 0x00);
}

static bool spritesCommand(const char* cmd, const char* arg) {
  if (!strcasecmp(cmd, "sprites")) {
    if (!strcasecmp(arg, "on") || !strcasecmp(arg, "text")) spritesStart();
    else if (!strcasecmp(arg, "icons")) {
      // The demo: every icon in the first bottom band, each in a colour of its own.
      static const uint8_t colours[8] = { 15, 5, 1, 7, 12, 3, 2, 8 };
      for (uint i = 0; i < 8; i++) {
        spIcon[2][i] = (uint8_t)(i < SP_ICON_COUNT ? i + 1 : 0);
        spSlotColour[2][i] = (uint8_t)(colours[i] + 1);
      }
      spritesStart();
    }
    else if (!strcasecmp(arg, "off")) spritesOff();
    else if (!strncasecmp(arg, "colour ", 7) || !strncasecmp(arg, "color ", 6)) {
      char* end;
      const unsigned long c = strtoul(strchr(arg, ' ') + 1, &end, 10);
      if (*end || c > 15) { printf("ERR sprites colour 0-15\n"); return true; }
      spColour = (uint8_t)(c + 1);
      if (spOn) spBlocks();
    } else if (*arg) { printf("ERR sprites [on|icons|off|colour N]\n"); return true; }
    printf("OK sprites %s, colour %u, bands at lines %u %u %u %u (+1), images at $%04X\n", spOn ? "on" : "off",
      spColourNow(), spBandY[0], spBandY[1], spBandY[2], spBandY[3], SP_DATA);
    return true;
  }
  if (!strcasecmp(cmd, "spriteicon")) {
    // !spriteicon B S NAME|TEXT [C]: band B's sprite S (0-7, left to right) an icon (or its text again), colour C.
    char* end;
    const unsigned long b = strtoul(arg, &end, 10), i = strtoul(end, &end, 10);
    while (*end == ' ') end++;
    char name[12]; uint k = 0;
    while (*end && *end != ' ' && k < sizeof name - 1) name[k++] = *end++;
    name[k] = 0;
    long c = -1;
    if (*end == ' ') { char* e2; c = (long)strtoul(end + 1, &e2, 10); if (*e2 || c > 15) c = -2; }
    uint icon = 0;
    if (k && strcasecmp(name, "text")) {
      for (uint n = 0; n < SP_ICON_COUNT; n++) if (!strcasecmp(name, SP_ICONS[n].name)) icon = n + 1;
      if (!icon) c = -2;
    }
    if (!k || b >= SP_BANDS || i > 7 || c == -2) {
      printf("ERR spriteicon B S NAME|TEXT [C] (band 0-3, sprite 0-7, colour 0-15); icons:");
      for (uint n = 0; n < SP_ICON_COUNT; n++) printf(" %s", SP_ICONS[n].name);
      printf("\n");
      return true;
    }
    spIcon[b][i] = (uint8_t)icon;
    if (c >= 0) spSlotColour[b][i] = (uint8_t)(c + 1);
    if (spOn) {
      spBuild();
      spBlocks();
      copperFlush(SP_DATA + (b * 8 + i) * 64, 64);
    }
    printf("OK spriteicon %lu %lu %s\n", b, i, icon ? SP_ICONS[icon - 1].name : "text");
    return true;
  }
  if (!strcasecmp(cmd, "spritetext")) {
    // !spritetext R TEXT: row R (0-3 the top border, 4-7 the bottom), 24 columns.
    char* end;
    const unsigned long r = strtoul(arg, &end, 10);
    if (end == arg || r >= SP_ROWS || (*end && *end != ' ')) { printf("ERR spritetext R TEXT (R 0-3 top, 4-7 bottom)\n"); return true; }
    if (*end) end++;
    strncpy(spText[r], end, 24);
    spText[r][24] = 0;
    if (spOn) {
      spBuild();
      copperFlush(SP_DATA + (r / 2) * 8 * 64, 8 * 64);
    }
    printf("OK spritetext %lu \"%s\"\n", r, spText[r]);
    return true;
  }
  return false;
}

// The test picture: a frame, diagonals, and text from the character ROM at a 5 pixel pitch (64 columns).
static void widePlot(uint x, uint y) {
  if (x < 320 && y < 200) wideFb()[(y / 8u) * 320u + (x / 8u) * 8u + (y & 7u)] |= (uint8_t)(0x80u >> (x & 7u));
}
static void wideText(uint col, uint row, const char* t, uint pitch) {
  for (; *t; t++, col++) {
    const uint8_t* g = charROM + screenCode(*t) * 8u;
    for (uint line = 0; line < 8; line++)
      for (uint px = 0; px < pitch && px < 8; px++)
        if (g[line] & (0x80u >> px)) widePlot(col * pitch + px, row * 8u + line);
  }
}
static void wideTest() {
  memset(wideFb(), 0, WIDE_ROWS * 320u);
  for (uint x = 0; x < 320; x++) { widePlot(x, 0); widePlot(x, 199); }
  for (uint y = 0; y < 200; y++) { widePlot(0, y); widePlot(319, y); widePlot(y + 60, y); widePlot(259 - y, y); }
  char b[72];
  for (uint r = 2; r < 24; r += 2) {
    snprintf(b, sizeof b, "ROW %02u THE BOARD DRAWS EVERY PIXEL 0123456789", r);
    wideText(1, r, b, r < 12 ? 8 : 5);
  }
}
static void wideStart() {
  feedOff();
  memset(feedTable, 0, sizeof feedTable);     // $3FFF (the open borders' idle byte) 0 too
  for (uint r = 0; r < 2; r++) memcpy(feedTable + r * 320u, wideFb() + r * 320u, 320);
  feedSource = -3;
  feedStart();
  copperOn = false;
  copperCount = 0;
  // The screen: codes 0-39 in even rows, 40-79 in odd ones; white; the characters at $3000.
  for (uint i = 0; i < 1000; i++) ram[0x400 + i] = (uint8_t)(((i / 40u) & 1u) * 40u + i % 40u);
  copperFlush(0x400, 1000);
  copperFill(0xD800, 1000, 1);
  copperNow(0xD018, 0x1C);
  copperSyncLine = 51;
  wideNext = 0;
  wideOn = true;
  copperStart();
}
static void printFeed();
static bool wideCommand(const char* arg) {
  if (!feedLoaded) { printFeed(); return true; }
  if (!strcasecmp(arg, "on") || !strcasecmp(arg, "test")) {
    if (cartBanked) { printf("ERR wide: its framebuffer uses the cart's SRAM (a cart is attached)\n"); return true; }
    if (!strcasecmp(arg, "test") || !wideOn) wideTest();
    wideStart();
  } else if (!strcasecmp(arg, "off")) {
    wideOn = false;
    copperOn = false;
    feedOff();
  } else if (*arg) { printf("ERR wide on|test|off\n"); return true; }
  printf("OK wide %s: %lu row copies, %lu syncs (screen codes: even rows 0-39, odd 40-79; POKE 53272,28)\n",
    wideOn ? "on" : "off", (unsigned long)wideCopies, (unsigned long)copperSyncs);
  return true;
}

static bool copperCommand(const char* arg) {
  char* end;
  if (!strncasecmp(arg, "pause ", 6)) {
    // !copper pause US (10-60; a test: c64test.py --copper40): core 1 busy that long, once, as BA rises at the end of
    // the next frame's first badline, where the copper takes the frame's time (40 columns).
    const unsigned long us = strtoul(arg + 6, &end, 10);
    if (*end || us < 10 || us > 60 || !clAvailable()) { printf("ERR copper pause 10-60\n"); return true; }
    cl()->pauseUs = (uint8_t)us;
    printf("OK copper pause %lu, %u syncs put right (mod 256)\n", us, (unsigned)cl()->syncFix);
    return true;
  }
  if (!strcasecmp(arg, "api")) {
    if (!clAvailable()) { printf("ERR copper api: needs the cycle counter and no bank switched cart\n"); return true; }
    volatile ClState* const c = cl();
    printf("OK copper api: %s, %u entries live, %u edits queued%s; %lu edits made, %lu refused, %u dropped; %lu written, %lu late, %lu skipped; %s\n",
      c->unlock == 2 ? "unlocked" : "locked", (unsigned)c->count, (unsigned)((c->qTail + CL_Q - c->qHead) % CL_Q),
      c->hold ? " (held)" : "", (unsigned long)c->edits, (unsigned long)c->refusals, (unsigned)c->dropN,
      (unsigned long)c->done, (unsigned long)c->missed, (unsigned long)c->skipped,
      c->synced ? (w80On ? "synced (line 260)" : "synced (badlines)") : "no sync");
    printf("OK copper api: lines to wait at a group's time: <=-3 %lu, -2 %lu, -1 %lu, 0 %lu, 1 %lu, 2 %lu, >=3 %lu\n",
      (unsigned long)c->lineOff[0], (unsigned long)c->lineOff[1], (unsigned long)c->lineOff[2],
      (unsigned long)c->lineOff[3], (unsigned long)c->lineOff[4], (unsigned long)c->lineOff[5],
      (unsigned long)c->lineOff[6]);
    printf("OK copper api: raster - guess (cycles, from <-24 in 8s): %lu %lu %lu %lu %lu %lu %lu %lu; arrived late (4us steps): %lu %lu %lu %lu %lu %lu %lu %lu\n",
      (unsigned long)c->errHist[0], (unsigned long)c->errHist[1], (unsigned long)c->errHist[2], (unsigned long)c->errHist[3],
      (unsigned long)c->errHist[4], (unsigned long)c->errHist[5], (unsigned long)c->errHist[6], (unsigned long)c->errHist[7],
      (unsigned long)c->lateHist[0], (unsigned long)c->lateHist[1], (unsigned long)c->lateHist[2], (unsigned long)c->lateHist[3],
      (unsigned long)c->lateHist[4], (unsigned long)c->lateHist[5], (unsigned long)c->lateHist[6], (unsigned long)c->lateHist[7]);
    printf("OK copper api: core 0 took it after (4us steps): %lu %lu %lu %lu %lu %lu %lu %lu\n",
      (unsigned long)c->takeHist[0], (unsigned long)c->takeHist[1], (unsigned long)c->takeHist[2], (unsigned long)c->takeHist[3],
      (unsigned long)c->takeHist[4], (unsigned long)c->takeHist[5], (unsigned long)c->takeHist[6], (unsigned long)c->takeHist[7]);
    printf("OK copper api: early %lu:", (unsigned long)c->aheadN);
    for (uint i = 0; i < 2; i++) {
      const volatile uint32_t* const lg = c->aheadLog[i];
      printf(" [raster %lu.%lu want %lu.%lu ahead %lu, %ldus left]", (unsigned long)(lg[0] >> 16), (unsigned long)(lg[0] & 0xFFFFu),
        (unsigned long)((lg[1] & 0xFFFFFFu) / 63u), (unsigned long)((lg[1] & 0xFFFFFFu) % 63u + 1u), (unsigned long)(lg[1] >> 24), (long)(int32_t)lg[2]);
    }
    printf("\nOK copper api: the last late (raster, want):");
    for (uint i = 0; i < 4; i++) {
      const uint32_t l = c->lateLog[i];
      printf(" %lu.%lu %lu.%lu;", (unsigned long)(l >> 23), (unsigned long)((l >> 17) & 63u),
        (unsigned long)((l & 0x1FFFFu) / 63u), (unsigned long)((l & 0x1FFFFu) % 63u + 1u));
    }
    printf("\n");
    return true;
  }
  if (!strcasecmp(arg, "on")) {
    copperStart();
  } else if (!strcasecmp(arg, "off")) {
    copperOn = false;
  } else if (!strcasecmp(arg, "clear")) {
    copperCount = 0; cuNext = 0;
  } else if (!strncasecmp(arg, "border", 6)) {
    // The top and bottom borders open: 24 rows (RSEL 0) in line 249, after the 25 row check at line 247 and
    // before the 24 row one at 251; 25 rows again at line 280. XX: $D011 as the program has it ($1B).
    unsigned long v = 0x1B;
    if (arg[6]) {
      v = strtoul(arg + 6, &end, 16);
      if (*end || v > 0xFF) { printf("ERR copper border [XX] ($D011, hex)\n"); return true; }
    }
    copperBorder((uint)v);
  } else if (!strncasecmp(arg, "sync ", 5)) {
    const unsigned long l = strtoul(arg + 5, &end, 10);
    if (*end || l < 48 || l > 55) { printf("ERR copper sync LL (48-55: 48 + YSCROLL)\n"); return true; }
    copperSyncLine = (uint)l;
    copperSort();
  } else if (!strncasecmp(arg, "add ", 4)) {
    const unsigned long l = strtoul(arg + 4, &end, 10), c = strtoul(end, &end, 10);
    const unsigned long a = strtoul(end, &end, 16), v = strtoul(end, &end, 16);
    if (*end || a > 0xFFFF || v > 0xFF || !copperAdd((uint)l, (uint)c, (uint)a, (uint)v)) {
      printf("ERR copper add LLL CC AAAA XX (line 0-311, cycle 1-63 decimal; address, byte hex, 0000: restart the "
             "border text; %u at most)\n", COPPER_MAX);
      return true;
    }
  } else if (*arg) {
    printf("ERR copper [on|off|border [XX]|clear|add LLL CC AAAA XX|sync LL]\n");
    return true;
  }
  printCopper();
  return true;
}

static void printFeed() {
  if (!feedLoaded) printf("OK feed not loaded (it loads with the 80 column mode at boot: !w80 boot on, !save)\n");
  else if (feedDmaError()) return;
  else if (!feedOn) printf("OK feed off\n");
  else if (feedSource == -2) printf("OK feed text (the table: the character ROM at $3000, POKE 53272,28; the "
                                     "borders: a %u byte stream; the copper opens them)\n", btLength);
  else if (feedSource == -3) printf("OK feed wide (the table: the board's framebuffer, a row at a time)\n");
  else if (feedSource == -4) printf("OK feed w80 (the stream, the CPU held)\n");
  else if (feedSource < 0) printf("OK feed %02X\n", feedByte);
  else printf("OK feed ram %04X (the table: C64 RAM as it was then; !feedset to change a byte)\n", feedSource);
}

bool vicFeedCommand(const char* cmd, const char* arg) {
  if (!strcasecmp(cmd, "copper")) return copperCommand(arg);
  if (!strcasecmp(cmd, "wide")) return wideCommand(arg);
  if (!strcasecmp(cmd, "cycle")) {
    // !cycle [sync N]: the counter's check (1ms of samples: each new value one on from the last), or its sync value.
    if (!cycleLoaded) { printf("ERR cycle: no counter (vicfeed off, or pio2 full)\n"); return true; }
    if (!strncasecmp(arg, "sync ", 5)) {
      const unsigned long n = strtoul(arg + 5, nullptr, 10);
      if (n > 31) { printf("ERR cycle sync 0-31 (63 - the cycle at the 32nd BA LOW of a badline)\n"); return true; }
      pio_sm_set_enabled(idlePIO, CYCLE_SM, false);
      idlePIO->instr_mem[cycleOffset + vic_cycle_offset_sync] = pio_encode_set(pio_x, (uint)n);
      pio_sm_set_enabled(idlePIO, CYCLE_SM, true);
    }
    uint steps = 0, wrong = 0, last = vicCycle();
    uint8_t jumps[8][2];
    const uint32_t t = timer_hw->timerawl;
    while (timer_hw->timerawl - t < 40000) {
      const uint c = vicCycle();
      if (c == last) continue;
      steps++;
      if (c != (last == 63 ? 1u : last + 1u)) { if (wrong < 8) { jumps[wrong][0] = (uint8_t)last; jumps[wrong][1] = (uint8_t)c; } wrong++; }
      last = c;
    }
    printf("OK cycle: %u steps in 40ms, %u not one on:", steps, wrong);
    for (uint i = 0; i < wrong && i < 8; i++) printf(" %u>%u", jumps[i][0], jumps[i][1]);
    printf("\n");
    return true;
  }
  if (!strcasecmp(cmd, "wat")) {
    // !wat C: 64 writes aimed at cycle C ($D020, its own value); the cycle each was done in (seen as the bus
    // program got back to its PULL: still that cycle, as the counter only moves on when PHI2 rises again).
    const unsigned long c = strtoul(arg, nullptr, 10);
    if (!cycleLoaded || c < 1 || c > 63) { printf("ERR wat C (1-63; needs the cycle counter)\n"); return true; }
    watTarget = (uint8_t)c;
    copperDue = true;
    const uint32_t t = timer_hw->timerawl;
    while (watTarget && timer_hw->timerawl - t < 2000000) boundaryRequest();
    uint8_t hist[64] = {};
    for (uint i = 0; i < 64; i++) hist[watSeen[i] & 63]++;
    printf("OK wat %lu:", c);
    for (uint i = 0; i < 64; i++) if (hist[i]) printf(" %u x%u", i, hist[i]);
    printf("\n");
    return true;
  }
  if (!strcasecmp(cmd, "bsprites")) {
    // !bsprites on|off: sprites 0-3 in the side borders (2 left, 2 right; multicolour, 3 bands, Y expanded, lines
    // ~100-142): seen only where the border is open. Images at $0340 (pointer 13).
    if (!strcasecmp(arg, "off")) { copperNow(0xD015, 0x00); printf("OK bsprites off\n"); return true; }
    if (strcasecmp(arg, "on")) { printf("ERR bsprites on|off\n"); return true; }
    for (uint r = 0; r < 21; r++) {
      const uint8_t v = r < 7 ? 0x55 : r < 14 ? 0xAA : 0xFF;
      for (uint k = 0; k < 3; k++) ram[0x340 + r * 3 + k] = v;
    }
    ram[0x340 + 63] = 0;
    copperFlush(0x340, 64);
    for (uint i = 0; i < 4; i++) { ram[0x7F8 + i] = 13; }
    copperFlush(0x7F8, 4);
    static const uint16_t xs[4] = { 0x1E0, 0x000, 0x158, 0x170 };   // left: -24..-1 and 0..23; right: 344.., 368..
    static const uint8_t cols[4] = { 2, 5, 7, 14 };
    uint8_t msb = 0;
    for (uint i = 0; i < 4; i++) {
      copperNow(0xD000 + 2 * i, xs[i] & 0xFF);
      copperNow(0xD001 + 2 * i, 100);
      copperNow(0xD027 + i, cols[i]);
      if (xs[i] & 0x100) msb |= (uint8_t)(1u << i);
    }
    copperNow(0xD010, msb);
    copperNow(0xD025, 1);          // %01 white
    copperNow(0xD026, 8);          // %11 orange
    copperNow(0xD01C, 0x0F);       // multicolour
    copperNow(0xD017, 0x0F);       // Y expanded
    copperNow(0xD01D, 0x00);
    copperNow(0xD01B, 0x00);
    copperNow(0xD015, 0x0F);
    printf("OK bsprites on: sprites 0-3 at X $1E0 $000 $158 $170, lines 100-141\n");
    return true;
  }
  if (!strcasecmp(cmd, "sides")) {
    // !sides C [R] [S]: the side borders open: $D016 = $C0 (38 columns) in cycle C, $C8 again in cycle R (5); S
    // seconds (5), the CPU held.
    char* end;
    const unsigned long c = strtoul(arg, &end, 10);
    unsigned long r = 5, secs = 5;
    if (*end) r = strtoul(end, &end, 10);
    if (*end) secs = strtoul(end, &end, 10);
    if (!cycleLoaded || c < 1 || c > 63 || r < 1 || r > 63 || secs > 30 || *end) {
      printf("ERR sides C [R] [S] (cycles 1-63, seconds; needs the cycle counter)\n");
      return true;
    }
    barsA = (uint8_t)c; barsB = (uint8_t)r; barsColour = 0xC0; barsValB = 0xC8; barsAddr = 0xD016;
    barsLines = (uint32_t)(secs * 50u * 312u);
    copperDue = true;
    const uint32_t t = timer_hw->timerawl;
    while (barsLines && timer_hw->timerawl - t < (secs + 5u) * 1000000u) boundaryRequest();
    printf("%s sides %lu %lu\n", barsLines ? "ERR (not done)" : "OK", c, r);
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strcasecmp(arg, "screen")) {
    // !w80 screen: the VDC's screen as text (reverse characters as they are; graphics '#'), the cursor's place.
    char line[84];
    for (uint r = 0; r < 25; r++) {
      uint n = 0;
      for (uint c = 0; c < 80; c++) {
        const uint sc = *vdcMem(vdcScreen() + r * 80u + c) & 0x7Fu;
        char ch = '#';
        if (sc == 0) ch = '@';
        else if (sc <= 26) ch = (char)((edCase ? 'a' : 'A') + sc - 1);
        else if (sc == 27 || sc == 29) ch = (char)(sc + 64);
        else if (sc >= 32 && sc < 64) ch = (char)sc;
        else if (edCase && sc >= 65 && sc <= 90) ch = (char)sc;
        line[n++] = ch;
      }
      while (n && line[n - 1] == ' ') n--;
      line[n] = 0;
      printf("%2u|%s\n", r, line);
    }
    printf("OK w80 screen: cursor row %u column %u\n", ram[0xD6], ram[0xD3]);
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strncasecmp(arg, "boot", 4)) {
    // !w80 boot [on|off]: the 80 column mode at boot, once BASIC is at READY (the options menu's 80 COLUMNS).
    const char* v = arg + 4;
    while (*v == ' ') v++;
    if (!strcasecmp(v, "on")) settings.col80 = 1;
    else if (!strcasecmp(v, "off")) settings.col80 = 0;
    else if (*v) { printf("ERR w80 boot [on|off]\n"); return true; }
    printf("OK w80 boot %s (!save to keep it; CTRL + <- then X: 40/80 columns; the copper API only with it on)\n", settings.col80 ? "on" : "off");
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strncasecmp(arg, "ascii", 5)) {
    // !w80 ascii [on|off]: the lower case set's graphics and signs as ASCII's { | } ~ \ ^ _ (VDC R39 bit 0, the
    // board's own: POKE 54784,39: POKE 54785,1 from the C64).
    const char* v = arg + 5;
    while (*v == ' ') v++;
    if (!strcasecmp(v, "on")) vdcReg[39] |= 1u;
    else if (!strcasecmp(v, "off")) vdcReg[39] &= (uint8_t)~1u;
    else if (*v) { printf("ERR w80 ascii [on|off]\n"); return true; }
    printf("OK w80 ascii %s: SHIFT + + {, C= + pound |, SHIFT + - }, SHIFT + up arrow ~, pound \\, up arrow ^, "
           "left arrow _ (the lower case set)\n", (vdcReg[39] & 1u) ? "on" : "off");
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strncasecmp(arg, "cells", 5)) {
    // !w80 cells [on|off]: the 80 column screen in colour (settings.col80Cells; !save keeps it). The display state:
    // DEN on (a badline every 8th line), each cell's screen code $FF (fed, $3000), the characters at $3000/$3800 (the
    // case set): every character fetch is $37F8/$3FF8 + the line, which the stream answers as it does the idle
    // fetches. The text's pixels 1 bits, each 8 x 8 cell's colour the colour RAM's; the paper $D021 (R26's).
    const char* v = arg + 5;
    while (*v == ' ') v++;
    if (*v && strcasecmp(v, "on") && strcasecmp(v, "off")) { printf("ERR w80 cells [on|off]\n"); return true; }
    if (*v) {
      settings.col80Cells = !strcasecmp(v, "on");
      w80SettingColours();
      if (!w80CellsAsR39()) { printf("ERR w80 cells: core 0 didn't answer\n"); return true; }
    }
    printf("OK w80 cells %s (!save to keep it; showing: %s)\n", settings.col80Cells ? "on" : "off",
           !w80On ? "no 80 columns" : w80Disp() ? "colour cells" : "row colours");
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strncasecmp(arg, "colours", 7)) {
    // !w80 colours [T P B | default]: the 80 columns' default colours, as the options menu sets them (C64 colour
    // numbers: the text, the background, the top and bottom border). !save keeps them; from the next start.
    const char* v = arg + 7;
    while (*v == ' ') v++;
    if (!strcasecmp(v, "default")) {
      settings.col80Ink = settings.col80Paper = settings.col80Frame = 0;
    } else if (*v) {
      char* e;
      const unsigned long t = strtoul(v, &e, 10), p = strtoul(e, &e, 10), b = strtoul(e, &e, 10);
      if (*e || t > 15 || p > 15 || b > 15) { printf("ERR w80 colours T P B (0-15) | default\n"); return true; }
      settings.col80Ink = (uint8_t)(0x80u | t);
      settings.col80Paper = (uint8_t)(0x80u | p);
      settings.col80Frame = (uint8_t)(0x80u | b);
    }
    char b[8];
    snprintf(b, sizeof b, "%u", settings.col80Frame & 0x0Fu);
    printf("OK w80 colours text %u background %u border %s (!save to keep them; from the next start)\n", w80InkDef(),
           w80PaperDef(), (settings.col80Frame & 0x80u) ? b : "not set (!w80 border)");
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strncasecmp(arg, "border", 6)) {
    // !w80 border on|off: the top and bottom border in the 80 columns' paper (the default), or BASIC's own colour
    // around them. settings.col80Border: !save keeps it; R39 bit 1 the same for a program. Core 0, line 262.
    const char* v = arg + 6;
    while (*v == ' ') v++;
    if (!strcasecmp(v, "on")) settings.col80Border = 0;
    else if (!strcasecmp(v, "off")) settings.col80Border = 1;
    else if (*v) { printf("ERR w80 border on|off\n"); return true; }
    if (!settings.col80Border) settings.col80Frame = 0;   // (on: the menu's border colour out too)
    vdcReg[39] = (uint8_t)((vdcReg[39] & ~2u) | (w80OwnFrame() ? 2u : 0u));   // (R39 bit 1: a program's switch)
    printf("OK w80 border %s (!save to keep it; off: the border BASIC had)\n", settings.col80Border ? "off" : "on");
    return true;
  }
  if (!strcasecmp(cmd, "w80") && (!strncasecmp(arg, "colour", 6) || !strncasecmp(arg, "color", 5))) {
    // !w80 colour on|off: the text in its characters' colours (each row's most, or with the cells each cell's), or
    // white on black (the default: the clearest). settings.col80Colour: !save keeps it.
    const char* v = arg + (arg[4] == 'u' ? 6 : 5);
    while (*v == ' ') v++;
    if (!strcasecmp(v, "on")) settings.col80Colour = 1;
    else if (!strcasecmp(v, "off")) settings.col80Colour = 0;
    else if (*v) { printf("ERR w80 colour on|off\n"); return true; }
    __asm volatile("b 1f\n .space 22\n1:");   // skipped: the constants after this function stay where they were (w80Boundary()'s)
    if (*v) w80SettingColours();              // (else as a program has it)
    if (w80On) w80ColoursAsR39();
    printf("OK w80 colour %s (!save to keep it; off: white on black)\n", (vdcReg[39] & R39_COLOUR) ? "on" : "off");
    return true;
  }
  if (!strcasecmp(cmd, "w80") && (!*arg || !strncasecmp(arg, "on", 2) || !strcasecmp(arg, "off") || !strcasecmp(arg, "clear"))) {
    // !w80 on [F]: the 80 column mode with the CPU running (the test picture; F as !w80 test's, 3); !w80 off; !w80.
    if (!strncasecmp(arg, "on", 2)) {
      char* end;
      unsigned long flags = 3;
      if (arg[2]) flags = strtoul(arg + 2, &end, 10); else end = (char*)arg + 2;
      if (flags > 15 || *end) {
        printf("ERR w80 on [F] (F 1: sprites, 2: side borders, 4: sprites coloured, 8: the test picture, the KERNAL "
               "left alone)\n");
        return true;
      }
      if (const char* err = w80Start((uint)flags)) { printf("ERR %s\n", err); return true; }
    } else if (!strcasecmp(arg, "off")) {
      if (w80BootCint) {                      // armed at boot, before the first CINT: $E518 back
        w80BootCint = false;
        memcpy(&romKernal[0xE518u - 0xE000u], w80BootSave, 3);
        jitRomChanged = true;
      }
      if (w80On) w80Hide(2);
      if (edArmed) w80Req(4);                 // the hook out (CHROUT as it was), the VDC off
      copperOn = clActive();                  // (a program's copper list goes on: stopped here, its edits stayed queued)
    }
    printf("OK w80 %s: %lu line jobs, %lu left out for the serial bus (blank %lu times), %lu lines skipped, %lu too late, %lu syncs (%lu restarted), %lu stream restarts; %lu characters drawn, "
      "%lu sprite bytes written; the VDC at $D600%s\n", w80On ? "on" : edArmed ? "on (the 40 column screen showing)" : "off",
      (unsigned long)w80Jobs, (unsigned long)w80Paused, (unsigned long)w80Quiets, (unsigned long)w80Late, (unsigned long)w80TooLate, (unsigned long)w80Resyncs, (unsigned long)w80Heals,
      (unsigned long)w80Restarts, (unsigned long)w80Renders, (unsigned long)w80QWrites,
      !edArmed ? "" : ", the KERNAL's screen editor the board's (CTRL + <- then X: 40/80 columns)");
    { volatile W80Rs* const rs = w80Rs();
      printf("OK w80 ring: resyncs layout %lu, reader back %lu, behind %lu, ahead %lu, line %lu; core 1's longest gap %luus, %lu over 1ms, %lu over 4ms\n",
        (unsigned long)rs->why[0], (unsigned long)rs->why[1], (unsigned long)rs->why[2], (unsigned long)rs->why[3], (unsigned long)rs->why[4],
        (unsigned long)rs->maxGap, (unsigned long)rs->gaps1, (unsigned long)rs->gaps4);
      const uint32_t* const lg = (const uint32_t*)(cartSram + W80_SKIPLOG_OFFSET);
      printf("OK w80 skips: %lu;", (unsigned long)lg[0]);
      for (uint i = lg[0] > 16u ? lg[0] - 16u : 0u; i < lg[0]; i++) {
        const uint32_t e = lg[1u + (i & 15u)];
        printf(" line %lu x%lu PC %04lX,", (unsigned long)(e & 511u), (unsigned long)((e >> 9) & 127u) - 1u, (unsigned long)(e >> 16));
      }
      printf("\n");
      if (!strcasecmp(arg, "clear")) { memset((void*)lg, 0, 17u * 4u); rs->maxGap = 0; rs->gaps1 = 0; rs->gaps4 = 0; for (uint i = 0; i < 5; i++) rs->why[i] = 0; } }
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strcasecmp(arg, "pair")) {
    // !w80 pair (debug): where the $D016 pair is on the bus: in PHI2 HIGH of cycles 55-59, a write to $D016 looked for
    // on the address pins, in lines 52-248, ~2s. Good: 38 columns in 56, 40 in 57, nothing else. Each sample goes by
    // the cycle counter: this is flash code, and a wait on the flash's cache can cost it a cycle (such a line isn't
    // counted, only how many there were).
    if (!w80On) { printf("ERR w80 pair: 80 columns off\n"); return true; }
    uint32_t lines = 0, good = 0, none = 0, dma = 0, slips = 0, edge = 0, seen[5] = { 0 }, badN = 0, badLog[8][6];
    for (uint k = 0; k < 400u; k++) {
      const uint32_t ints = save_and_disable_interrupts();
      for (uint q = 0; q < 8u; q++) {
        while (vicCycle() == 53u) tight_loop_contents();
        while (vicCycle() != 53u) tight_loop_contents();
        const uint line = (uint)(((uint64_t)(timer_hw->timerawl - cl()->w80FrameUs) * 1000u) / W80_LINE_NS + 260u) % 312u;
        const bool byDma = *(volatile uint32_t*)(cartSram + W80_PAIRN_OFFSET) != 0;
        uint8_t at[5] = { 0 };
        uint32_t bus[5] = { 0 }, have = 0;
        for (uint i = 0; i < 8u; i++) {
          while (sio_hw->gpio_in & (1u << PHI2)) tight_loop_contents();
          while (!(sio_hw->gpio_in & (1u << PHI2))) tight_loop_contents();
          busy_wait_at_least_cycles(100u);    // ~210ns into PHI2 HIGH
          const uint32_t c0 = vicCycle(), lo = sio_hw->gpio_in, hi = sio_hw->gpio_hi_in, c1 = vicCycle();
          busy_wait_at_least_cycles(30u);     // and again: a sample at the cycle's edge (a wait on the flash) isn't one
          const uint32_t lo2 = sio_hw->gpio_in, hi2 = sio_hw->gpio_hi_in;
          if (c0 != c1 || !(lo & lo2 & (1u << PHI2)) || c0 < 55u) continue;
          if (((lo ^ lo2) & (7u << 17)) || ((hi ^ hi2) & 0xFFFFu)) { if (c0 <= 59u) edge++; continue; }
          if (c0 > 59u) break;
          const uint x = c0 - 55u;
          have |= 1u << x;
          bus[x] = (hi << 16) | ((lo >> 24) << 8) | ((lo >> 17) & 7u);   // address, data, RD _BUS_EN BA
          at[x] = (hi & 0xFFFFu) == 0xD016u && !(lo & (1u << 19)) && !(lo & (1u << 18)) ? (uint8_t)(1u + ((lo >> 27) & 1u)) : 0u;
        }
        if (line < 52u || line > 248u) continue;
        if (have != 31u) { slips++; continue; }
        lines++;
        if (byDma) dma++;
        const bool right = at[1] == 1u && at[2] == 2u && !at[0] && !at[3] && !at[4];
        if (!right) {
          uint32_t* const l = badLog[badN++ & 7u];
          l[0] = line;
          for (uint i = 0; i < 5u; i++) l[1u + i] = bus[i];
        }
        if (right) good++;
        else if (!at[0] && !at[1] && !at[2] && !at[3] && !at[4]) none++;
        else for (uint i = 0; i < 5u; i++) if (at[i]) seen[i]++;
      }
      restore_interrupts(ints);
      for (const uint32_t t = timer_hw->timerawl; timer_hw->timerawl - t < 4000u && copperOn;) {
        waitPHI2High();
        sleepUntilNsSince(getSysTick(), 200);
        waitPHI2Low();
        sleepUntilNsSince(getSysTick(), 440);
        copperCycle();
      }
    }
    printf("OK w80 pair: %lu lines, %lu by DMA: %lu right (56, 57), %lu none, %lu not sampled; the others' writes in 55: %lu, 56: %lu, 57: %lu, 58: %lu, 59: %lu; %lu samples at an edge\n",
      (unsigned long)lines, (unsigned long)dma, (unsigned long)good, (unsigned long)none, (unsigned long)slips, (unsigned long)seen[0], (unsigned long)seen[1],
      (unsigned long)seen[2], (unsigned long)seen[3], (unsigned long)seen[4], (unsigned long)edge);
    for (uint i = 0; i < badN && i < 8u; i++) {   // the last ones: the line, then cycles 55-59: address data flags (4 RD, 2 _BUS_EN, 1 BA)
      printf("  %lu:", (unsigned long)badLog[i][0]);
      for (uint k = 1; k < 6u; k++) printf(" %04lX %02lX %lu,", (unsigned long)(badLog[i][k] >> 16), (unsigned long)((badLog[i][k] >> 8) & 0xFFu), (unsigned long)(badLog[i][k] & 7u));
      printf("\n");
    }
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strcasecmp(arg, "ring")) {
    // !w80 ring (debug): the raced stream as it is: the ring's bytes for text lines against the renderer's, the fed
    // screen codes and character bytes, and where the reader is at cycle 20 against the model.
    if (!w80On) { printf("ERR w80 ring: 80 columns off\n"); return true; }
    volatile W80Rs* const rs = w80Rs();
    const uint16_t* const ls = (const uint16_t*)(cartSram + W80_LS_OFFSET);
    const uint16_t* const lb = (const uint16_t*)(cartSram + W80_LB_OFFSET);
    uint8_t* const ring = w80RingBase();
    printf("OK w80 ring: base %lu reader %lu writer %lu wbase %lu len %u, LB0 %u LB1 %u LB8 %u, flags %02X inv %02X\n",
      (unsigned long)rs->base, (unsigned long)rs->reader, (unsigned long)rs->writer, (unsigned long)rs->wbase, ls[313],
      lb[0], lb[1], lb[8], w80Flags, w80Inv());
    static const uint8_t ys[3] = { 0, 1, 8 };
    for (uint q = 0; q < 3; q++) {
      const uint y = ys[q];
      uint8_t out[W80_W];
      w80LineBits(y, out);
      const uint32_t b = rs->base;
      printf("  y %u ring:", y);
      for (int j = -2; j < 42; j++) printf(" %02X", ring[(b + lb[y] + (uint)j) & 4095u]);
      printf("\n  y %u want:", y);
      for (int j = -2; j < 42; j++) printf(" %02X", (j < 0 || j >= 40) ? 0u : out[6 + j]);
      printf("\n");
    }
    printf("  screen:"); for (uint i = 0; i < 8; i++) printf(" %02X", feedTable[W80_SCREEN + i]);
    printf(" | 40:"); for (uint i = 40; i < 48; i++) printf(" %02X", feedTable[W80_SCREEN + i]);
    printf(" | 7F8:"); for (uint i = 0; i < 8; i++) printf(" %02X", feedTable[0x7F8 + i]);
    printf(" | FF8:"); for (uint i = 0; i < 8; i++) printf(" %02X", feedTable[0xFF8 + i]);
    printf("\n  reader at cycle 12 against the model (line: seen - model, as !w80 test):");
    const uint16_t* const ex = (const uint16_t*)(cartSram + W80_EXP_OFFSET);
    uint late = 0;
    for (uint q = 0; q < 16; q++) {
      const uint32_t ints = save_and_disable_interrupts();
      while (vicCycle() == 12) tight_loop_contents();
      while (vicCycle() != 12) tight_loop_contents();
      const uint32_t ra = dma_hw->ch[DMA_E].read_addr, now = timer_hw->timerawl, b = rs->base;
      const bool in12 = vicCycle() == 12;    // (else an XIP miss came between: read cycles later, a byte or two on)
      restore_interrupts(ints);
      if (!in12 && late < 100u) { late++; q--; continue; }
      const uint line = (uint)((((uint64_t)(now - cl()->w80FrameUs) * 1000u) / W80_LINE_NS + 261u) % 312u);
      const uint seen = (ra - (uint32_t)(uintptr_t)ring - 1u - b) & 4095u;
      printf(" %u:%d", line, (int)((seen - ex[line] + 2048u) & 4095u) - 2048);
      busy_wait_us(1500u + q * 700u);
    }
    printf("\n  read again (past cycle 12): %u\n", late);
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strcasecmp(arg, "vic")) {
    if (cartBanked || !w80Req(7)) { printf("ERR w80 vic: core 0 didn't answer (or a banked cart)\n"); return true; }
    const uint8_t* v = cartSram + W80_HITS_OFFSET;
    for (uint i = 0; i < 0x2Fu; i++) {
      if (!(i & 15u)) printf("%sD0%02X:", i ? "\n" : "", i);
      printf(" %02X", v[i]);
    }
    printf("\nOK w80 vic: on %d fresh %d quiet %d flags %u, kept D011 %02X D016 %02X D018 %02X\n", w80On, w80Fresh, w80Quiet,
      w80Flags, w80D011, w80D016, w80D018);
    return true;
  }
  if (!strcasecmp(cmd, "w80") && !strncasecmp(arg, "probe", 5)) {
    // !w80 probe X: where the window's pixel at X (24-343) is in sprite X: the stream has one foreground pixel
    // a line there, a one pixel sprite steps through X 0-503 (a frame each), and $D01F says where they collided.
    char* end;
    const unsigned long px = strtoul(arg + 5, &end, 10);
    if (!feedLoaded || !idleLoaded || !cycleLoaded || end == arg + 5 || *end || px < 24 || px > 343) {
      printf("ERR w80 probe X (the window's pixel, 24-343)\n");
      return true;
    }
    if (cartBanked) { printf("ERR w80: its stream uses the cart's SRAM (a cart is attached)\n"); return true; }
    if (USE_65816 || w80On) { printf("ERR w80 probe: the 6510's, 80 columns off\n"); return true; }
    const uint8_t was = w80Flags;             // (put back after: ESC X would show the probe's picture)
    w80Flags = 8;
    const uint len = w80Build(false);
    w80Rs()->probeF = (uint16_t)(px + 24u);   // "text" everywhere (the stream's bytes 0, background) but at X
    memset(cartSram + W80_HITS_OFFSET, 0, 504);
    memset(cartSram + W80_SEEN_OFFSET, 0xFF, 312 * 2);
    feedOff();
    copperOn = false;
    memset(feedTable, 0, sizeof feedTable);
    w80SidesAll();
    uint8_t* sp = feedTable + W80_SP_IMG + w80Slot(1) * 64u;   // block 0, sprite 1: the leftmost pixel of each row
    for (uint r = 0; r < 21; r++) sp[r * 3u] = 0x80;
    idleDmaStart(true);
    btRestart();
    feedSource = -4;
    feedStart();
    w80Lines = 512u * 312u;
    copperDue = true;
    const uint32_t t = timer_hw->timerawl;
    while (w80Lines && timer_hw->timerawl - t < 20000000u) { boundaryRequest(); w80Cycle(); }
    feedOff();
    w80Flags = was;
    printf("%s w80 probe %lu: a %u byte stream, %lu lines missed; sprite X colliding:", w80Lines ? "ERR (not done)" : "OK",
      px, len, (unsigned long)w80Missed);
    const uint8_t* hits = cartSram + W80_HITS_OFFSET;
    uint any = 0;
    for (uint x = 0; x < 504; x++) if (hits[x]) { printf(" %u", x); any++; }
    printf(any ? "\n" : " none\n");
    return true;
  }
  if (!strcasecmp(cmd, "w80")) {
    // !w80 test [S] [F]: the 80 column mode's test picture for S seconds (10), the CPU held. F: 1 the side
    // sprites, 2 the side borders opened (3, both), 4 the sprites coloured (red, yellow, blue, green: which is where).
    unsigned long secs = 10, flags = 3;
    char* end = (char*)arg;
    if (!strncasecmp(arg, "test", 4)) {
      end = (char*)arg + 4;
      if (*end) secs = strtoul(end, &end, 10);
      if (*end) flags = strtoul(end, &end, 10);
    }
    if (!feedLoaded || !idleLoaded || !cycleLoaded || strncasecmp(arg, "test", 4) || secs < 1 || secs > 3600 || flags > 7 || *end) {
      printf("ERR w80 test [S] [F] (seconds; F 1: sprites, 2: side borders, 4: sprites coloured; needs the feed, pio2's stream and the cycle counter)\n");
      return true;
    }
    if (cartBanked) { printf("ERR w80: its stream uses the cart's SRAM (a cart is attached)\n"); return true; }
    if (USE_65816 || w80On) { printf("ERR w80 test: the 6510's, 80 columns off\n"); return true; }
    const uint8_t was = w80Flags;
    const bool wasKernal = edKernal;
    edKernal = false;
    w80Test();
    w80Flags = (uint8_t)flags;
    const uint len = w80Build(flags & 1);
    memset(cartSram + W80_SEEN_OFFSET, 0xFF, 312 * 2);
    feedOff();
    copperOn = false;
    memset(feedTable, 0, sizeof feedTable);
    w80SidesAll();
    idleDmaStart(true);
    btRestart();
    feedSource = -4;
    feedStart();
    w80Lines = (uint32_t)(secs * 50u * 312u);
    copperDue = true;
    const uint32_t t = timer_hw->timerawl;
    while (w80Lines && timer_hw->timerawl - t < (secs + 5u) * 1000000u) { boundaryRequest(); w80Cycle(); }
    feedOff();
    w80Flags = was;
    edKernal = wasKernal;
    printf("%s w80 test: a %u byte stream, %lu restarts, %lu lines missed\n", w80Lines ? "ERR (not done)" : "OK",
      len, (unsigned long)w80Restarts, (unsigned long)w80Missed);
    const uint16_t* exp = (const uint16_t*)(cartSram + W80_EXP_OFFSET);
    const uint16_t* seen = (const uint16_t*)(cartSram + W80_SEEN_OFFSET);
    const uint16_t* miss = (const uint16_t*)(cartSram + W80_MISS_OFFSET);
    for (uint i = 0; i < w80Missed && i < W80_MISS_MAX; i++) printf("  missed: expected line %u, read %u\n", miss[2 * i], miss[2 * i + 1]);
    // The stream's place against the model, line by line from W80_LINE0: printed where the difference changes.
    int last = 99999;
    uint unseen = 0;
    for (uint s = 0; s < 312; s++) {
      const uint n = (W80_LINE0 + s) % 312u;
      if (seen[n] == 0xFFFF) { unseen++; continue; }
      const int d = (int)((seen[n] - exp[n] + 2048u) & 4095u) - 2048;   // (in the ring: its 4KB)
      if (d != last) printf("  line %3u: seen %4u, model %4u: %+d\n", n, seen[n], exp[n] & 4095u, d);
      last = d;
    }
    if (unseen) printf("  %u lines not seen\n", unseen);
    return true;
  }
  if (!strcasecmp(cmd, "bars")) {
    // !bars A B C [S]: border colour C from cycle A to cycle B on every line, S seconds (5): the CPU is held.
    char* end;
    const unsigned long ca = strtoul(arg, &end, 10), cb = strtoul(end, &end, 10), col = strtoul(end, &end, 10);
    unsigned long secs = 5;
    if (*end) secs = strtoul(end, &end, 10);
    if (!cycleLoaded || ca < 1 || ca > 63 || cb < 1 || cb > 63 || col > 15 || secs > 30 || *end) {
      printf("ERR bars A B C [S] (cycles 1-63, colour 0-15, seconds; needs the cycle counter)\n");
      return true;
    }
    barsA = (uint8_t)ca; barsB = (uint8_t)cb; barsColour = (uint8_t)col; barsAddr = 0xD020;
    barsLines = (uint32_t)(secs * 50u * 312u);
    copperDue = true;
    const uint32_t t = timer_hw->timerawl;
    while (barsLines && timer_hw->timerawl - t < (secs + 5u) * 1000000u) boundaryRequest();
    printf("%s bars %lu %lu %lu\n", barsLines ? "ERR (not done)" : "OK", ca, cb, col);
    return true;
  }
  if (spritesCommand(cmd, arg)) return true;
  if (!strcasecmp(cmd, "bordertext")) {
    // !bordertext R TEXT: row R's text (0-3 the top border, 4-8 the bottom), live.
    char* end;
    if (!strncasecmp(arg, "skew", 4)) {
      // !bordertext skew N: N more stream bytes at line 0 (the VIC's extra fetches before the top border's rows).
      if (arg[4]) {
        const unsigned long n = strtoul(arg + 4, &end, 10);
        if (*end || n > 63) { printf("ERR bordertext skew N (0-63)\n"); return true; }
        btSkew = (uint)n + 1u;
        if (feedSource == -2) btBuild();
      }
      printf("OK bordertext skew %u (default %u)\n", btSkew ? btSkew - 1u : BT_SKEW, BT_SKEW);
      return true;
    }
    const unsigned long r = strtoul(arg, &end, 10);
    if (end == arg || r >= BT_ROWS || (*end && *end != ' ')) { printf("ERR bordertext R TEXT (R 0-3 top, 4-8 bottom)\n"); return true; }
    if (*end) end++;
    strncpy(btText[r], end, 40);
    btText[r][40] = 0;
    if (feedSource == -2) btBuild();
    printf("OK bordertext %lu \"%s\" (line %u)\n", r, btText[r], btLine[r]);
    return true;
  }
  if (!strcasecmp(cmd, "vicfeed")) {
    if (!strcasecmp(arg, "on")) settings.vicFeed = 1;
    else if (!strcasecmp(arg, "off")) settings.vicFeed = 0;
    else if (*arg) { printf("ERR vicfeed on|off\n"); return true; }
    printf("OK vicfeed=%s (not used: the feed loads with !w80 boot on)\n", settings.vicFeed ? "on" : "off");
    return true;
  }
  if (!strcasecmp(cmd, "feedhold")) {
    // !feedhold [N]: how long the byte is driven (N + 2 PIO cycles of 12.5ns; 3 by default). Not saved. Longer
    // ends the drive later: past 4 it can run into the C64's half.
    if (!feedLoaded) { printFeed(); return true; }
    if (*arg) {
      char* end;
      const unsigned long n = strtoul(arg, &end, 10);
      if (end == arg || *end || n > 7) { printf("ERR feedhold 0-7 (PIO cycles - 1; default %u)\n", VF_DRIVE_DELAY); return true; }
      setFeedHold((uint)n);
    }
    printf("OK feedhold %u (the byte driven %u PIO cycles; default %u)\n", feedHold(), feedHold() + 2, VF_DRIVE_DELAY);
    return true;
  }
  if (!strcasecmp(cmd, "feedpatch")) {
    if (!feedLoaded) { printFeed(); return true; }
    if (!strcasecmp(arg, "reset")) {
      for (uint i = 0; i < vic_feed_table_program.length; i++) patchFeed(i, vic_feed_table_program_instructions[i]);
      holdPatched = 0;
      printf("OK feedpatch reset\n");
      return true;
    }
    char* end;
    const unsigned long i = strtoul(arg, &end, 10), v = strtoul(end, &end, 16);
    if (i >= vic_feed_table_program.length || v > 0xffff || *end) { printf("ERR feedpatch I HHHH | reset\n"); return true; }
    patchFeed((uint)i, (uint16_t)v);
    printf("OK feedpatch %lu %04lX\n", i, v);
    return true;
  }
  if (!strcasecmp(cmd, "feed")) {
    if (*arg && feedLoaded) {
      char* end;
      const unsigned long b = strtoul(arg, &end, 16);
      if (!strcasecmp(arg, "off")) feedOff();
      else if (!strcasecmp(arg, "text")) {
        if (!idleLoaded) { printf("ERR feed text: pio2 wasn't free at boot\n"); return true; }
        if (cartBanked) { printf("ERR feed text: its stream uses the cart's SRAM (a cart is attached)\n"); return true; }
        feedOff();
        memcpy(feedTable, charROM, 0x800);    // the upper case set: the screen's characters at $3000 ($D018 = $1C)
        memset(feedTable + 0x800, 0, 0x800);
        bool any = false;
        for (uint r = 0; r < BT_ROWS; r++) any |= btText[r][0] != 0;
        if (!any) for (uint r = 0; r < BT_ROWS; r++) strncpy(btText[r], BT_DEFAULT[r], 40);
        btBuild();
        idleDmaStart(false);                  // (the 80 columns' ring off)
        btRestart();
        feedSource = -2;
        feedStart();
        copperOn = false;
        copperBorder(0x1B);
        copperAdd(BT_START_LINE, BT_START_CYCLE, COPPER_STREAM, 0);
        copperStart();
      }
      else if (!strncasecmp(arg, "ram ", 4)) {
        const unsigned long a = strtoul(arg + 4, &end, 16);
        if (end == arg + 4 || *end || a > 0xFFFF) { printf("ERR feed ram AAAA (hex)\n"); return true; }
        feedFromRam((uint)a);
      } else if (end != arg && *end == 0 && b <= 0xFF) feedOnWith((uint8_t)b);
      else { printf("ERR feed XX|ram AAAA|text|off (XX: the byte, hex; AAAA: 4KB of C64 RAM from there)\n"); return true; }
    }
    printFeed();
    return true;
  }
  if (!strcasecmp(cmd, "feedlat")) {
    if (!feedLoaded) printFeed(); else feedLatency();
    return true;
  }
  if (!strcasecmp(cmd, "feedset")) {
    // !feedset OOO XX: the table's byte at OOO (the VIC's A0-A11) = XX, live.
    if (!feedLoaded) { printFeed(); return true; }
    char* end;
    const unsigned long o = strtoul(arg, &end, 16), v = strtoul(end, &end, 16);
    if (end == arg || *end || o > 0xFFF || v > 0xFF) { printf("ERR feedset OOO XX (hex)\n"); return true; }
    feedTable[o] = (uint8_t)v;
    printf("OK feedset %03lX %02lX\n", o, v);
    return true;
  }
  return false;
}

VIC_LATE static void w80SettingColours() {
  vdcReg[39] = (uint8_t)((vdcReg[39] & ~(R39_COLOUR | R39_CELLS)) | (settings.col80Colour ? R39_COLOUR : 0u) | (settings.col80Cells ? R39_CELLS : 0u));
}
// Core 1: the colour cells on or off, as R39 bit 3 has it (or on: the menu's background isn't black). False: core 0
// never answered.
VIC_LATE static bool w80CellsAsR39() {
  const bool on = (vdcReg[39] & R39_CELLS) || w80PaperDef();
  if (!w80On || on == w80Disp() || (w80Flags & 8u)) return true;
  if (on) { memset(feedTable + W80_SCREEN, 0xFF, 1000); w80CellColours(true); }
  if (!w80Req(on ? 9 : 10)) return false;
  w80SidesAll();                              // the sides' images: the text's pixels as 1 bits (or 0 again)
  return true;
}
// Core 1, every 20-60ms: the colours worked out again, first as R39 has them (w80Show() starts with the settings').
VIC_LATE static void w80ColoursAsR39() {
  w80Mono = !(vdcReg[39] & R39_COLOUR);
  (void)w80CellsAsR39();
  w80RowColours();
}

// ---- ESC T: Chimera-VT (terminal/) in place of the C64's program, and back ----
// CTRL + <- then T (CHROUT's hook) at the BASIC prompt or in a program that prints through the KERNAL. The CPU is sent to
// SWAP_CODE, written over a piece of the KERNAL's copy (JiffyDOS has no free bytes): it gives its stack pointer, then
// waits in a loop, and each of its reads swaps 32 bytes: the C64's RAM, the colour RAM, the VDC's, with the line jobs
// done in between (~0.2s). Then it takes the other's stack pointer and $01, and jumps there: Chimera-VT's start or
// resume entry, or the hook again (with no character, so nothing prints: and the KERNAL's bytes are put back). Chimera-VT
// comes back through the same code.
// Both are kept in the PSRAM's last 256KB, if the REU and the SuperRAM leave it. Read and written past the XIP cache
// (32 bytes at a time): through it, it would push core 1's code out.
// What the CPU can't read back is set as the KERNAL has it: CIA 1's timer A and both interrupt masks, $D012, the SID
// silent. So a program with its own interrupts doesn't go on as it was.
//   $D6F5 (read) bit 0: Chimera-VT was started like this; bit 1: the program is on the 80 columns; bit 7: no ESC T here
//   $D6F6, $D6F7 (read): $01, the stack pointer        $D6F7 (written) 1: Chimera-VT ends, the next ESC T starts it anew
//   $D6F8: written: the stack pointer, begin; read: a piece (bit 7: more to do)
extern const uint8_t chimeraVtPrg[];          // chimeraVt.cpp: the PRG
extern const uint32_t chimeraVtSize;
extern uint16_t getREURamSizeKB();
#include "psram.h"

#define SWAP_PSRAM 0x40000u
#define SWAP_SLOT 0x12000u
#define SWAP_AT 0xE4B7u
#define VT_START 0x080Du                      // terminal/main.s
#define VT_RESUME 0x0810u
static const uint8_t VIC_LATE_RO SWAP_CODE[] = {
  0x78, 0xBA, 0x8E, 0xF8, 0xD6,               //      SEI: TSX: STX $D6F8
  0x2C, 0xF8, 0xD6, 0x30, 0xFB,               // loop BIT $D6F8: BMI loop
  0xAE, 0xF7, 0xD6, 0x9A,                     //      LDX $D6F7: TXS
  0xAD, 0xF6, 0xD6, 0x85, 0x01,               //      LDA $D6F6: STA $01
  0x4C, 0x00, 0x00,                           //      JMP: swapEnd() has where to
};
struct SwapSide {                             // [0] the program, [1] Chimera-VT
  uint8_t valid, sp, port, on80;
  uint8_t vic[0x2F], cra1, crb1, cra2, crb2, dd00, dd02;
  uint8_t vdc[176];                           // swapState()
};
struct SwapHead {
  uint8_t cur, in, running, pending, quit;    // the side running; the code is in the KERNAL; swapping; put the KERNAL back
  uint32_t pos;
  uint8_t rom[sizeof SWAP_CODE], jmp[3];
  SwapSide side[2];
};
static const uint32_t SWAP_TOTAL = 0x10000u + 1024u + W80_VDC_SIZE + sizeof SC5;   // (the font follows the VDC's RAM)
static_assert(W80_FONT_OFFSET == W80_VDC_OFFSET + W80_VDC_SIZE, "swapPiece()");
static_assert(SWAP_TOTAL <= SWAP_SLOT && sizeof(SwapHead) + 2u * SWAP_SLOT <= SWAP_PSRAM, "ESC T's part of the PSRAM");

VIC_LATE static volatile SwapHead* swapHead() {
  const uint32_t size = psramFound;           // (set up at the start with or without an REU; not from here: core 1 runs)
  __asm volatile("b 1f\n .space 10\n1:");   // skipped: the code after this function stays where it was
  uint32_t used = REU_ENABLED ? (uint32_t)getREURamSizeKB() << 10 : 0u;
  if (USE_65816) {                            // scpuMemInit()'s SuperRAM, or bank 1 alone
    uint32_t mb = 16u;
    while (mb && (mb == 2u || used + (mb << 20) > size)) mb >>= 1;
    used += mb ? mb << 20 : 0x10000u;
  }
  return used + SWAP_PSRAM <= size ? (volatile SwapHead*)(PSRAM + (XIP_NOCACHE_NOALLOC_BASE - XIP_BASE) + size - SWAP_PSRAM) : nullptr;
}
static inline volatile uint32_t* swapSlot(volatile SwapHead* h, uint side, uint32_t pos) {
  return (volatile uint32_t*)((volatile uint8_t*)h + SWAP_PSRAM - (2u - side) * SWAP_SLOT + pos);
}
// The board's characters. YIELD: core 0 with the display on, in pieces with the line jobs in between.
VIC_LATE static void w80FontLoad(bool yield) {
  if (!w80CartFits()) return;                 // (the FC3's image)
  for (uint i = 0; i < sizeof SC5; i += 64u) {
    if (yield) edYield();
    memcpy(cartSram + W80_FONT_OFFSET + i, (const uint8_t*)SC5 + i, 64);
  }
}
static void w80FontFirst(void* to, const void* from, size_t n) { if (!edArmed) memcpy(to, from, n); }   // (armed: swapInit() has done it, and they may be a program's)
VIC_LATE static void swapInit() {
  volatile SwapHead* const h = swapHead();
  if (h) for (uint i = 0; i < sizeof *h; i++) ((volatile uint8_t*)h)[i] = 0;
  w80FontLoad(false);                         // (the mode's start, by both ways: the board's characters)
}

// ESC T: false: not here, or not now (the screens are changing over).
VIC_LATE static bool swapAsk() {
  volatile SwapHead* const h = swapHead();
  if (!h || h->in || ed80 != w80On || w80SetupReq) return false;
  uint8_t* const at = &romKernal[SWAP_AT - 0xE000u];
  for (uint i = 0; i < sizeof SWAP_CODE; i++) { h->rom[i] = at[i]; at[i] = SWAP_CODE[i]; }
  uint8_t* const go = &romKernal[ED_HOOK.a + 3u - 0xE000u];   // after the hook's LDA
  for (uint i = 0; i < 3; i++) h->jmp[i] = go[i];
  go[0] = 0x4C; go[1] = (uint8_t)SWAP_AT; go[2] = (uint8_t)(SWAP_AT >> 8);
  h->in = 1;
  jitRomChanged = true;
  return true;
}
// The hook again, as the program goes on: the KERNAL's own bytes.
VIC_LATE static bool swapBack() {
  volatile SwapHead* const h = swapHead();
  if (!h || !h->in || !h->pending) return false;
  for (uint i = 0; i < sizeof SWAP_CODE; i++) romKernal[SWAP_AT - 0xE000u + i] = h->rom[i];
  h->pending = 0;
  h->in = 0;
  jitRomChanged = true;
  return true;
}

// What the board knows of the 80 columns, out to P or in from it. By their assembler names: with their addresses taken,
// GCC compiled the functions in front that use them differently, and the line jobs' code moved.
#define SWAP_VARS(X) X(vdcReg, 6, 40) X(vdcSel, 6, 1) X(edCase, 6, 1) X(ed80Pos, 7, 2) X(ed40, 4, 33) X(edPos, 5, 1) X(edEnd, 5, 1) \
  X(edRow, 5, 1) X(w80B20, 6, 1) X(w80B21, 6, 1) X(w80D011, 7, 1) X(w80D016, 7, 1) X(w80D018, 7, 1) X(w80ProgSp, 9, 6)
#define X(name, len, n) extern uint8_t swap_##name[n] __asm__("_ZL" #len #name); static_assert(sizeof name == n, #name);
SWAP_VARS(X)
#undef X
VIC_LATE static void swapState(volatile uint8_t* p, bool in) {
  const auto part = [&](uint8_t* at, uint n) { for (; n; n--, at++, p++) if (in) *at = *p; else *p = *at; };
#define X(name, len, n) part(swap_##name, n);
  SWAP_VARS(X)
#undef X
  part(cartSram + W80_LINK_OFFSET, 25);       // edLink()
}
#define X(name, len, n) + n
static_assert(25 SWAP_VARS(X) <= sizeof(SwapSide::vdc), "swapState()");
#undef X

static inline bool swapVicReg(uint i) { return i != 0x19 && i != 0x1E && i != 0x1F; }   // (reading $D01E/$D01F clears them)
VIC_LATE static void swapSaveIO(volatile SwapSide* s) {
  const uint32_t s1 = lastBusSample, s2 = stallBusSample;
  const bool st = lastReadStalled;
  if (!w80On) for (uint i = 0; i < 0x2Fu; i++) if (swapVicReg(i)) s->vic[i] = readIOByte((uint16_t)(0xD000u + i));
  s->cra1 = readIOByte(0xDC0E); s->crb1 = readIOByte(0xDC0F);
  s->cra2 = readIOByte(0xDD0E); s->crb2 = readIOByte(0xDD0F);
  s->dd00 = readIOByte(0xDD00); s->dd02 = readIOByte(0xDD02);
  lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
}
VIC_LATE static void swapLoadIO(volatile SwapSide* s) {
  const uint32_t s1 = lastBusSample, s2 = stallBusSample;
  const bool st = lastReadStalled;
  if (!w80On) {
    c64Poke(0xD01A, 0);
    for (uint i = 0; i < 0x2Fu; i++)
      if (swapVicReg(i) && i != 0x1A) c64Poke((uint16_t)(0xD000u + i), i == 0x11 ? s->vic[i] & 0x7Fu : i == 0x12 ? 0x37u : s->vic[i]);
    c64Poke(0xD019, 0x0F);
    c64Poke(0xD01A, s->vic[0x1A] & 0x0Fu);
  }
  for (uint i = 0xD404; i <= 0xD412; i += 7) { c64Poke((uint16_t)i, 0); edYield(); }
  c64Poke(0xD418, 0);
  c64Poke(0xDD0D, 0x7F); c64Poke(0xDC0D, 0x7F);
  (void)readIOByte(0xDD0D); (void)readIOByte(0xDC0D);
  c64Poke(0xDC02, 0xFF); c64Poke(0xDC03, 0);
  edYield();
  const uint t = ram[0x2A6] ? 0x4025u : 0x4295u;              // (PAL: the KERNAL's $FDDD)
  c64Poke(0xDC04, (uint8_t)t); c64Poke(0xDC05, (uint8_t)(t >> 8));
  c64Poke(0xDC0D, 0x81);
  c64Poke(0xDC0E, (s->cra1 & 0x80u) | 0x11u); c64Poke(0xDC0F, s->crb1 & ~0x10u);
  edYield();
  c64Poke(0xDD0E, s->cra2 & ~0x10u); c64Poke(0xDD0F, s->crb2 & ~0x10u);
  c64Poke(0xDD02, s->dd02); c64Poke(0xDD00, s->dd00);
  lastBusSample = s1; stallBusSample = s2; lastReadStalled = st;
}

VIC_LATE static void swapWrite(uint lo, uint8_t v) {
  volatile SwapHead* const h = swapHead();
  if (!h || !h->in || h->running) return;
  if (lo == 0xF7u) { h->quit = v; return; }
  volatile SwapSide* const s = &h->side[h->cur];
  s->sp = v;
  s->port = ram[1];
  s->on80 = ed80;
  swapState(s->vdc, false);
  if (!h->cur) {
    swapSaveIO(s);
    for (uint i = 0; i < 3; i++) romKernal[ED_HOOK.a + 3u - 0xE000u + i] = h->jmp[i];
    jitRomChanged = true;
  }
  h->pos = 0;
  h->running = 1;
}

static inline void swapPoke(uint a, uint8_t v) {              // as c64Poke(), the RAM under the I/O too
  while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm) || pio_sm_get_pc(emulatorPIO, sm) != (uint)bmPioOffsetSM0);
  const uint32_t t = timer_hw->timerawl;
  while (!(sio_hw->gpio_in & (1u << BA)) && timer_hw->timerawl - t < 60);
  writeByte((uint16_t)a, v);
}
__attribute__((long_call)) void efPark(bool park);            // cart/easyflash.cpp
VIC_LATE static void swapEnd(volatile SwapHead* h) {
  const uint to = h->cur ^ 1u;
  efPark(to != 0);
  volatile SwapSide* const s = &h->side[to];
  uint go = 0xE71D;                           // the hook: ED_HOOK.a
  if (s->valid) swapState(s->vdc, true); else { s->sp = 0xFF; s->port = 0x37; }
  if (to) go = s->valid ? VT_RESUME : VT_START;
  else { ram[0xD7] = 0; ram[0xD0] = 0; h->pending = 1; }
  h->side[h->cur].valid = !(h->cur && h->quit);
  h->quit = 0;
  w80Look = (uint8_t)((edCase ? 1u : 0u) | ((vdcReg[39] & 1u) << 1) | (vdcReg[24] & 0x40u));   // w80DrawAll() (a call moved code in front)
  if (w80On) { w80SetupReq = 3; copperDue = true; }           // the VIC as the mode has it, with this side's case set
  if (!to) swapLoadIO(s);
  uint8_t* const at = &romKernal[SWAP_AT - 0xE000u + sizeof SWAP_CODE - 2u];
  at[0] = (uint8_t)go; at[1] = (uint8_t)(go >> 8);
  jitRomChanged = true;
  h->cur = (uint8_t)to;
  h->running = 0;
}
VIC_LATE static void swapPiece(volatile SwapHead* h) {
  const uint32_t pos = h->pos;
  const uint to = h->cur ^ 1u;
  const bool have = h->side[to].valid;
  union { uint32_t w[8]; uint8_t b[32]; } was, now;
  uint8_t* const mem = pos < 0x10000u ? &ram[pos] : pos < 0x10400u ? &colourRAM[pos - 0x10000u] : cartSram + W80_VDC_OFFSET + (pos - 0x10400u);
  memcpy(was.b, mem, 32);
  volatile uint32_t* const out = swapSlot(h, h->cur, pos);
  volatile uint32_t* const in = swapSlot(h, to, pos);
  for (uint i = 0; i < 8; i++) { now.w[i] = have ? in[i] : was.w[i]; out[i] = was.w[i]; }
  if (!have && pos < 0x10000u)                // Chimera-VT anew: its PRG, as if loaded
    for (uint i = 0; i < 32; i++) { const uint32_t a = pos + i - 0x801u; if (a < chimeraVtSize - 2u) now.b[i] = chimeraVtPrg[a + 2u]; }
  if (!have && pos >= SWAP_TOTAL - sizeof SC5) memcpy(now.b, (const uint8_t*)SC5 + (pos - (SWAP_TOTAL - sizeof SC5)), 32);   // the board's characters
  if (pos >= 0x10400u) memcpy(mem, now.b, 32);
  else for (uint i = 0; i < 32; i++) {
    if (!(i & 7u)) edYield();
    if (now.b[i] == was.b[i] || pos + i < 2u) continue;
    mem[i] = now.b[i];
    if (pos < 0x10000u) swapPoke(pos + i, now.b[i]);
    else if (!w80On || !w80Disp()) c64Poke((uint16_t)(0xD800u + pos - 0x10000u + i), now.b[i] & 0x0Fu);   // (else the cells': w80ColourRam())
  }
  h->pos = pos + 32u;
}
VIC_LATE static uint8_t swapRead(uint lo) {
  volatile SwapHead* const h = swapHead();
  if (!h) return lo == 0xF5u ? 0x80u : 0u;
  if (lo == 0xF5u) return (uint8_t)((h->in && h->cur ? 1u : 0u) | (h->side[0].on80 ? 2u : 0u));
  if (lo == 0xF6u) return h->side[h->cur].port;
  if (lo == 0xF7u) return h->side[h->cur].sp;
  if (!h->running) return 0;
  edLineFirst();
  if (h->pos < SWAP_TOTAL) swapPiece(h); else swapEnd(h);
  return h->running ? 0x80u : 0u;
}

static const W80Same VIC_LATE_RO W80_SAME = w80SameCodes();
static inline uint8_t vdcAnyRead(uint a) {
  return (a & W80_CHARS) ? w80CharRead(cartSram + W80_FONT_OFFSET, a, vdcReg[39] & 1u) : *vdcMem(a);
}
static inline void vdcAnyWrite(uint a, uint8_t v) {
  if (a & W80_CHARS) w80CharWrite(cartSram + W80_FONT_OFFSET, W80_SAME, a, vdcReg[39] & 1u, v); else *vdcMem(a) = v;
}
// Before work that takes a while (a block, or this late code out of the flash's cache): the line's job and its plan first, if they are due or
// would be before it is over. A program that scrolls with blocks (Chimera-VT: 48 a line of text) made one job in 1500
// late; one that reads or writes the characters without a pause, one in 7000.
static inline void vdcJobFirst() {
  if (!w80On) return;
  const uint c = vicCycle(), t = cartSram[W80_TRIGCYC_OFFSET];
  if (copperDue || (!w65Turbo && (w80PlanN | w80Plan2Op | w80Plan3Op[0])) || (c < t && c + 16u >= t)) edLineFirst();
}
static uint8_t vdcReadLate(uint r) {
  if (r == 22) return W80_R22;                // the characters' width, whatever is written
  if (r != 31) return r < sizeof vdcReg ? vdcReg[r] : 0xFFu;
  vdcJobFirst();
  const uint a = vdcUpdate();
  vdcSetUpdate(a + 1u);
  return vdcAnyRead(a);
}
static void vdcCharPut(uint8_t v) {
  vdcJobFirst();
  const uint a = vdcUpdate();
  vdcAnyWrite(a, v);
  vdcSetUpdate(a + 1u);
}

// R30: a block of V bytes (0: 256): R24 bit 7 copy (from R32/R33), else fill with R31's byte.
static void vdcBlock(uint8_t v) {
  vdcJobFirst();
  const bool copy = vdcReg[24] & 0x80u;
  uint n = v ? v : 256u, a = vdcUpdate() & 0x3FFFu, from = (((uint)vdcReg[32] << 8) | vdcReg[33]) & 0x3FFFu;
  const bool chars = a + n > W80_CHARS || (copy && from + n > W80_CHARS);
  if (copy) {
    if (chars) for (; n; n--) vdcAnyWrite(a++ & 0x3FFFu, vdcAnyRead(from++ & 0x3FFFu));
    else for (; n; n--) *vdcMem(a++) = *vdcMem(from++);
    vdcReg[32] = (uint8_t)((from >> 8) & 0x3Fu);
    vdcReg[33] = (uint8_t)from;
  } else {
    const uint8_t b = vdcReg[31];
    if (chars) for (; n; n--) vdcAnyWrite(a++ & 0x3FFFu, b);
    else for (; n; n--) *vdcMem(a++) = b;
  }
  vdcSetUpdate(a);
}

// CINT with the 80's editor in (RUN/STOP + RESTORE, SYS 64738): what its $E5A0 does (without the device, SYS 64738 prints
// to RS232), and the board's characters again.
static void w80CintAgain() {
  zpSet(0x9A, 3);
  zpSet(0x99, 0);
  w80FontLoad(true);
  w80SetupReq = 3;
  copperDue = true;
}
