// SPDX-License-Identifier: GPL-3.0-or-later

#include "hardware/structs/powman.h"
#include "busAccess.h"
#include "pico/stdlib.h"
#include "hardware/pwm.h"
#include "hardware/gpio.h"

#include <stdio.h>
#ifdef __arm__
  #include "pico/stdlib.h"
#endif
#include "hardware/clocks.h"

#ifdef PIO_TESTER
  #include "pio_tester.pio.h"
#else
  #include "pio_ba_monitor.pio.h"
  #include "pio_rd_wr_byte.pio.h"
  #include "pio_sniff_bus.pio.h"
#endif

#include "PicoHardware.h"

int sbPioOffsetSM0 = 0;
uint32_t sniffReadWindowPC = 0;   // the sniffer's PC while a READ may still be answered
int sbPioOffsetSM1 = 0;
int sbSM = 0;
bool pioPassiveInitialised = false;
bool pioPassiveEnabled = false;

bool pioActiveInitialised = false;
bool pioActiveEnabled = false;
volatile bool busOwned = false;

FIFO4 fifo4;
uint32_t lastBusSample = BUS_SAMPLE_IRQ_HIGH | BUS_SAMPLE_NMI_HIGH;
bool nmiPulseSeen = false, nmiPulseWatch = false;
bool lastReadStalled = false;
uint32_t stallBusSample = BUS_SAMPLE_IRQ_HIGH | BUS_SAMPLE_NMI_HIGH;
uint32_t rdWrWaitPC = 0; // PIO PC of rd_wr_byte_async's wait_rw_begin (where a READ held by RDY waits).

int bmPioOffsetSM0 = 0;
int bmPioOffsetSM1 = 0;

volatile SEL_MODE SELxMode = (SEL_MODE)SEL_NOP;

void setSELxLines(SEL_MODE mode, bool delay) {
    gpio_put_masked(SEL_MODE_GPIO_MASK, (int)mode);
    SELxMode = mode;
    if (delay) {
      settleDelay();
    }
}

void initPassivePIO() {
  if (!pioPassiveInitialised) {

      int rc = pio_set_gpio_base(sniffBusPIO, GPIO_BASE);
      assert(rc == PICO_OK);

      sbPioOffsetSM0 = pio_add_program(sniffBusPIO, &pio_sniff_bus_program);
      sniffReadWindowPC = (uint32_t)sbPioOffsetSM0 + pio_sniff_bus_offset_read_window;
      LOG("Sniff Bus sm0 offset=%d\n", sbPioOffsetSM0);

      sbPioOffsetSM1 = pio_add_program(sniffBusPIO, &ba_monitor_program);
      LOG("Sniff Bus sm1 offset=%d\n", sbPioOffsetSM1);
      if (sbPioOffsetSM0 < 0 || sbPioOffsetSM1 < 0) {
        LOG("ERROR: passive PIO programs don't fit the PIO's 32 instructions: passive mode can't work!\n");
      }

      pioPassiveInitialised = true;
      pioPassiveEnabled = false;
  }

  if (!pioPassiveEnabled) {
    pio_sniff_bus_program_init(sniffBusPIO, sbSM, sbPioOffsetSM0, clkdiv, ADDR_LSB, DATA_LSB);
    ba_monitor_program_init(sniffBusPIO, sbSM + 1, sbPioOffsetSM1, clkdiv);
    pio_claim_unused_sm(sniffBusPIO, true);

    // START DISABLED but initialised (ba_monitor_program is running).
    pioPassiveEnabled = false;
  }
}

// The sniffer SM starts running when initialised (while the active PIO may still own the GPIOs): stop it and
// restart it from the top with empty FIFOs, so freeBuses() hands it a clean state.
void restartPassivePIO() {
  initPassivePIO();
  pio_sm_set_enabled(sniffBusPIO, sbSM, false);
  pio_sm_clear_fifos(sniffBusPIO, sbSM);
  pio_sm_restart(sniffBusPIO, sbSM);
  pio_sm_exec(sniffBusPIO, sbSM, pio_encode_jmp(sbPioOffsetSM0 + pio_sniff_bus_offset_start));
  pioPassiveEnabled = false;
}

