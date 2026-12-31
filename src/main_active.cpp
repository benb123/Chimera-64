// SPDX-License-Identifier: GPL-3.0-or-later


#include <stdio.h>
#include "pico/stdlib.h"

#ifdef PICOBOARD
    #include "pico/cyw43_arch.h"
#endif
#include "util/Utils.h"
#include "util/logging.h"
#include "interface/busAccess.h"
#include "REU/reu.h"
#include "C64Prg/copy_char_rom.h"


bool LOGRAM = false;

extern void runEmulator();
extern stdio_driver_t* getConsoleStdioDriver();
#include "boot.h"
extern void fetchCharROMFromRAM();
extern bool charROMValid();
#include "romConfig.h"
#include "settings.h"
#include "remote.h"
#include "tusb.h"
#include "hardware/watchdog.h"
#include "hardware/structs/powman.h"
#include "cart.h"
#include "REU/reu.h"
extern bool USE_65816;  // emulator.cpp
extern uint8_t turboControl;  // emulator.cpp
extern void runPassiveMode(bool reuEnabled); // main_passive.cpp

//#define TESTS true

#if TESTS
    //extern void runTestEmulator();
    #include "tests/tests.h"
#endif

bool REU_ENABLED      = true;
bool ACCELERATOR_MODE = true;
uint8_t TURBO_MHZ = 20;  // the turbo speed limit, 0 = unthrottled (turbo.h)

uint32_t bootStartTime;

const uint16_t PRA  =  0xdc00;   // CIA#1 (Port Register A)
const uint16_t DDRA =  0xdc02;   // CIA#1 (Data Direction Register A)
const uint16_t PRB  =  0xdc01;   // CIA#1 (Port Register B)
const uint16_t DDRB =  0xdc03;   // CIA#1 (Data Direction Register B)

// When BASIC isn't running use this to setup the keyboard scan.
void initKeyboardOnBoot() {
    writeIOByte(DDRA, 0xFF); // Outputs
    waitWriteCompleted();
    writeIOByte(DDRB, 0x00); // Inputs
    waitWriteCompleted();
}

struct KeyBits {
    bool keyCtrl:1;
    bool keyStop:1;
    bool keyCommodore:1;
    bool keyF1:1;
    bool keyF3:1;
    bool keyF5:1;
    bool keyF7:1;
    bool keySpace:1;
};

typedef union {
    KeyBits keyBits;
    uint8_t asByte;
} Keys;

// Raw matrix from the last keyboardScan(): bit c of keyMatrix[r] set = key at PA r / PB c held.
static uint8_t keyMatrix[8];

// The whole keyboard matrix, quietly (also used by the options menu): bit c of matrix[r] set = key at
// PA r / PB c held. Needs initKeyboardOnBoot().
void scanKeyMatrix(uint8_t matrix[8]) {
    for (uint8_t r = 0; r <= 7; r++) {
        sleep_us(10);
        writeIOByte(PRA, (uint8_t)~(1 << r)); // Drive one row LOW.
        waitWriteCompleted();
        sleep_us(10);
        matrix[r] = (uint8_t)~readIOByte(PRB);
    }
    writeIOByte(PRA, 0xFF);
    waitWriteCompleted();
}

// Check for our keys pressed. It aint fancy.
Keys keyboardScan() {
    Keys keysPressed;
    keysPressed.asByte = 0x00;

    scanKeyMatrix(keyMatrix);
    for (uint8_t r = 0; r <= 7; r++) {
        uint8_t columnBits = (uint8_t)~keyMatrix[r];

        switch (r) {
            case 0: 
                keysPressed.keyBits.keyF7 = !(columnBits & (1 << 3)); 
                keysPressed.keyBits.keyF1 = !(columnBits & (1 << 4)); 
                keysPressed.keyBits.keyF3 = !(columnBits & (1 << 5)); 
                keysPressed.keyBits.keyF5 = !(columnBits & (1 << 6)); 
                break;
            case 7: 
                keysPressed.keyBits.keyCtrl      = !(columnBits & (1 << 2));
                keysPressed.keyBits.keySpace     = !(columnBits & (1 << 4));
                keysPressed.keyBits.keyCommodore = !(columnBits & (1 << 5));
                keysPressed.keyBits.keyStop      = !(columnBits & (1 << 7));
                break;
        }
    }
    LOG("keysPressed = %d\n", keysPressed);
    return keysPressed;
}

