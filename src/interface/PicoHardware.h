// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * Pico6510 Hardware Periperal.
 */

#ifndef PICO_HW_H
#define PICO_HW_H

#include "hardware/gpio.h"
#include "hardware/vreg.h"
#include "pico/stdlib.h"
#include "hardware/sync.h"

#include "hardware/pio.h"
#ifndef PICO_PIO_USE_GPIO_BASE
  #error PICO_PIO_USE_GPIO_BASE is not defined
#endif
#if PICO_PIO_USE_GPIO_BASE
  #pragma message "GPIO base support ENABLED"
#else
  #warning "GPIO base support DISABLED"
#endif

#if PICO_DEFAULT_LED_PIN == 25
  #pragma message "Looks like a WeAct Studio RP2350B board."
#else
  #warning Not a WeAct Studio RP2350B board!
#endif


#if NUM_BANK0_GPIOS == 48
  #pragma message "48 GPIO device"
#else
  #warning Not a 48 GPIO device
#endif

#define GPIO_BASE_PHI2 0      // Base for programs using PHI2 (pio_ba_monitor.pio)
#define GPIO_BASE 16          // Base for most programs not using PHI2

#define BIT(x) (0x1ULL << x)

// GPIO Assignments

const uint8_t ADDR_LSB         = 32; // Address Bus bits GPIO 32..47
const uint8_t DATA_LSB         = 24; // Data bits GPIO 24..31
const uint8_t _GAME            = 23; // Also WeAct Studio default switch pin... may need to remove pull-up 10K resistor.

const uint8_t _NMI             = 22; // Input from C64 (RESTORE key, CIA2). Sampled by the PIO with _IRQ, _GAME, D0-7.

const uint8_t _IRQ             = 21;
const uint8_t IOD_DIR          = 20;  // OUTPUT HIGH to READ the DATA bus or LOW to WRITE.
const uint8_t RD               = 19;  // OUTPUT HIGH when READING from the Bus. LOW when WRITING.

const uint8_t _BUS_EN          = 18;  // Output to allow Address/Data Bus and RW_ line assertion. PIO Side sets this one instead!
const uint8_t BA               = 17;  // This is pulled LOW by the VIC-II max 3 cycles prior to AEC going low. Our notice period.
const uint8_t PHI2             = 16;  // Clock where PHI2 HIGH is CPU cycle and LOW is VIC-II.

// GPIO 14/15: the console's UART0 (TX, RX: the UART aux function), to the SWD debug probe (CMakeLists.txt).

const uint8_t _SD_CS           = 13;  // _CS of the SD card (unused): held HIGH
const uint8_t RX_MISO          = 12;  // SD Card (future)
const uint8_t TX_MOSI          = 11;  // SD Card (future)
const uint8_t SCLK             = 10;  // SD Card (future)

const uint8_t _IO2             = 9;  // INPUT for IO range $DF00 – $DFFF (passive mode REU). Read by the CPU (SIO):
                                     // outside the PIOs' GPIO 16-47 window.
const uint8_t _RST             = 8;
// GPIO 7: unused (it was _EN_ROMS; passive mode replaces the ROMs without it).
const uint8_t _EXROM           = 6;  // OUTPUT (open drain) - cart port _EXROM: only ever driven LOW, else input.
const uint8_t _ROMH            = 5;  // INPUT - LOW: ROMH answers the VIC. Only the 80 columns' feed reads it
                                     // (pio_vic_feed.pio, addr_dir's JMP pin; set up in vicFeedBoot()). Wired
                                     // straight to the cart port's /ROMH from Rev 19 on (a digital-only pin: takes 5V
                                     // while IOVDD is powered). Earlier boards: not wired, so the pull-down reads LOW
                                     // and the feed drives the data bus on every VIC fetch (fine while they all stay
                                     // in ROMH's $3000-$3FFF; one to RAM elsewhere would clash with the DRAM).