// Not started until ownBuses() is called.
void initActivePIO() {
  if (!pioActiveInitialised) {
    
    int rc = pio_set_gpio_base(emulatorPIO, GPIO_BASE);
    assert(rc == PICO_OK);

    // Init PIO proper
  #ifdef PIO_TESTER
    pioOffset = pio_add_program(emulatorPIO, &pio_tester_program);
  #else    
    bmPioOffsetSM0 = pio_add_program(emulatorPIO, &rd_wr_byte_async_program);
    LOG("sm0 offset=%d\n", bmPioOffsetSM0);

    bmPioOffsetSM1 = pio_add_program(emulatorPIO, &ba_monitor_program);
    LOG("sm1 offset=%d\n", bmPioOffsetSM1);
  #endif

    //pio_claim_sm_mask(emulatorPIO, sm);
    pioActiveInitialised = true;
    pioActiveEnabled = false;
  }

  if (!pioActiveEnabled) {
  #ifdef PIO_TESTER
    pio_tester_program_init(emulatorPIO, sm, pioOffset);
  #else
    rd_wr_byte_async_program_init(emulatorPIO, sm, bmPioOffsetSM0, clkdiv, ADDR_LSB, DATA_LSB);
    rdWrWaitPC = (uint32_t)bmPioOffsetSM0 + rd_wr_byte_async_offset_wait_rw_begin;
    ba_monitor_program_init(emulatorPIO, sm + 1, bmPioOffsetSM1, clkdiv);
  #endif
    pio_claim_unused_sm(emulatorPIO, true);

    // START DISABLED but initialised (ba_monitor_program is running).
    pioActiveEnabled = false;
  }
}

// Return true if the bus wasn't already owned and is now or false it was already owned.
//
// The next cycle is assumed to be a read so we can assert _DMA LOW immediately.
// 6502/10 behaves such that all instructions begin with TWO READs and there may be multiple 
// consecutive WRITEs but where there is a WRITE then READ there will always be a subsequent read.
// The REU can specify readIsNextCycle because it is always initiated by a WRITE  
// e.g. STA $DF01 or INC $FF00. RRRW RR and RRRRRW RR
//                                -- x         --x
// D̅M̅A̅ should be asserted while Phi2 is low and BA is high, AND with the CPU *pending* a READ operation (not this cycle)
// The RW_ line actually is pulled LOW on writes by the 6510 but the AEC line is LOW during those 1/2 cycles
// so we only see the READ that the VIC-II is doing.

bool ownBuses() {

  if (!busOwned) {
        
    selectReadOnly(false);
    // In the VIC-II's half (PHI2 LOW) now: _DMA LOW straight away, so the 6510 stops in this cycle. Passive mode's
    // REU is started from the sample a write's cycle ends with: the cycle after the STA $DF01 is then the
    // 6510's next opcode fetch, held by RDY, as with a real REU (VICE: the DMA takes that cycle; waiting a cycle
    // more let the opcode fetch through, and the transfer came 2-3 cycles late: tests/C64/timing/reulat.s).
    // In the 6510's half: from ~170ns into the next VIC-II half.
    if (gpio_get(PHI2)) {
      waitPHI2Low();
      sleep_ns(172);
      __asm volatile("nop\n nop\n nop\n nop");  // ownBuses() its old size: the code after it doesn't move
    }
    gpioc_lo_out_clr(BIT(_DMA) | BIT(ADDR_DIR));  // one write: the address transceivers turn outward with _DMA
    busOwned = true;

    // 6510 bus is now disconnected.

    if (pioPassiveEnabled) {
      pio_sm_set_enabled(sniffBusPIO, sm, false);
      pioPassiveEnabled = false;
    }

    if (pioActiveInitialised && !pioActiveEnabled) {
      // The direction doesn't need changing as different PIO blocks are used, just the MUX.
      muxGPIOsForPIO(emulatorPIO);
      // RW_ and _GAME are wired straight to the C64 (no transceiver): drive them only now the 6510 is off the bus.
      pio_sm_set_pindirs_with_mask64(emulatorPIO, sm, BIT(RD) | BIT(_GAME), BIT(RD) | BIT(_GAME));
      pio_sm_set_enabled(emulatorPIO, sm, true);
      pioActiveEnabled = true;
    }

    return true;

  } else {
    // If the bus was already owned this returns false, we were in Accelerator mode basically.
    return false;
  }
}