void installProgram(const char* name, uint16_t prgLoadAddress, const uint8_t source[], uint16_t size, uint16_t skipPrefixNBytes) {
    prgLoadAddress -= skipPrefixNBytes;
    LOG("Install %s program at %d...\n", name, prgLoadAddress);
    for (uint8_t i = skipPrefixNBytes; i < size; i++) {
        uint16_t dest = prgLoadAddress + i;
        uint8_t b = source[i];
        ram[dest] = b;
        writeByte(dest, b);
        waitWriteCompleted();
        uint8_t rb = readByte(dest);
        if (b != rb) {
            bootRamFault("FAILED to write %d. Got %d not %d\n!", dest, rb, b);
        }
    }
}

#ifdef BLINK_LED
#define LED_PIN 25
int blink_led() {
    gpio_init(LED_PIN);
    gpio_set_dir(LED_PIN, GPIO_OUT);

    while (true) {
        gpio_put(LED_PIN, 1);   // LED on
        sleep_ms(500);

        gpio_put(LED_PIN, 0);   // LED off
        sleep_ms(500);
    }
}
#endif

// Boot breadcrumb: how far the last boot got, kept in POWMAN scratch 1 (survives everything but power loss), so a
// boot that hung before USB was up can be told apart afterwards. Logged on the next boot's "Boot:" line.
#define BOOT_STAGE_SCRATCH 1
#define BOOT_STAGE(n) (powman_hw->scratch[BOOT_STAGE_SCRATCH] = 0xB0070000u | (n))