const uint8_t FREEZE_BUTTON    = 4;  // INPUT (pulled up): cartridge freeze button to GND
const uint8_t _DMA             = 3;  // OUTPUT to C64 to force 6510 off bus after max 3 cycles where we pull _BUS_EN LOW.
const uint8_t _IO1             = 2;  // INPUT for IO range $DE00 – $DEFF
const uint8_t ADDR_DIR         = 1;  // OUTPUT - the address transceivers' direction: HIGH = inward (C64 bus to the
                                     // RP2350B), LOW = the board drives the address (with _BUS_EN LOW). Follows _DMA
                                     // for now (ownBuses(), freeBuses()). A pull-up keeps it inward during boot.
                                     // (GPIO 0 is the WeAct board's PSRAM chip select: psram.cpp.)

// SEL_MODE_GPIO_MASK are PIO controlled normally (_BUS_EN is separate).
const uint32_t SEL_MODE_GPIO_MASK = BIT(RD) | BIT(IOD_DIR);

// GPIO_MODE_ONLY_OUTPUTS are always OUTPUTs (not Open Collector either)
const uint32_t GPIO_MODE_ONLY_OUTPUTS = BIT(_SD_CS) | BIT(_DMA) | BIT(ADDR_DIR) | BIT(_BUS_EN) | BIT(IOD_DIR) | SEL_MODE_GPIO_MASK;

// GPIO_MODE_ONLY_INPUTS are always INPUTS.
const uint32_t GPIO_MODE_ONLY_INPUTS = BIT(_NMI) | BIT(PHI2) | BIT(BA) | BIT(_IO1) | BIT(_IO2) | BIT(FREEZE_BUTTON);

// ACTIVE mode (BUS MASTER, 6510 suspended)
const uint32_t GPIO_MODE_ACTIVE_OUTPUTS = GPIO_MODE_ONLY_OUTPUTS | BIT(_GAME); 
const uint32_t GPIO_MODE_ACTIVE_OC_OUTPUTS = BIT(_RST); // Open Collector INPUT (1) or OUTPUT 0 only.
const uint32_t GPIO_MODE_ACTIVE_INPUTS = GPIO_MODE_ONLY_INPUTS | BIT(_IRQ);

// PASSIVE mode (6510 runs as normal)
// RD (RW_) is wired straight to the C64's R/W (220R): never drive it while the 6510 may be running.
const uint32_t GPIO_MODE_PASSIVE_OUTPUTS = GPIO_MODE_ONLY_OUTPUTS & ~BIT(RD);
const uint32_t GPIO_MODE_PASSIVE_OC_OUTPUTS = BIT(_IRQ) | BIT(_RST); // Open Collector INPUT (1) or OUTPUT 0 only.
const uint32_t GPIO_MODE_PASSIVE_INPUTS = GPIO_MODE_ONLY_INPUTS | BIT(_GAME) | BIT(RD);

// Open Collector GPIOs.

const uint32_t GPIO_OC_OUTPUTS = GPIO_MODE_ACTIVE_OC_OUTPUTS | GPIO_MODE_PASSIVE_OC_OUTPUTS;

// The entire set of GPIOs.
const uint64_t ALL_USED_PINS = GPIO_MODE_ACTIVE_OUTPUTS | GPIO_MODE_ACTIVE_OC_OUTPUTS | GPIO_MODE_ACTIVE_INPUTS |
                               GPIO_MODE_PASSIVE_OUTPUTS | GPIO_MODE_PASSIVE_OC_OUTPUTS | GPIO_MODE_PASSIVE_INPUTS |
                               (0xFFULL << DATA_LSB) | (0xFFFFULL << ADDR_LSB);

// Modes of operation all here!
typedef enum {
  SEL_DATA_RD    = BIT(RD) | BIT(IOD_DIR),  // Inward READ from Data bus to Pico
  SEL_NOP        = BIT(RD) | BIT(IOD_DIR),  // NOTE: the PIO READs to pull Write line up quicker/Buses disabled.
  SEL_DATA_WR    = (0),                     // Outward WRITE to Data bus from Pico
  SEL_MONITOR    = BIT(RD) | BIT(IOD_DIR)   // When _DMA and ADDR_DIR are HIGH, we can read all buses and control signals.
} SEL_MODE;


#endif