// Allow the GPIOs to be used outside of PIOs.
void freeBuses(bool reu) { 
  if (busOwned) {
    // Disable whilst in this mode. ownBuses will re-enable.
        
    if (reu) {
      // End of a passive mode REU DMA. Its writes to the C64 are queued without waiting (up to a FIFO full):
      // let the PIO finish every one before it is stopped (only waiting for PHI2 LOW threw the last ones away,
      // so every DMA into the C64 lost its last bytes). Done when the FIFO is empty and the SM is back at its
      // PULL (the wrap target) with nothing to do. Reads are synchronous, so none are outstanding.
      while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm));
      const uint pullPC = (uint)bmPioOffsetSM0 + rd_wr_byte_async_wrap_target;
      while (emulatorPIO->sm[sm].addr != pullPC || !pio_sm_is_tx_fifo_empty(emulatorPIO, sm));
      waitPHI2Low();
    } else {
      // Normal safe scenario.
      // Drain all writes that are async.
      while (!pio_sm_is_tx_fifo_empty(emulatorPIO, sm));
      
      waitPHI2High();
      // Last WRITE might be blocked waiting for VICII.
      while (pio0->irq & BIT(IRQ_VIC_3CYCLE));
      waitPHI2Low();
    }

    // Stop PIO!
    if (pioActiveInitialised && pioActiveEnabled) {
      pio_sm_set_enabled(emulatorPIO, sm, false);    
      pioActiveEnabled = false;
    }

    // Let go of RW_ and _GAME before the 6510 gets the bus back (C64 pull-ups hold them HIGH).
    if (pioActiveInitialised) {
      pio_sm_set_pindirs_with_mask64(emulatorPIO, sm, 0, BIT(RD) | BIT(_GAME));
    }

    gpioc_lo_out_set(BIT(_DMA) | BIT(ADDR_DIR));  // the address transceivers back inward with _DMA
    busOwned = false;
    
    if (pioPassiveInitialised && !pioPassiveEnabled) {
      // The direction doesn't need changing as different PIO blocks are used, just the MUX.
      muxGPIOsForPIO(sniffBusPIO);
      // Restart the sniffer from the top of its program with empty FIFOs: it was stopped mid-cycle by
      // ownBuses(), and resuming there (or with a stale reply queued) put it out of step with core 1, which is
      // always at the start of a cycle here.
      pio_sm_clear_fifos(sniffBusPIO, sm);
      pio_sm_restart(sniffBusPIO, sm);
      pio_sm_exec(sniffBusPIO, sm, pio_encode_jmp(sbPioOffsetSM0 + pio_sniff_bus_offset_start));
      pio_sm_set_enabled(sniffBusPIO, sm, true);
      pioPassiveEnabled = true;
    }
  }
}

void setOverclock() {
  // Consider dividing the Flash clock by 4 or >93Mhz flash.
  // This impacts the UART baud rate...
  if (CLK_MHZ > 400) {
    vreg_disable_voltage_limit();
    vreg_set_voltage(VREG_VOLTAGE_1_60);
  } else {
    vreg_set_voltage(VREG_VOLTAGE_1_35);
  }
  // The regulator at its new voltage (VOUT_OK), and a while more, before the clock goes up.
  while (!(powman_hw->vreg_sts & POWMAN_VREG_STS_VOUT_OK_BITS)) tight_loop_contents();
  sleep_ms(600);
  set_sys_clock_khz(CLK_MHZ * 1000, true);
  // And settle at the new clock: faults that no code could cause (a NULL followed after a NULL check, SP 32 bytes
  // off) came soon after this point.
  busy_wait_ms(100);
}

