// SPDX-License-Identifier: GPL-3.0-or-later
// The WeAct RP2350B's QSPI PSRAM as memory (psram.h). As the Pimoroni / SparkFun RP2350 PSRAM set-up: find it with
// its ID in SPI mode, reset it into QPI mode, then the QMI's window 1 reads with 0xEB (quad, 6 wait cycles) and
// writes with 0x38.
#include "psram.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"
#include "util/logging.h"

#define PSRAM_CS_PIN   0           // WEACT_STUDIO_RP2350B_PSRAM_CS_PIN
#define PSRAM_MAX_HZ   133000000   // APS6404L: 133MHz in quad mode
#define PSRAM_TCEM_NS  8000        // longest CS LOW (refresh)
#define PSRAM_TCPH_NS  18          // shortest CS HIGH

static uint32_t psramBytes = 0;
// Its name outside this file (vicFeed.cpp's ESC T). An alias, as cart.cpp's cartSram: psramBytes itself global renames its
// section, and .bss is sorted by name: it moved, and cartSram with it, 4 bytes (the 80 columns' DMA rings are there).
extern uint32_t psramFound __attribute__((alias("_ZL10psramBytes")));

static void __not_in_flash_func(directWait)() {
  while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) { }
}

// One command byte (SPI or quad), chip select around it.
static void __not_in_flash_func(directCommand)(uint8_t cmd, bool quad) {
  qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
  qmi_hw->direct_tx = (quad ? QMI_DIRECT_TX_OE_BITS | QMI_DIRECT_TX_IWIDTH_VALUE_Q << QMI_DIRECT_TX_IWIDTH_LSB : 0) | cmd;
  directWait();
  (void)qmi_hw->direct_rx;
  qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
  for (int i = 0; i < 20; i++) __asm volatile("nop");  // CS HIGH a while
}

uint32_t __not_in_flash_func(psramInit)() {
  if (psramBytes) return psramBytes;
  gpio_set_function(PSRAM_CS_PIN, GPIO_FUNC_XIP_CS1);
  const uint32_t irq = save_and_disable_interrupts();

  qmi_hw->direct_csr = 30 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;  // slow: clk_sys / 30
  directWait();
  directCommand(0xF5, true);  // leave QPI mode (a Pico reset doesn't reset the PSRAM)

  // Read ID (0x9F, 3 address bytes): MFID, KGD (0x5D = good), EID (bits 7-5: the size).
  qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
  uint8_t kgd = 0, eid = 0;
  for (int i = 0; i < 7; i++) {
    qmi_hw->direct_tx = i == 0 ? 0x9F : 0xFF;
    while (!(qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS)) { }
    directWait();
    const uint8_t b = (uint8_t)qmi_hw->direct_rx;
    if (i == 5) kgd = b;
    if (i == 6) eid = b;
  }
  qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;

  uint32_t size = 0;
  if (kgd == 0x5D) {
    const uint8_t sizeId = eid >> 5;
    size = (eid == 0x26 || sizeId == 2) ? 8u << 20 : sizeId == 1 ? 4u << 20 : 2u << 20;
    directCommand(0x66, false);  // reset enable
    directCommand(0x99, false);  // reset
    directCommand(0x35, false);  // enter QPI mode
  }
  qmi_hw->direct_csr = 0;

  if (size) {
    // Timing for this clk_sys: SCK at most PSRAM_MAX_HZ, CS LOW at most tCEM (in 64 clk_sys units), HIGH tCPH.
    const uint32_t hz = clock_get_hz(clk_sys);
    uint32_t div = (hz + PSRAM_MAX_HZ - 1) / PSRAM_MAX_HZ;
    if (div == 1 && hz > 100000000) div = 2;
    const uint32_t rxdelay = div + (hz / div > 100000000 ? 1 : 0);
    const uint64_t periodFs = 1000000000000000ull / hz;
    const uint32_t maxSelect = (uint32_t)(PSRAM_TCEM_NS * 1000000ull / 64 / periodFs);
    const uint32_t minDeselect = (uint32_t)((PSRAM_TCPH_NS * 1000000ull + periodFs - 1) / periodFs) - (div + 1) / 2;
    qmi_hw->m[1].timing = 1 << QMI_M1_TIMING_COOLDOWN_LSB |
                          QMI_M1_TIMING_PAGEBREAK_VALUE_1024 << QMI_M1_TIMING_PAGEBREAK_LSB |
                          maxSelect << QMI_M1_TIMING_MAX_SELECT_LSB | minDeselect << QMI_M1_TIMING_MIN_DESELECT_LSB |
                          rxdelay << QMI_M1_TIMING_RXDELAY_LSB | div << QMI_M1_TIMING_CLKDIV_LSB;
    const uint32_t quad = QMI_M1_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_PREFIX_WIDTH_LSB |
                          QMI_M1_RFMT_ADDR_WIDTH_VALUE_Q << QMI_M1_RFMT_ADDR_WIDTH_LSB |
                          QMI_M1_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_SUFFIX_WIDTH_LSB |
                          QMI_M1_RFMT_DUMMY_WIDTH_VALUE_Q << QMI_M1_RFMT_DUMMY_WIDTH_LSB |
                          QMI_M1_RFMT_DATA_WIDTH_VALUE_Q << QMI_M1_RFMT_DATA_WIDTH_LSB |
                          QMI_M1_RFMT_PREFIX_LEN_VALUE_8 << QMI_M1_RFMT_PREFIX_LEN_LSB;
    qmi_hw->m[1].rfmt = quad | 6 << QMI_M1_RFMT_DUMMY_LEN_LSB;  // 6 wait cycles
    qmi_hw->m[1].rcmd = 0xEB;
    qmi_hw->m[1].wfmt = quad;
    qmi_hw->m[1].wcmd = 0x38;
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);
    LOG("PSRAM: %luMB on QMI CS1, SCK %luMHz (EID %02x)\n", (unsigned long)(size >> 20),
        (unsigned long)(hz / div / 1000000), eid);
  } else {
    LOG("PSRAM: none on QMI CS1 (KGD %02x)\n", kgd);
  }
  restore_interrupts(irq);
  psramBytes = size;
  return size;
}