int main(int c, char** argv) {
    const uint32_t lastBootStage = powman_hw->scratch[BOOT_STAGE_SCRATCH];
    BOOT_STAGE(1);

    // GPIO mode/READ mode with _DMA HIGH to allow _RST to be read (LOW then HIGH).
    initCommonPins();

    // Power on, or was the C64 already running? At power on the C64 holds _RST LOW for a while (and the Pico,
    // powered from it, boots within milliseconds). _RST already HIGH: the Pico alone was reset (its RESET
    // button, a watchdog reboot for SHIFT+SHIFT+INST/DEL, a UF2 upload, SWD), so don't wait below for a power on
    // _RST pulse that never comes: hold _RST LOW ourselves, as a power on does, until we are ready (below).
    sleep_us(100);  // pads settle
    int rstHigh = 0;
    for (int i = 0; i < 8; i++) { rstHigh += gpio_get(_RST); sleep_us(10); }
    bool c64Running = rstHigh == 8;  // also set below if _RST never goes LOW
    const uint32_t resetReason = watchdog_hw->reason;
    const uint32_t markerW = watchdog_hw->scratch[MENU_REBOOT_SCRATCH], markerP = powman_hw->scratch[MENU_REBOOT_SCRATCH];
    bool menuReboot = menuRebootMarker();   // also checked in C64 RAM once we own the bus
    setMenuRebootMarker(false);
    const bool selfReset = c64Running;
    // Straight away: with the Pico reset, _DMA is released and the real 6510 runs whatever is in RAM (the last
    // session's, ROMs banked out), writing anywhere (RAM, VIC-II, CIAs) until we take over. Boots after that went
    // wrong until a power cycle: lost bus reads, a blank screen, a RAM check failing for ever.
    if (selfReset) assertResetLine(true);

    // Sanity check. _RST should be held LOW for some time.
    // Not forever: at a real power on _RST is already LOW here. A single LOW sample above with the C64 running
    // (e.g. after a UF2 upload) once waited here for a reset that never came: no USB, only the RESET button got
    // out of it. After 500ms it was a running C64 after all.
    BOOT_STAGE(2);
    bool rstTimedOut = false;
    for (int r = 0; r < 3 && !selfReset && !rstTimedOut; r++) {
        const uint32_t t0 = time_us_32();
        while (gpio_get(_RST)) {
            if (time_us_32() - t0 > 500000) { rstTimedOut = true; c64Running = true; break; }
        }
        sleep_us(10);
    }
    if (rstTimedOut) assertResetLine(true);
    BOOT_STAGE(3);

    // Overclock and init all stdio drivers whilst we have time.
    setOverclock();
    BOOT_STAGE(4);
    stdio_init_all();
    BOOT_STAGE(5);

#ifdef BLINK_LED
    blink_led();
#endif

    // Wait for C64 to come out of RESET (ours: released now, as at a power on).
    if (c64Running) assertResetLine(false);
    for (int r = 0; r < 3; r++) {
        while (!gpio_get(_RST));
        sleep_us(10);
    }    

    // Now take over bus (_DMA LOW, _BUS_EN now run by PIO0).    
    BOOT_STAGE(6);
    initActivePIO();
    ownBuses();
    BOOT_STAGE(7);
    //sleep_ms(2000); // USB
    LOG("Owned buses.\n");

    // The C64 was running: the VIC-II has no RESET pin, so it still has the last program's set up (display on,
    // sprites, raster IRQ). The boot below assumes a blank VIC, as at power on: with badlines and sprite DMA,
    // some of its bus writes would be lost to the VIC (RAM and the RAM cache out of step). Blank it, sprites
    // off, VIC IRQs off and acknowledged. Twice, in case a write lands in a cycle the VIC owns.
    if (c64Running) {
        for (int pass = 0; pass < 2; pass++) {
            writeIOByte(0xD011, 0x00); waitWriteCompleted();  // display off: no badlines
            writeIOByte(0xD015, 0x00); waitWriteCompleted();  // sprites off
            writeIOByte(0xD01A, 0x00); waitWriteCompleted();  // VIC IRQs off
            writeIOByte(0xD019, 0xFF); waitWriteCompleted();  // and acknowledged
            sleep_ms(20);                                     // a frame: let a sprite/badline in progress end
        }
        LOG("C64 was running: VIC-II blanked.\n");
    }

    // ... and the real 6510 is still parked by the last boot's bootstrap with its port $01 = $34 (all RAM). Its
    // port drives the PLA, so the ROMs are out of the map and the cart/ROM detection below would find no
    // KERNAL. Hold the C64 in RESET: the 6510's port pins are inputs then (pulled up: the power on map), as at
    // power on. Possible now that we own the bus. The bootstrap step below releases it.
    if (c64Running) {
        assertResetLine(true);
        sleep_ms(10);
    }

    // SHIFT+SHIFT+INST/DEL's marker in C64 RAM (survives the reset; the KERNAL's RAM test stops at $A000).
    if (c64Running) {
        bool ramMarker = true;
        for (int i = 0; i < 4; i++) ramMarker = ramMarker && readByte(MENU_REBOOT_RAM + i) == MENU_REBOOT_RAM_SIG[i];
        for (int i = 0; i < 4; i++) { writeByte(MENU_REBOOT_RAM + i, 0); waitWriteCompleted(); }
        menuReboot = menuReboot || ramMarker;
        uint8_t rec[CORE1_RECORD_SIZE];
        for (int i = 0; i < CORE1_RECORD_SIZE; i++) rec[i] = readByte(CORE1_RECORD + i);
        if (rec[0] == 'C' && rec[1] == '1' && rec[2] == 'S' && rec[3] == 'F') {
            uint32_t w[6];
            for (int i = 0; i < 6; i++) w[i] = rec[4 + i * 4] | rec[5 + i * 4] << 8 | rec[6 + i * 4] << 16 | (uint32_t)rec[7 + i * 4] << 24;
            LOG("Last session: core 1 HardFault, PC %08lx LR %08lx SP %08lx CFSR %08lx HFSR %08lx BFAR %08lx\n",
                (unsigned long)w[0], (unsigned long)w[1], (unsigned long)w[2], (unsigned long)w[3],
                (unsigned long)w[4], (unsigned long)w[5]);
            for (int i = 0; i < CORE1_RECORD_SIZE; i++) { writeByte(CORE1_RECORD + i, 0); waitWriteCompleted(); }
        }
    }

#ifdef PIO_TESTER
    while (true) {
        writePIOTester(0xAAAAAAAA);
        sleep_us(1);
        writePIOTester(0x55555555);
        sleep_us(1);
    }
#endif

    // RESET is completed. 6510 is frozen prior to execution of first instruction.
    // Screen should be still blanked so no VIC-II badlines...
    
    LOG("Detect carts and ROMs...\n");
    bootDetectROMs();

    // Reset the C64 with the bootstrap cart in RAM at $8000: the real 6510 runs the KERNAL reset, which starts
    // the cart. It copies the char ROM into RAM, sets its port $01 to $34 (all RAM: the memory map the
    // emulator relies on; I/O is reached with _GAME LOW, Ultimax) and waits. At power on the C64 has just been
    // reset anyway; after a Pico-only reset (its RESET button, SHIFT+SHIFT+INST/DEL, a UF2 upload) this pulse
    // is the C64's reset, so check it took: CIA1's DDR A ($DC02) reads $00 after a reset.
    for (int attempt = 0; attempt < 2; attempt++) {
        installBootstrap("COPY_CHAR_ROM", 0x8000, COPY_CHAR_ROM, sizeof(COPY_CHAR_ROM), 0);

        writeIOByte(0xDC02, 0xFF);
        waitWriteCompleted();
        assertResetLine(true);
        sleep_ms(attempt == 0 ? 10 : 100);
        const uint8_t ddrA = readIOByte(0xDC02);

        // Allow C64 program to run for a little while. It will leave all RAM accessible with no I/O space either.
        // When we want I/O access, _GAME will be dropped LOW for Ultimax mode.
        LOG("Allow bootable RAM cart to run (CIA1 DDR A after _RST: $%02x, %s)...\n", ddrA,
            ddrA == 0x00 ? "C64 reset" : "C64 NOT reset?");

        // Wait for program to run...
        assertResetLine(false);
        freeBuses();
        // The 6510 copies 4KB at about 16 cycles per byte (~67ms PAL), then initialises
        // the CIAs and vectors. The optional SID jingle takes another ~220ms.
        // Allow 360ms on each attempt, with a longer reset pulse on retry. (The same without the
        // jingle: a choice here would make main() longer, and move the SRAM code after it.)
        sleep_ms(360);
        ownBuses();

        LOG("Copy CHAR ROM from RAM...\n");
        fetchCharROMFromRAM();
        if (charROMValid() && ddrA == 0x00) break;
        bootBootstrapFault("Bootstrap didn't run (attempt %d): trying again with a longer reset.\n", attempt + 1);
    }

    // Clear/Quick Test RAM for nice loading screen and get cache in Sync.
    LOG("Clear/Test 64KB RAM...\n");
    const uint8_t val = 0x20;  // Space is 0x20.
    for (uint i = 2; i < sizeof(ram); i++) {
      if (i >= 0xD000 && i < 0xE000) continue; // skip I/O range.
      ram[i] = val;
      writeByte(i, val);
      waitWriteCompleted();
      uint8_t rb = readByte(i);
      if (rb != val && ((i < 0xA000) || (i >= 0xC000 && i < 0xD000))) {
        LOG("ERROR at addr %d: %02x != expected %02x\n", i, rb, val);
        // Try once more
        uint8_t rb = readByte(i);
        if (rb != val && ((i < 0xA000) || (i >= 0xC000 && i < 0xD000))) {
            bootRamFault("(2) ERROR at addr %d: %02x != expected %02x\n", i, rb, val);
        }
      }
    }

    // Reset the PLA selection.
    ram[0] = 0x2F;
    writeByte(0, ram[0]);
    waitWriteCompleted();
    ram[1] = 0x27;
    writeByte(1, ram[1]);
    waitWriteCompleted();

#ifdef TESTS
    sleep_ms(3000);
    testLoop();
    //runTestEmulator();
#endif

    LOG("Toggle border colours...\n");

    writeIOByte(53280, 15); // Light grey while scanning the boot keys.
    waitWriteCompleted();
    writeIOByte(53265, 0x00); // unblanked = 0x10
    waitWriteCompleted();

    // Keys at power on:
    // C=                     Options menu (boot mode, speed, REU, KERNAL/BASIC/cart). Saved to flash.
    // F1                     Disable Chimera-64 completely for this boot.
    // RUNSTOP                No REU for this boot.
    // Ctrl                   512KB REU for this boot (faster start up: less memory to test).
    // While running: SHIFT+SHIFT+INST/DEL (held) reboots into the options menu (emulator.cpp).

    // UltraMax config allows read/write to IO space.
    initKeyboardOnBoot(); 
    sleep_ms(100);
    Keys keysPressed = keyboardScan(); 

    LOG("Boot: %s%s, watchdog reason 0x%lx, scratch markers %08lx/%08lx%s, last boot reached %08lx\n",
        c64Running ? "C64 already running (Pico reset)" : "power on",
        rstTimedOut ? " (_RST never went LOW: running after all)" : "", (unsigned long)resetReason,
        (unsigned long)markerW, (unsigned long)markerP, menuReboot ? ": options menu" : "",
        (unsigned long)lastBootStage);
    BOOT_STAGE(8);
    bootFinishChecks();
    if (keysPressed.keyBits.keyCommodore || menuReboot) {
        if (runOptionsMenu()) {
            settingsSave();
        }
    }

    // Saved (or just chosen) options.
    TURBO_MHZ = speedMHz(settings.speed);
    turboControl = settings.turboControl;
    ACCELERATOR_MODE = (TURBO_MHZ != 1);
    REU_ENABLED = (settings.reuSizeKB != 0);
    if (REU_ENABLED) {
        setREURamSizeKB(settings.reuSizeKB);
    }
    USE_65816 = (settings.bootMode == BOOT_VIRTUAL_65816);
    bool enableAnything = (settings.bootMode != BOOT_VANILLA);
    const bool passive = (settings.bootMode == BOOT_PASSIVE);

    // ROMs from the library, as chosen in the options menu.
    // Not in passive mode: the real 6510 reads the C64's own ROMs.
    if (enableAnything && !passive) {
        if (!applyRomRefs(settings.kernal, settings.basic, settings.cart, nullptr)) {
            bootRomFault("Settings: a saved ROM choice can't be used (see above): booting without that one.\n");
        }
        if (cartBanked && cartOwnsIO2 && REU_ENABLED) {
            // The cart answers all of $DE00-$DFFF: the REU registers at $DF00 would collide.
            LOG("Bank switched cart uses $DF00: REU disabled.\n");
            REU_ENABLED = false;
        }
    }

    // One-boot overrides.
    if (keysPressed.keyBits.keyF1) {
        enableAnything = false;
    }
    if (keysPressed.keyBits.keyStop) {
        REU_ENABLED = false;
    } else if (keysPressed.keyBits.keyCtrl) {
        setREURamSizeKB(512);
    }

    BOOT_STAGE(9);  // booted (B0070009 = completed, as the next boot logs it)
    if (enableAnything && passive) {
        runPassiveMode(REU_ENABLED); // Never returns.
    }

    if (enableAnything) {
        LOG("ACCELERATOR_MODE=%d REU_ENABLED=%d REU SIZE=%d CPU=%s\n ", ACCELERATOR_MODE, REU_ENABLED, getREURamSizeKB(),
            USE_65816 ? "65816" : "6510");
        runEmulator();
    } else {
        LOG("Nobody needs me!");
    }

    // No body needs me. :-(
    freeBuses();
    sleep_ms(300);

    // Reset the 64 one more to pristine.
    assertResetLine(true);
    sleep_ms(300);
    assertResetLine(false);

    // The console stays: '!' commands (remote.h) can change the options and reset.
    while (true) {
        tud_task();  // USB: no background task (CMakeLists.txt)
        const int ch = getchar_timeout_us(0);
        if (ch < 0) { sleep_ms(1); continue; }
        if (ch >= 0 && remoteConsoleChar(ch) && remoteReboot != REMOTE_REBOOT_NONE) {
            if (remoteReboot == REMOTE_REBOOT_MENU) setMenuRebootMarker(true);
            busy_wait_ms(50);  // lets USB send the reply
            picoReboot(remoteReboot);
        }
        if (ch == 'l') logPrintBuffer();
    }
}