// void setOverclockExtreme() {
//     volatile uint32_t *qmi_m0_timing=(uint32_t *)0x400d000c;
//     vreg_disable_voltage_limit();
//     vreg_set_voltage(VREG_VOLTAGE_1_60);
//     sleep_ms(33);
//     *qmi_m0_timing = 0x60007204;
//     set_sys_clock_hz(444000000, 0);
//     *qmi_m0_timing = 0x60007303;  
// }

const bool enablePullups = true;
const bool enablePulldowns = false;

void assertResetLine(bool assert) {
  gpio_set_function(_RST, GPIO_FUNC_SIO);  
  if (assert) {
    // Open Collector line OUTPUT (0)
    gpio_set_dir(_RST, true);
    LOG("_RST ASSERTED ");
  } else {
    // _RST is pulled up so we just switch to input to release it HIGH without fighting.
    gpio_set_dir(_RST, false);
    LOG("_RST RELEASED ");
  }
}

// Initialises all relevant pins for GPIO Mode operation as opposed to the PIO commanding GPIOs.
// Note that the PIO programs have their own initialisation available so that is ignored here.
void initCommonPins() {

  uint64_t mask = 1;
  for (int i = 0; i <= 48; i++) {
    
    if ((ALL_USED_PINS & mask)) {
      // GPIO mode pin
      //enum gpio_function { GPIO_FUNC_XIP = 0, GPIO_FUNC_SPI = 1, GPIO_FUNC_UART = 2, GPIO_FUNC_I2C = 3, GPIO_FUNC_PWM = 4,
      //  GPIO_FUNC_SIO = 5, GPIO_FUNC_PIO0 = 6, GPIO_FUNC_PIO1 = 7, GPIO_FUNC_GPCK = 8, GPIO_FUNC_USB = 9, GPIO_FUNC_NULL = 0xf }
      //
      gpio_set_function(i, GPIO_FUNC_SIO);  
      gpio_set_pulls(i, enablePullups, enablePulldowns);
      gpio_set_drive_strength(i, GPIO_DRIVE_STRENGTH_2MA); // 2, 4, 8 or 12mA
      // Input hysteresis (Schmitt) is on from the pads' reset (PADS_BANK0_GPIOx_SCHMITT_RESET).
    }
    mask = mask << 1;
  }
  // ADDR_DIR pulls LOW against the board's pull-up: at 2mA its LOW was too weak (the address transceivers
  // misbehaved: bad writes, no CIA timer IRQ after reset).
  gpio_set_drive_strength(ADDR_DIR, GPIO_DRIVE_STRENGTH_12MA);
  
  // Select a NOP without the address bus being enabled. No SDCard selected.
  // NOTE! SWITCH should stay LOW in case it is pressed as an OUTPUT due to PIO activity...

  // Free running 6510 (mainly inputs)

  // _RST (open drain, direct to the C64) is an INPUT, released, on booting.
  gpio_set_dir_in_masked64(
    GPIO_MODE_PASSIVE_INPUTS | GPIO_OC_OUTPUTS | (0xFFULL << DATA_LSB) | (0xFFFFULL << ADDR_LSB) | 
    GPIO_OC_OUTPUTS // Open Collector default HIGH when INPUT mode.
  );
  // Open Collector outputs are INPUT (1), the default, OR OUTPUT (0) only.
  gpio_put_masked64(GPIO_OC_OUTPUTS, 0);

  gpio_set_dir_out_masked64(GPIO_MODE_PASSIVE_OUTPUTS | BIT(_BUS_EN));
  gpio_put_masked64(
    GPIO_MODE_PASSIVE_OUTPUTS | BIT(_BUS_EN), 
    BIT(_GAME) | BIT(_SD_CS) | SEL_NOP | BIT(_DMA) | BIT(ADDR_DIR)
  );
}
